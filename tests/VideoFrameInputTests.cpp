#include "QuietTestDesktop.h"
#include "ui/VideoFrameWidget.h"

#include <QtGui/QKeyEvent>
#include <QtGui/QWheelEvent>
#include <QtGui/QShortcut>
#include <QtWidgets/QApplication>

#include <iostream>
#include <vector>
#include <tuple>
#include "render/Nv12D3D11Presenter.h"
#include "shared/PresentationDiagnostics.h"
#include "shared/MappedInput.h"
#include "input/WindowsKeyInput.h"
#include <dxgi.h>
#include <chrono>
#include <thread>
#include <stdexcept>
#include <source_location>

namespace {
using namespace std::chrono_literals;
struct RendererEvidence {
    std::atomic<HRESULT> failure{S_OK};
    std::atomic<screenshare::PresentationOutcome> outcome{screenshare::PresentationOutcome::Presented};
    std::atomic<unsigned> calls{0}, resets{0};
    std::atomic_bool destroyed{false}, wrongThread{false};
    std::atomic_bool block{false}, entered{false};
    std::atomic_bool blockReset{false}, resetEntered{false};
    std::thread::id owner;
};
class TestRenderer final : public FramePresentationBackend {
    std::shared_ptr<RendererEvidence> state_;
    void CheckThread() { if (std::this_thread::get_id() != state_->owner) state_->wrongThread = true; }
public:
    explicit TestRenderer(std::shared_ptr<RendererEvidence> state) : state_(std::move(state)) { state_->owner = std::this_thread::get_id(); }
    ~TestRenderer() override { CheckThread(); state_->destroyed = true; }
    bool Present(HWND, uint32_t, uint32_t, bool, bool, const screenshare::Nv12D3D11Presenter::FrameView& frame, screenshare::Nv12D3D11Presenter::ScaleMode) override {
        CheckThread(); ++state_->calls;
        if (state_->block) {
            state_->entered = true;
            while (state_->block) std::this_thread::sleep_for(1ms);
        }
        if (FAILED(state_->failure.load())) throw screenshare::PresentationError(state_->failure, "Injected renderer failure");
        if (frame.dataSize != 6) throw std::runtime_error("Invalid test pixels");
        return state_->outcome == screenshare::PresentationOutcome::Presented;
    }
    void Update(HWND, uint32_t, uint32_t, bool, bool, screenshare::Nv12D3D11Presenter::ScaleMode) override { CheckThread(); }
    void Reset() noexcept override {
        CheckThread(); ++state_->resets;
        if(state_->blockReset) {
            state_->resetEntered=true;
            while(state_->blockReset)std::this_thread::sleep_for(1ms);
        }
    }
    uint32_t MaximumFrameLatency() const noexcept override { return 1; }
    screenshare::PresentationOutcome LastOutcome() const noexcept override { return state_->outcome; }
};
template<class F> void Await(F predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("Presentation worker timed out");
        std::this_thread::sleep_for(1ms);
    }
}
void Require(bool value, std::source_location where = std::source_location::current()) {
    if (!value) throw std::runtime_error("Presentation recovery assertion failed at line " + std::to_string(where.line()));
}
void NativeNavigationKeys(VideoFrameWidget& widget, QWidget* recipient) {
    using namespace screenshare::input;
    Require(recipient != nullptr);
    std::vector<Event> received;
    widget.setRemoteInputHandler([&](const auto& value) {
        if (auto event = MappedInput(value)) {
            const auto bytes = Encode({"navigation-test", 1, received.size() + 1, *event});
            auto decoded = Decode(bytes);
            Require(decoded.has_value());
            received.push_back(decoded->event);
        }
    });
    // Qt's Windows mapper uses E0xx, unlike the protocol's bit-8 E0 flag.
    for (const auto [qtKey, virtualKey, nativeScan] : {
            std::tuple{Qt::Key_Left, VK_LEFT, 0xe04b},
            std::tuple{Qt::Key_Up, VK_UP, 0xe048},
            std::tuple{Qt::Key_Right, VK_RIGHT, 0xe04d},
            std::tuple{Qt::Key_Down, VK_DOWN, 0xe050},
            std::tuple{Qt::Key_Control, VK_CONTROL, 0xe01d},
            std::tuple{Qt::Key_Alt, VK_MENU, 0xe038},
            std::tuple{Qt::Key_Enter, VK_RETURN, 0xe01c},
            std::tuple{Qt::Key_Escape, VK_ESCAPE, 0x01},
            std::tuple{Qt::Key_Tab, VK_TAB, 0x0f},
            std::tuple{Qt::Key_Left, VK_LEFT, 0x4b}, // Keypad with Num Lock off.
            std::tuple{Qt::Key_8, VK_NUMPAD8, 0x48}}) {
        for (bool down : {true, false}) {
            const auto before = received.size();
            QKeyEvent key(down ? QEvent::KeyPress : QEvent::KeyRelease,
                qtKey, Qt::NoModifier, nativeScan, virtualKey, 0);
            QApplication::sendEvent(recipient, &key);
            Require(received.size() == before + 1);
            const auto& event = received.back();
            const bool extended = (nativeScan & 0xff00) == 0xe000;
            Require(event.kind == Kind::Key && event.key == virtualKey && event.down == down);
            Require(event.scan == ((nativeScan & 0xff) | (extended ? 0x100 : 0)));
            Require(event.sourceGeneration == 1);
            const auto input = screenshare::WindowsKeyInput(event.key, event.scan, event.down);
            Require(input.ki.wScan == (nativeScan & 0xff));
            Require(input.ki.dwFlags == (KEYEVENTF_SCANCODE |
                (extended ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP)));
        }
    }
    widget.setRemoteInputHandler({});
}
void GameMappingScenario() {
    using namespace screenshare;
    RemoteInputEvent value;value.relativeMouse=true;value.sourceMapping={12,640,480,0,60,640,360};
    value.normX=-35;value.normY=70;
    auto motion=MappedInput(value);
    Require(motion && motion->kind==input::Kind::RelativePointer && motion->x==-35 && motion->y==70 && motion->sourceGeneration==12);
    value.kind=RemoteInputKind::MouseButton;value.button=4;value.pressed=true;
    auto button=MappedInput(value);Require(button && button->kind==input::Kind::RelativeButton && button->button==4 && button->down);
    value.kind=RemoteInputKind::MouseScroll;value.scrollX=-30;value.scrollY=120;
    auto wheel=MappedInput(value);Require(wheel && wheel->kind==input::Kind::RelativeWheel && wheel->wheelX==-30 && wheel->wheelY==120);
    value.sourceMapping={};Require(!MappedInput(value));
}
void NativeGameCaptureScenario() {
    auto state=std::make_shared<RendererEvidence>();
    VideoFrameWidget widget(nullptr,[state]{return std::make_unique<TestRenderer>(state);});
    widget.resize(320,180);widget.show();widget.activateWindow();QApplication::processEvents();
    screenshare::Nv12VideoFrame frame;frame.width=frame.height=2;frame.nv12.resize(6);frame.inputMapping={1,2,2,0,0,2,2};
    widget.setVideoFrame(std::move(frame));
    Await([&]{return widget.presentationStats().presentedFrames==1;});
    QApplication::processEvents();
    std::vector<screenshare::RemoteInputEvent> events;
    unsigned captureNotices=0;widget.gameMouseCaptureStarted=[&]{++captureNotices;};
    widget.setRemoteInputHandler([&](const auto& value){events.push_back(value);});
    widget.setControlCapture(true,true,true);widget.setGameMouseMode(true);
    auto* surface=widget.findChild<QWidget*>("D3DVideoSurface");Require(surface);
    auto click=[&] {
        const QPointF point(160,90);
        QMouseEvent down(QEvent::MouseButtonPress,point,point,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QMouseEvent up(QEvent::MouseButtonRelease,point,point,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(surface,&down);QApplication::sendEvent(surface,&up);
    };
    // Native registration/confinement only. The handler records events and never
    // injects into the OS or a game. Always release confinement during unwinding.
    click();Require(widget.gameMouseCaptured() && events.empty() && captureNotices==1);
    Require(surface->cursor().shape()==Qt::BlankCursor);
    auto checkClip=[&] {
        RECT client{},clip{};const auto handle=reinterpret_cast<HWND>(surface->winId());
        Require(GetClientRect(handle,&client) && GetClipCursor(&clip));
        POINT centre{client.right/2,client.bottom/2};Require(ClientToScreen(handle,&centre));
        Require(clip.left==centre.x && clip.top==centre.y && clip.right==centre.x+1 && clip.bottom==centre.y+1);
    };
    checkClip();widget.resize(400,240);QApplication::processEvents();checkClip();
    Await([&]{return widget.presentedInputMapping().Valid();});
    widget.setControlCapture(true,true,false);Require(surface->cursor().shape()==Qt::BlankCursor && captureNotices==1);
    QMouseEvent down(QEvent::MouseButtonPress,QPointF(160,90),QPointF(160,90),Qt::RightButton,Qt::RightButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&down);
    Require(events.size()==1 && events.back().relativeMouse && events.back().pressed);
    QWheelEvent wheel(QPointF(160,90),QPointF(160,90),QPoint(),QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(surface,&wheel);Require(events.size()==2 && events.back().relativeMouse && events.back().scrollY==120);
    widget.setControlCapture(false,false,false);Require(!widget.gameMouseCaptured());
    widget.setControlCapture(true,true,true);click();Require(widget.gameMouseCaptured());
    QFocusEvent blur(QEvent::FocusOut,Qt::OtherFocusReason);QApplication::sendEvent(surface,&blur);
    Require(!widget.gameMouseCaptured());
    click();Require(widget.gameMouseCaptured());widget.clearFrame();Require(!widget.gameMouseCaptured());
}
void HealthyPresentationRenewsRecovery() {
    using screenshare::media::PresentationRecovery;
    PresentationRecovery recovery;
    auto now = PresentationRecovery::Clock::now();
    unsigned resets = 0;
    auto reset = [&] { ++resets; };
    auto lost = []() -> bool { throw screenshare::PresentationError(DXGI_ERROR_DEVICE_REMOVED, "Isolated presentation outage exhausted the lifetime budget"); };
    for (unsigned outage = 1; outage <= 5; ++outage) {
        Require(!recovery.Present(lost, reset, now));
        Require(recovery.recoveries() == outage && resets == outage);
        now += 250ms;
        for (unsigned frame = 0; frame < 30; ++frame)
            Require(recovery.Present([] { return true; }, reset, now));
    }
    // A few valid pictures between errors, redraws of old pixels and skipped
    // frames must not turn a flapping device into an unlimited rebuild loop.
    for (unsigned outage = 1; outage <= 3; ++outage) {
        Require(!recovery.Present(lost, reset, now));
        now += 250ms;
        for (unsigned frame = 0; frame < 29; ++frame)
            Require(recovery.Present([] { return true; }, reset, now));
        for (unsigned redraw = 0; redraw < 100; ++redraw) {
            Require(recovery.Present([] { return true; }, reset, now, false));
            Require(!recovery.Present([] { return false; }, reset, now));
        }
    }
    bool failed = false;
    try { recovery.Present(lost, reset, now); }
    catch (const screenshare::PresentationError&) { failed = true; }
    Require(failed && recovery.recoveries() == 8 && resets == 9);
    unsigned terminalDraws = 0;
    failed = false;
    try { recovery.Present([&] { ++terminalDraws; return true; }, reset, now + 1h); }
    catch (const std::runtime_error&) { failed = true; }
    Require(failed && !terminalDraws);
    std::cout << "Five healthy-separated presentation outages recover; 29-frame bursts, redraws and skips retain the three-rebuild limit.\n";
}
void PresentationRecoveryScenario() {
    auto state = std::make_shared<RendererEvidence>();
    const auto mainThread = std::this_thread::get_id();
    {
        VideoFrameWidget widget(nullptr, [state] { return std::make_unique<TestRenderer>(state); });
        widget.setLowLatency(true);
        auto send = [&] {
            screenshare::Nv12VideoFrame frame; frame.width = frame.height = 2; frame.nv12.resize(6);
            frame.inputMapping={1,2,2,0,0,2,2};
            Require(widget.presentVideoFrameAsync(std::move(frame)));
            Await([&] { auto stats = widget.presentationStats(); return stats.enqueuedFrames == stats.presentedFrames + stats.droppedFrames; });
        };
        send(); Require(widget.presentationStats().presentedFrames == 1);
        Require(widget.presentationStats().inputMapping.generation==1);
        // A static stream supplies no new frame when the viewport changes.
        // Redrawing the retained image must update its input viewport too.
        widget.show();QApplication::processEvents();
        widget.resize(640,480);QApplication::processEvents();
        Await([&]{return widget.presentationStats().inputViewportWidth==640 &&
            widget.presentationStats().inputViewportHeight==480;});
        Require(widget.presentationStats().inputMapping.generation==1);
        using enum screenshare::PresentationOutcome;
        widget.showVideoSurface();QApplication::processEvents();
        const auto received=widget.presentationStats().frameReceivedAt;Require(received.has_value());
        Require(widget.hasFreshFrame(*received+VideoFrameWidget::FreshFrameTimeout-1ms));
        Require(!widget.hasFreshFrame(*received+VideoFrameWidget::FreshFrameTimeout));
        widget.resize(638,478);QApplication::processEvents();
        Await([&]{return widget.presentationStats().inputViewportWidth==638;});
        Require(widget.presentationStats().frameReceivedAt==received); // Redraw is not a new frame.
        unsigned downs=0,ups=0;
        widget.setControlCapture(true,true,true);
        widget.setRemoteInputHandler([&](const auto& value){
            if(auto event=MappedInput(value);event && event->kind==screenshare::input::Kind::Key) {
                if(event->down)++downs;else ++ups;
            }
        });
        // Six complete presses, two during skipped GPU presents. Previously
        // only four survived mapping validation, despite permission staying on.
        for(int press=0;press<6;++press) {
            state->outcome=(press==1 || press==4)?Busy:Presented;send();
            QKeyEvent down(QEvent::KeyPress,Qt::Key_D,Qt::NoModifier,0x20,0x44,0);
            QKeyEvent up(QEvent::KeyRelease,Qt::Key_D,Qt::NoModifier,0x20,0x44,0);
            QApplication::sendEvent(&widget,&down);QApplication::sendEvent(&widget,&up);
        }
        Require(downs==6 && ups==6);
        NativeNavigationKeys(widget, &widget);
        NativeNavigationKeys(widget, widget.findChild<QWidget*>("D3DVideoSurface"));
        unsigned shortcuts=0;
        QShortcut escape(QKeySequence(Qt::Key_Escape),&widget);
        QObject::connect(&escape,&QShortcut::activated,[&]{++shortcuts;});
        for(auto* recipient:{static_cast<QWidget*>(&widget),widget.findChild<QWidget*>("D3DVideoSurface")}) {
            QKeyEvent override(QEvent::ShortcutOverride,Qt::Key_Escape,Qt::NoModifier);
            override.ignore();QApplication::sendEvent(recipient,&override);Require(override.isAccepted());
        }
        Require(shortcuts==0);
        widget.setRemoteInputHandler({});
        const auto busyBefore=widget.presentationStats().renderer.busyDrops;
        for (const auto outcome : {Busy, Occluded, Minimized, Unavailable, Unknown}) {
            const auto priorFrame=widget.presentationStats().frameReceivedAt;
            state->outcome = outcome; send();
            Require(widget.presentationStats().renderer.outcome == outcome);
            Require(widget.presentationStats().inputMapping.Valid()==(outcome==Busy));
            Require(widget.presentationStats().frameReceivedAt==priorFrame);
        }
        const auto drops = widget.presentationStats().renderer;
        Require(drops.busyDrops == busyBefore+1 && drops.occludedDrops == 1 && drops.minimizedDrops == 1 && drops.unavailableDrops == 1);
        Require(drops.errors == 0 && drops.recoveries == 0 && PresentationDiagnosticsJson(drops)["lastErrorCode"].isNull());
        state->outcome = Presented;
        const auto previousDrops = widget.presentationStats().droppedFrames;
        Require(state->owner != mainThread);
        // A stalled renderer still has only one replaceable pending frame;
        // replaced retained buffers are released immediately by the handoff.
        state->block = true;
        screenshare::Nv12VideoFrame blocked; blocked.width = blocked.height = 2; blocked.nv12.resize(6);
        Require(widget.presentVideoFrameAsync(std::move(blocked)));
        Await([&] { return state->entered.load(); });
        Require(!widget.presentationStats().inputMapping.Valid()); // Queued is not displayed.
        bool bounded = true;
        std::weak_ptr<const uint8_t> previous;
        for (int frame = 0; frame < 1000; ++frame) {
            auto owner = std::shared_ptr<const uint8_t>(new uint8_t[6]{}, std::default_delete<const uint8_t[]>());
            screenshare::Nv12VideoFrame pending; pending.width = pending.height = 2;
            pending.retainedPixels = owner; pending.retainedBytes = 6;
            bounded &= widget.presentVideoFrameAsync(std::move(pending));
            bounded &= previous.expired();
            previous = owner;
            bounded &= widget.presentationStats().queuedFrames == 1;
        }
        state->block = false; // Always release before assertions or widget destruction.
        Await([&] { auto stats = widget.presentationStats(); return stats.enqueuedFrames == stats.presentedFrames + stats.droppedFrames; });
        Await([&] { return previous.expired(); });
        Require(bounded && widget.presentationStats().droppedFrames == previousDrops + 999);
        for (unsigned failure = 1; failure <= 3; ++failure) {
            state->failure = DXGI_ERROR_DEVICE_REMOVED;
            send(); Require(widget.presentationStats().recoveries == failure);
            Require(widget.presentationStats().renderer.lastError == DXGI_ERROR_DEVICE_REMOVED);
            const auto calls = state->calls.load();
            // The actual worker drops new frames during backoff without invoking
            // the renderer or retaining a failed frame for a later retry.
            for (int frame = 0; frame < 10; ++frame) send();
            Require(state->calls == calls);
            Require(widget.presentationStats().renderer.outcome == Backoff && widget.presentationStats().renderer.backoffDrops >= 10);
            state->failure = S_OK;
            std::this_thread::sleep_for(260ms);
            send(); Require(!widget.presentationStats().terminal);
        }
        state->failure = DXGI_ERROR_DEVICE_RESET;
        send(); Await([&] { return widget.presentationStats().terminal; });
        const auto calls = state->calls.load();
        for (int frame = 0; frame < 100; ++frame) send();
        Require(state->calls == calls && widget.presentationStats().recoveries == 3);
        Require(widget.presentationStats().renderer.outcome == Failed && widget.presentationStats().renderer.lastError == DXGI_ERROR_DEVICE_RESET);
        // Terminal exhaustion still requires an explicit session clear.
        widget.clearFrame(); Await([&] { return !widget.presentationStats().terminal; });
        state->failure = S_OK; send();
        Require(widget.presentationStats().recoveries == 0);
        Require(widget.presentationStats().renderer.lastError == S_OK);
        state->failure = E_INVALIDARG; send();
        Await([&] { return widget.presentationStats().terminal; });
        Require(widget.presentationStats().recoveries == 0);
        Require(PresentationDiagnosticsJson(widget.presentationStats().renderer)["lastErrorCode"] == "0x80070057");
        widget.clearFrame(); Await([&] { return !widget.presentationStats().terminal; });
        state->failure = DXGI_ERROR_DEVICE_HUNG; send();
        // Destruction below occurs during backoff; it must join without a timer
        // sleep and destroy the backend on its owning worker.
    }
    Require(state->destroyed && !state->wrongThread);
}
void RedrawCannotRenewPresentationRecovery() {
    auto state = std::make_shared<RendererEvidence>();
    FramePresentationSession session([state] { return std::make_unique<TestRenderer>(state); });
    const uint8_t pixels[6]{};
    const screenshare::Nv12D3D11Presenter::FrameView frame{2, 2, pixels, sizeof(pixels)};
    auto present = [&] { return session.Present(nullptr, 2, 2, false, true, frame); };
    using enum screenshare::PresentationOutcome;
    for (unsigned outage = 1; outage <= 3; ++outage) {
        state->failure = DXGI_ERROR_DEVICE_REMOVED;
        Require(!present() && session.statistics().recoveries == outage);
        state->failure = S_OK;
        std::this_thread::sleep_for(260ms);
        for (unsigned picture = 0; picture < 29; ++picture) Require(present());
        for (auto skipped : {Busy, Occluded, Minimized, Unavailable}) {
            state->outcome = skipped;
            for (unsigned redraw = 0; redraw < 30; ++redraw) {
                Require(session.Update(nullptr, 2, 2, false, true));
                Require(!present());
            }
        }
        state->outcome = Presented;
    }
    state->failure = DXGI_ERROR_DEVICE_RESET;
    Require(!present() && session.statistics().terminal);
    Require(session.statistics().recoveries == 3 && session.statistics().errors == 4);
    session.Clear();
    state->failure = S_OK;
    Require(present() && !session.statistics().terminal && session.statistics().recoveries == 0);
}
void ExpiredQueuedFrameIsNotPresented() {
    auto state = std::make_shared<RendererEvidence>();
    VideoFrameWidget widget(nullptr, [state] { return std::make_unique<TestRenderer>(state); });
    widget.show(); widget.showVideoSurface(); QApplication::processEvents();
    auto send = [&](auto received, uint64_t generation) {
        screenshare::Nv12VideoFrame frame;
        frame.width = frame.height = 2; frame.nv12.resize(6);
        frame.inputMapping = {generation, 2, 2, 0, 0, 2, 2};
        frame.receivedAt = received;
        Require(widget.presentVideoFrameAsync(std::move(frame)));
        Await([&] {
            const auto stats = widget.presentationStats();
            return stats.enqueuedFrames == stats.presentedFrames + stats.droppedFrames;
        });
    };
    const auto first = std::chrono::steady_clock::now() - 250ms;
    send(first, 1);
    auto stats = widget.presentationStats();
    Require(stats.presentedFrames == 1 && stats.frameReceivedAt == first);
    const auto before = state->calls.load();
    send(std::chrono::steady_clock::now() - 3s, 2);
    stats = widget.presentationStats();
    Require(stats.droppedFrames == 1 && state->calls == before && stats.frameReceivedAt == first && stats.inputMapping.generation == 1);
    const auto resumed = std::chrono::steady_clock::now();
    send(resumed, 3);
    stats = widget.presentationStats();
    Require(stats.presentedFrames == 2 && stats.frameReceivedAt == resumed && stats.inputMapping.generation == 3);
}
void HealthyWidgetPlaybackRenewsRecovery() {
    auto state = std::make_shared<RendererEvidence>();
    VideoFrameWidget widget(nullptr, [state] { return std::make_unique<TestRenderer>(state); });
    widget.setLowLatency(true);
    auto send = [&] {
        screenshare::Nv12VideoFrame frame;
        frame.width = frame.height = 2; frame.nv12.resize(6);
        Require(widget.presentVideoFrameAsync(std::move(frame)));
        Await([&] {
            const auto stats = widget.presentationStats();
            return stats.enqueuedFrames == stats.presentedFrames + stats.droppedFrames;
        });
    };
    for (unsigned outage = 1; outage <= 5; ++outage) {
        state->failure = DXGI_ERROR_DEVICE_REMOVED;
        send();
        Require(widget.presentationStats().recoveries == outage && !widget.presentationStats().terminal);
        state->failure = S_OK;
        std::this_thread::sleep_for(260ms);
        const auto before = widget.presentationStats().presentedFrames;
        for (unsigned picture = 0; picture < 30; ++picture) send();
        Require(widget.presentationStats().presentedFrames == before + 30);
    }
    Require(widget.presentationStats().presentErrors == 5 && widget.presentationStats().recoveries == 5);
    Require(widget.presentationStats().maximumFrameLatency == 1 && !state->wrongThread);
}
void ClearedPresentationCannotResumeInput() {
    auto state=std::make_shared<RendererEvidence>();
    VideoFrameWidget widget(nullptr,[state]{return std::make_unique<TestRenderer>(state);});
    struct Unblock {
        std::shared_ptr<RendererEvidence> state;
        ~Unblock(){state->block=false;state->blockReset=false;}
    } unblock{state};
    widget.show();widget.showVideoSurface();QApplication::processEvents();
    state->block=true;
    screenshare::Nv12VideoFrame frame;frame.width=frame.height=2;frame.nv12.resize(6);
    frame.inputMapping={1,2,2,0,0,2,2};
    Require(widget.presentVideoFrameAsync(std::move(frame)));
    Await([&]{return state->entered.load();});
    Require(!widget.hasFreshFrame() && !widget.presentationStats().frameReceivedAt);
    state->blockReset=true;widget.clearFrame();state->block=false;
    // Hold the queued Clear inside the backend. The preceding blocked present
    // has completed, but its late result must already have been rejected.
    Await([&]{return state->resetEntered.load();});
    const auto afterClear=widget.presentationStats();
    state->blockReset=false;
    Require(!afterClear.frameReceivedAt && !afterClear.inputMapping.Valid());
}
}

namespace {

bool Check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
    }
    return condition;
}

} // namespace

int main(int argc, char** argv)
{
    if(auto result=quiet_test::RunOnPrivateDesktop())return *result;
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication application(argc, argv);
    try {
        ExpiredQueuedFrameIsNotPresented();
        HealthyPresentationRenewsRecovery();RedrawCannotRenewPresentationRecovery();HealthyWidgetPlaybackRenewsRecovery();
        GameMappingScenario();PresentationRecoveryScenario();ClearedPresentationCannotResumeInput();
        if(argc==2 && std::string(argv[1])=="--game-mouse")NativeGameCaptureScenario();
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    VideoFrameWidget widget;
    std::vector<screenshare::RemoteInputEvent> inputs;
    widget.setRemoteInputHandler([&](const screenshare::RemoteInputEvent& input) {
        inputs.push_back(input);
    });
    widget.setControlCapture(true, true, true);
    widget.resize(100,100);
    screenshare::Nv12VideoFrame preview;preview.width=preview.height=2;preview.nv12.resize(6);
    widget.setVideoFrame(std::move(preview));

    QKeyEvent press(
        QEvent::KeyPress,
        Qt::Key_A,
        Qt::NoModifier,
        0x1e,
        0x41,
        0,
        QStringLiteral("a"),
        false,
        1);
    QApplication::sendEvent(&widget, &press);
    QKeyEvent repeatPress(
        QEvent::KeyPress,
        Qt::Key_A,
        Qt::NoModifier,
        0x1e,
        0x41,
        0,
        QStringLiteral("a"),
        true,
        1);
    QApplication::sendEvent(&widget, &repeatPress);
    QKeyEvent repeatRelease(
        QEvent::KeyRelease,
        Qt::Key_A,
        Qt::NoModifier,
        0x1e,
        0x41,
        0,
        QStringLiteral("a"),
        true,
        1);
    QApplication::sendEvent(&widget, &repeatRelease);
    QKeyEvent release(
        QEvent::KeyRelease,
        Qt::Key_A,
        Qt::NoModifier,
        0x1e,
        0x41,
        0,
        QStringLiteral("a"),
        false,
        1);
    QApplication::sendEvent(&widget, &release);

    bool ok = Check(inputs.size() == 3, "auto-repeat release is suppressed");
    ok &= Check(
        inputs.size() == 3 &&
            inputs[0].kind == screenshare::RemoteInputKind::Key &&
            inputs[0].pressed &&
            inputs[1].pressed &&
            !inputs[2].pressed,
        "key repeat keeps one held key until the physical release");

    inputs.clear();
    QWheelEvent precisionWheel(
        QPointF(10, 10),
        QPointF(10, 10),
        QPoint(0, 15),
        QPoint(),
        Qt::NoButton,
        Qt::NoModifier,
        Qt::ScrollUpdate,
        false);
    QApplication::sendEvent(&widget, &precisionWheel);
    ok &= Check(
        inputs.size() == 1 &&
            inputs[0].kind == screenshare::RemoteInputKind::MouseScroll &&
            inputs[0].scrollX == 0 &&
            inputs[0].scrollY == 120,
        "pixel-only precision scrolling converts to Win32 wheel units");

    inputs.clear();
    QWheelEvent highResolutionWheel(
        QPointF(10, 10),
        QPointF(10, 10),
        QPoint(0, 15),
        QPoint(0, 30),
        Qt::NoButton,
        Qt::NoModifier,
        Qt::ScrollUpdate,
        false);
    QApplication::sendEvent(&widget, &highResolutionWheel);
    ok &= Check(
        inputs.size() == 1 && inputs[0].scrollY == 30,
        "high-resolution angle delta is preserved when available");

    return ok ? 0 : 1;
}

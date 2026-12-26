#include "QuietTestDesktop.h"
#include "ui/RoomSessionWindow.h"
#include "ui/PictureInPicture.h"
#include "ui/RoomShareStill.h"
#include "ui/SourcePickerDialog.h"
#include "ui/SourcePreviewLabel.h"
#include "ui/RoomGamepadControl.h"
#include "ui/SessionDetailsWidget.h"
#include "ui/PeerDiagnosticsWidget.h"
#include <QTabWidget>
#include <QJsonArray>
#include <QSlider>
#include "RecordingGamepadSink.h"
#include "SharedRoomPreview.h"
#include "RecordingDesktopInput.h"
#include "WindowPlacementChecks.h"
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include "shared/RoomLink.h"
#include "shared/StreamPreferencesJson.h"
#include "shared/RoomStreamDiagnostics.h"
#include "shared/RoomDiagnosticReport.h"
#include "shared/PresentationDiagnostics.h"
#include <QClipboard>
#include "ui/RoomBrowserWindow.h"
#include "ui/SharedRoomPage.h"
#include "ui/RoomVoiceBar.h"
#include "ui/AppPreferences.h"
#include <QProgressBar>
#include "ui/RoomApplication.h"
#include "ui/Toast.h"
#include <QScreen>
#include "shared/RoomLaunch.h"
#include "shared/RoomEndNotice.h"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTcpServer>
#include <QTcpSocket>
#include <QStackedWidget>
#include "ui/VideoFrameWidget.h"
#include "media/webrtc/NativeRoomRuntime.h"
#include "media/webrtc/MfVideoEncoderFactory.h"
#include "media/webrtc/MfVideoDecoderFactory.h"
#include "media/webrtc/PcmAudioDeviceModule.h"
#include "../tools/webrtc-proof/SyntheticAudio.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/win32_socket_init.h"
#include "rtc_base/logging.h"
#include <QApplication>
#include <QEventLoop>
#include <QFocusEvent>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QLineEdit>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QCheckBox>
#include <QComboBox>
#include <QButtonGroup>
#include <QListWidget>
#include <QToolButton>
#include <QAbstractItemView>
#include <QScrollBar>
#include <QDialog>
#include <QFileDialog>
#include <QTreeView>
#include <QListView>
#include <QFileSystemModel>
#include <QAction>
#include <QMenu>
#include <QProcess>
#include <QScrollArea>
#include <QFrame>
#include <QShowEvent>
#include <QDir>
#include <QFontDatabase>
#include <QPlainTextEdit>
#include <iostream>
#include <deque>
#include <source_location>
#include "core/WindowsMediaRuntime.h"
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
#include "../tools/webrtc-proof/CaptureTestWindow.h"
#include "render/Nv12D3D11Presenter.h"
#include "shared/LatestRoomVideoFrame.h"
#include <dxgi.h>
HWND captureWindow = nullptr;
#endif
using namespace screenshare::media;
using namespace screenshare::v2;
using namespace std::chrono_literals;
void Check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) throw std::runtime_error("Room UI proof failed at " + std::to_string(where.line()));
}
template<class F> void Wait(F condition, std::source_location where = std::source_location::current()) {
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!condition()) {
        Check(std::chrono::steady_clock::now() < deadline, where);
        QCoreApplication::processEvents(); std::this_thread::sleep_for(1ms);
    }
}
struct ShortcutChecks {
    static void run() {
        Check(qEnvironmentVariableIsSet("SCREENSHARE_PRIVATE_TEST_DESKTOP"));
        QTemporaryDir folder;
        Check(folder.isValid());
        RoomProfile profile(folder.filePath("shortcuts.ini"));
        using Keys = GlobalShortcuts;
        Keys keys(profile);
        int toggles=0;
        keys.triggered=[&](Keys::Action action,bool pressed){Check(action==Keys::Playback && pressed);++toggles;};
        const QKeyCombination mute(Qt::ControlModifier|Qt::ShiftModifier, Qt::Key_M);
        Check(keys.assign(Keys::Playback,mute).isEmpty());
        Check(!keys.assign(Keys::Talk,mute).isEmpty());
        Check(!keys.assign(Keys::Talk,QKeyCombination(Qt::Key_W)).isEmpty());
        Check(!keys.assign(Keys::Talk,QKeyCombination(Qt::ShiftModifier,Qt::Key_F1)).isEmpty());
        for(auto key:{Qt::Key_P,Qt::Key_F,Qt::Key_Q,Qt::Key_F12})
            Check(!keys.assign(Keys::Share,QKeyCombination(Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier,key)).isEmpty());
        // Reserve the same key in a different window, then simulate Windows
        // delivering the registered thread message without generating keystrokes.
        QWidget other;
        const auto hwnd=reinterpret_cast<HWND>(other.winId());
        constexpr auto mods=MOD_CONTROL|MOD_SHIFT;
        Check(RegisterHotKey(hwnd,12,mods,'M'));
        keys.setActive(true);
        Check(!keys.unavailable().isEmpty());
        Check(UnregisterHotKey(hwnd,12));
        keys.setActive(false);
        keys.setActive(true);
        Check(keys.unavailable().isEmpty() && !RegisterHotKey(hwnd,12,mods,'M'));
        auto post=[&](int id){Check(PostThreadMessageW(GetCurrentThreadId(),WM_HOTKEY,id,MAKELPARAM(mods,'M')));};
        const int id=keys.entries_[Keys::Playback].registration;
        post(id);
        Wait([&]{return toggles==1;});
        keys.setRecording(true);
        Check(RegisterHotKey(hwnd,12,mods,'M'));
        Check(!keys.assign(Keys::Playback,mute).isEmpty());
        Check(UnregisterHotKey(hwnd,12));
        keys.setRecording(false);
        post(id);
        post(keys.entries_[Keys::Playback].registration);
        QApplication::processEvents();
        Check(toggles==2);
        // Only simulate the physical hold. Use the actual dispatcher and release
        // timer so that the test never has to press keys on the interactive desktop.
        bool held=true;
        int starts=0,stops=0;
        keys.held_=[&](QKeyCombination keys){Check(keys.key()==Qt::Key_F8);return held;};
        keys.triggered=[&](Keys::Action action,bool pressed){
            Check(action==Keys::Talk);
            if(pressed)++starts;else ++stops;
        };
        Check(keys.assign(Keys::Talk,QKeyCombination(Qt::Key_F8)).isEmpty());
        auto talk=[&]{Check(PostThreadMessageW(GetCurrentThreadId(),WM_HOTKEY,
            keys.entries_[Keys::Talk].registration,MAKELPARAM(0,VK_F8)));};
        talk();talk();
        Wait([&]{return starts==1;});
        held=false;
        Wait([&]{return stops==1;});
        talk();QApplication::processEvents();
        Check(starts==1 && !keys.release_.isActive());
        held=true;talk();Wait([&]{return starts==2;});
        keys.setActive(false);
        Check(stops==2 && !keys.release_.isActive());
        Check(RegisterHotKey(hwnd,12,mods,'M'));
        Check(UnregisterHotKey(hwnd,12));
        Keys reopened(profile);
        Check(reopened.binding(Keys::Playback)==keys.binding(Keys::Playback));
        Check(reopened.clear(Keys::Playback).isEmpty());
        Check(Keys(profile).binding(Keys::Playback).isEmpty());
    }
};
void RespondToInputRequest(RoomSessionWindow& host, uint8_t capability, bool allow=true, const std::string& peer={}) {
    QPushButton* control=nullptr;
    Wait([&] {
        for(auto* button:host.findChildren<QPushButton*>("PeerCapability"))if(button->property("capability").toUInt()==capability &&
            (peer.empty() || button->property("peerId").toString().toStdString()==peer))
            control=button;
        return control && control->isEnabled() && control->property("pendingRequest").toBool();
    });
    Check(!host.findChild<QPushButton*>("acceptPeerRequest") && !host.findChild<QPushButton*>("denyPeerRequest"));
    control->click();
    auto* menu=control->findChild<QMenu*>("PeerRequestMenu");Check(menu && menu->isVisible());
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);
        Check(host.grab().save(QDir(output).filePath(QString("host-request-%1.png").arg(capability))));
        Check(menu->grab().save(QDir(output).filePath(QString("host-request-menu-%1.png").arg(capability))));
    }
    auto* action=menu->findChild<QAction*>(allow?"allowRequestedControl":"denyRequestedControl");Check(action && action->isEnabled());
    Check(action->text()==QString("%1 %2").arg(allow?"Allow":"Deny",capability==screenshare::input::Mouse?"mouse":capability==screenshare::input::Keyboard?"keyboard":"controller"));
    action->trigger();menu->close();
}
void WindowKeyboardControlScenario() {
    using namespace screenshare::input;
    auto target=std::make_shared<DesktopTargetState>();
    target->Publish({1,123,42,0,0,640,480});
    auto evidence=std::make_shared<DesktopInputEvidence>();
    auto sink=std::make_shared<DesktopSink>(target,nullptr,
        [evidence](auto,uint8_t){return std::make_unique<RecordingDesktopDevice>(evidence);});
    // Use the production runtime's startup permission policy. A bare Service
    // misses source-specific configuration applied before any viewer joins.
    NativeRoomRuntimeOptions options;
    options.initialCapture.kind=CaptureKind::Window;options.initialCapture.window=123;
    options.inputSink=sink;
    options.engine=[] {return std::unique_ptr<MediaEngine>{};}; // No media peers in this control fixture.
    options.capture=[] {return std::make_unique<SyntheticCaptureSource>(64,64);};
    options.captureForSelection=[](auto){return []{return std::make_unique<SyntheticCaptureSource>(64,64);};};
    options.deliver=[](auto&,const auto&) {};
    auto runtime=CreateNativeRoomRuntime({true,"window-input","host"},[](const auto&,auto){return true;},std::move(options));
    auto host=std::dynamic_pointer_cast<Service>(runtime->Input());Check(bool(host));
    Service viewer(false);host->Bind("viewer","window-input",true);viewer.Bind("host","window-input",true);
    auto pump=[&] {
        target->Touch({1,123,42,0,0,640,480});
        for(const auto& packet:host->Drain("viewer",true,true))viewer.Receive("host",packet.reliable,packet.bytes);
        for(const auto& packet:viewer.Drain("host",true,true))host->Receive("viewer",packet.reliable,packet.bytes);
    };
    RoomStatus room;room.phase=RoomPhase::Active;
    room.capture.selected.kind=CaptureKind::Window;room.capture.selected.window=123;
    room.members={{"host","Host",true},{"viewer","Viewer",false}};
    RoomGamepadControl controls(true,[host]{return host;},[&room]{return room;},nullptr);
    controls.resize(420,180);controls.show();
    QPushButton* keyboard=nullptr;
    Wait([&] {
        pump();
        for(auto* button:controls.findChildren<QPushButton*>("PeerCapability"))if(button->property("capability").toUInt()==Keyboard)keyboard=button;
        return keyboard && keyboard->isEnabled() && viewer.Read().front().permission;
    });
    Check(keyboard->toolTip().contains("not focused"));
    Check(host->Grant("viewer",Mouse));
    // The permission acknowledgement can precede the UI's pending-state tick.
    // Wait until the button can accept a click, as a user must do.
    Wait([&]{pump();return viewer.Read().front().granted==Mouse && keyboard->isEnabled();});
    keyboard->click(); // Add keyboard to working mouse control at window startup.
    Wait([&]{pump();return viewer.Read().front().granted==(Mouse|Keyboard) && keyboard->isChecked();});
    Event key;key.kind=Kind::Key;key.key=65;key.down=true;key.sourceGeneration=target->Read().generation;
    Check(viewer.Submit("host",key));
    Wait([&]{pump();return evidence->keys>0;});
    host->Revoke("viewer");
    Wait([&]{pump();return !viewer.Read().front().granted && !keyboard->isChecked();});
    Check(viewer.Request("host",Keyboard));
    Wait([&]{pump();return keyboard->property("pendingRequest").toBool();});
    keyboard->click();
    auto* menu=keyboard->findChild<QMenu*>("PeerRequestMenu");Check(menu && menu->isVisible());
    auto* allow=menu->findChild<QAction*>("allowRequestedControl");Check(allow && allow->isEnabled());
    allow->trigger();menu->close();
    Wait([&]{pump();return viewer.Read().front().granted==Keyboard && keyboard->isChecked();});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);Check(controls.grab().save(QDir(output).filePath("window-keyboard-granted.png")));
    }
    const auto permission=viewer.Read().front().permission;
    Check(viewer.SubmitIfCurrent("host",permission,key));
    Wait([&]{pump();return evidence->keyHeld.load();});
    auto replacement=room.capture.selected;replacement.window=456;
    auto switched=runtime->SwitchCaptureSource(replacement);
    Check(!evidence->keyHeld);
    Check(!host->Grant("viewer",Keyboard));
    Wait([&]{pump();return !evidence->keyHeld && !viewer.Read().front().granted;});
    Check(!viewer.SubmitIfCurrent("host",permission,key));
    controls.close();host->Close();viewer.Close();
}
void DetailsSnapshotScenario() {
    SessionDetailsWidget details(true);
    RoomStatus status;status.phase=RoomPhase::Active;
    status.members={{"host","Host",true},{"first","Same name",false},{"second","Same name",false}};
    PeerStreamStatus first;first.peerId="first";first.recovery.state=PeerLifecycleState::Connected;
    first.observedRevision=1;first.width=640;first.height=360;first.transportSendBps=1000000;
    first.sender.rttMs=0;first.sender.encodedFps=30;first.sender.encoder=CodecImplementation::MfH264Software;
    first.sender.targetVideoBps=12000000;
    first.appliedRevision=1;first.appliedVideoBitrateBps=12000000;
    ReceiverVideoObservation decoded;decoded.width=320;decoded.height=180;decoded.fpsMilli=17000;first.receiver.observation=decoded;
    PeerStreamStatus second;second.peerId="second";second.recovery.state=PeerLifecycleState::Connecting;
    status.stream.peers={first,second};details.Update(status);
    auto metric=[&](const char* name){return details.findChild<QLabel*>(name)->text();};
    auto* viewers=details.findChild<QComboBox*>("detailsViewer");
    Check(viewers->count()==2 && viewers->itemText(0)!=viewers->itemText(1));
    Check(metric("detailsRtt")=="0 ms" && metric("detailsTraffic")=="1.00 Mbps");
    Check(metric("detailsDecodedSize")=="320 × 180" && metric("detailsDecodedFps")=="17.0 FPS");
    PeerDiagnosticsWidget technical;technical.Update(status);
    Check(technical.findChild<QTableWidget*>("peerDiagnostics")->item(0,0)->toolTip().contains("Encoder target: 12.00 Mbps"));
    status.stream.capture.state=HostMediaState::Minimized;details.Update(status);
    Check(metric("detailsVideoState")=="Shared window minimized" && details.findChild<QLabel*>("detailsNotice")->text().contains("Restore"));
    status.stream.capture.state=HostMediaState::Running;
    details.SelectPeer("second");Check(metric("detailsTraffic")=="Not available");
    std::swap(status.members[1],status.members[2]);status.members[1].nickname="Long <viewer> name & details remain plain text";
    details.Update(status);Check(details.SelectedPeer()=="second");
    details.SelectPeer("first");status.stream.peers[0].transportSampleStale=true;status.stream.peers[0].receiver.stale=true;details.Update(status);
    Check(metric("detailsRtt")=="Stale" && metric("detailsTraffic")=="Stale" && metric("detailsDecodedSize")=="Stale");
    status.members.resize(1);status.stream.peers.clear();details.Update(status);
    Check(!viewers->isEnabled() && metric("detailsConnectionState")=="Waiting for viewers");
    SessionDetailsWidget viewer(false);status.playback.selected.muted=true;status.playback.selected.volume=42;
    viewer.Update(status);viewer.SetVideo({640,360},17);
    Check(viewer.findChild<QLabel*>("detailsAudioState")->text()=="Muted");
    Check(viewer.findChild<QLabel*>("detailsAudioSource")->text()=="42%");
    Check(viewer.findChild<QLabel*>("detailsDecodedSize")->text()=="640 × 360");
    status.phase=RoomPhase::Stopped;viewer.Update(status);
    Check(viewer.findChild<QLabel*>("detailsConnectionState")->text()=="Stopped");
    Check(viewer.findChild<QLabel*>("detailsDecodedSize")->text()=="Not available");
}
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
// Inject typed loss after actual GPU work, then let the production worker tear
// down/recreate real resources. This is not a physical driver-removal test.
class FaultingNativeRenderer final : public FramePresentationBackend {
    std::unique_ptr<FramePresentationBackend> native_ = CreateNativeFramePresentation();
    std::shared_ptr<std::atomic_bool> fail_;
public:
    explicit FaultingNativeRenderer(std::shared_ptr<std::atomic_bool> fail) : fail_(std::move(fail)) {}
    bool Present(HWND window, uint32_t width, uint32_t height, bool smooth, bool lowLatency,
        const screenshare::Nv12D3D11Presenter::FrameView& frame, screenshare::Nv12D3D11Presenter::ScaleMode scale) override {
        const bool result = native_->Present(window, width, height, smooth, lowLatency, frame, scale);
        if (fail_->exchange(false)) throw screenshare::PresentationError(DXGI_ERROR_DEVICE_REMOVED, "Injected native loss");
        return result;
    }
    void Update(HWND window, uint32_t width, uint32_t height, bool smooth, bool lowLatency, screenshare::Nv12D3D11Presenter::ScaleMode scale) override {
        native_->Update(window, width, height, smooth, lowLatency, scale);
    }
    void Reset() noexcept override { native_->Reset(); }
    uint32_t MaximumFrameLatency() const noexcept override { return native_->MaximumFrameLatency(); }
    screenshare::PresentationOutcome LastOutcome() const noexcept override { return native_->LastOutcome(); }
};
void NativePresentationRecovery() {
    auto fail = std::make_shared<std::atomic_bool>(false);
    VideoFrameWidget widget(nullptr, [fail] { return std::make_unique<FaultingNativeRenderer>(fail); });
    widget.resize(320, 180); widget.setLowLatency(true); widget.show();
    // The fixture hides helper consoles via STARTUPINFO. Windows can apply that
    // state to the first GUI ShowWindow as well, despite Qt reporting visible.
    // Explicitly show only this test-owned window, without taking activation.
    ShowWindow(reinterpret_cast<HWND>(widget.winId()), SW_SHOWNOACTIVATE);
    Check(IsWindowVisible(reinterpret_cast<HWND>(widget.winId())));
    auto gpu = std::make_shared<D3dVideoDevice>();
    const std::vector<uint8_t> pixels(320 * 180 * 3 / 2, 128);
    auto texture = gpu->UploadNv12(320, 180, pixels);
    auto native = std::make_shared<RetainedRoomGpuFrame>(texture);
    bool useGpu = true;
    auto send = [&] {
        screenshare::Nv12VideoFrame frame; frame.width = 320; frame.height = 180;
        if (useGpu) frame.native = native;
        else frame.nv12 = pixels;
        Check(widget.setVideoFrame(std::move(frame)));
    };
    try { Wait([&] { send(); return widget.presentedFrameCount() >= 3; }); }
    catch (...) {
        const auto stats = widget.presentationStats();
        const auto hwnd = reinterpret_cast<HWND>(widget.winId());
        std::cerr << "native-presentation-start: qtVisible=" << widget.isVisible()
            << " winVisible=" << IsWindowVisible(hwnd) << " minimized=" << IsIconic(hwnd)
            << " presented=" << stats.presentedFrames << " enqueued=" << stats.enqueuedFrames
            << " outcome=" << int(stats.renderer.outcome) << " occluded=" << stats.renderer.occludedDrops
            << " errors=" << stats.presentErrors << " code=" << stats.renderer.lastError << '\n';
        throw;
    }
    for (unsigned attempt = 1; attempt <= 3; ++attempt) {
        *fail = true;
        Wait([&] { send(); return widget.presentationStats().recoveries == attempt; });
        const auto presented = widget.presentedFrameCount();
        Wait([&] { send(); return widget.presentedFrameCount() >= presented + 3; });
        Check(!widget.presentationStats().terminal && widget.presentationStats().maximumFrameLatency == 1);
    }
    *fail = true;
    Wait([&] { send(); return widget.presentationStats().terminal; });
    Check(widget.presentationStats().recoveries == 3);
    widget.clearFrame(); Wait([&] { return !widget.presentationStats().terminal; });
    const auto presented = widget.presentedFrameCount();
    Wait([&] { send(); return widget.presentedFrameCount() >= presented + 3; });
    Check(widget.presentationStats().recoveries == 0);
    // Four isolated losses must recover in one widget/session once actual fresh
    // GPU presents demonstrate healthy playback. Keep totals for diagnostics.
    for (unsigned outage = 1; outage <= 4; ++outage) {
        const auto healthyGoal = widget.presentedFrameCount() + 30;
        Wait([&] { send(); return widget.presentedFrameCount() >= healthyGoal; });
        *fail = true;
        Wait([&] { send(); return widget.presentationStats().recoveries == outage; });
        const auto recoveredGoal = widget.presentedFrameCount() + 3;
        Wait([&] { send(); return widget.presentedFrameCount() >= recoveredGoal; });
        Check(!widget.presentationStats().terminal && widget.presentationStats().maximumFrameLatency == 1);
    }
    Check(widget.presentationStats().presentErrors == 8);
    widget.clearFrame(); Wait([&] { return !widget.presentationStats().terminal; });
    Wait([&] { send(); return widget.presentationStats().recoveries == 0 && widget.presentationStats().maximumFrameLatency == 1; });
    // The presenter sees a native child surface, while only its parent shell is
    // minimized. Drops must avoid GPU work/recovery and restore on a fresh frame.
    const auto errors = widget.presentationStats().presentErrors;
    widget.showMinimized();
    Wait([&] { send(); return widget.presentationStats().renderer.minimizedDrops >= 3; });
    const auto minimizedFrames = widget.presentedFrameCount();
    for (int i = 0; i < 10; ++i) { send(); QCoreApplication::processEvents(); }
    Check(widget.presentedFrameCount() == minimizedFrames);
    widget.showNormal();
    Wait([&] { send(); return widget.presentedFrameCount() >= minimizedFrames + 3; });
    widget.hide();
    Wait([&] { send(); return widget.presentationStats().renderer.unavailableDrops >= 3; });
    widget.show();
    const auto hiddenFrames = widget.presentedFrameCount();
    Wait([&] { send(); return widget.presentedFrameCount() >= hiddenFrames + 3; });
    Check(widget.presentationStats().presentErrors == errors && widget.presentationStats().recoveries == 0);
    // Switch between GPU output and software fallback on the same widget/device.
    for (bool mode : {false, true, false, true}) {
        useGpu = mode;
        const auto previous = widget.presentedFrameCount();
        Wait([&] { send(); return widget.presentedFrameCount() >= previous + 3; });
    }
    Check(gpu->readbackCount() == 0 && widget.presentationStats().maximumFrameLatency == 1);
}
#endif
class ClosingCapture final : public ICaptureSource {
    std::unique_ptr<ICaptureSource> source_;
    std::shared_ptr<std::atomic_bool> closed_;
    std::shared_ptr<std::atomic_bool> minimized_;
    std::shared_ptr<std::atomic_bool> failed_;
public:
    ClosingCapture(std::unique_ptr<ICaptureSource> source,std::shared_ptr<std::atomic_bool> closed,std::shared_ptr<std::atomic_bool> minimized={},std::shared_ptr<std::atomic_bool> failed={})
        : source_(std::move(source)),closed_(std::move(closed)),minimized_(std::move(minimized)),failed_(std::move(failed)) {}
    void Start() override {source_->Start();}
    std::optional<CaptureSample> Poll() override {
        if(closed_ && closed_->load())throw std::runtime_error("Selected test window closed");
        if(failed_ && failed_->load())throw std::runtime_error("Injected source read failure");
        if(minimized_ && minimized_->load())return {};
        return source_->Poll();
    }
    bool Closed() const override {return closed_ && closed_->load();}
    bool Minimized() const override {return (minimized_ && minimized_->load()) || source_->Minimized();}
    void Retire() noexcept override {source_->Retire();}
    void Rebuild() override {source_->Rebuild();}
};
AudioDevices::List TestAudioDevices(RoomProfile::Device role) {
    using Source = screenshare::AudioCaptureSource;
    if (role == RoomProfile::Device::Microphone)
        return {{Source::Microphone,L"mic-id",L"USB microphone"}, {Source::Microphone,L"mic-id-2",L"USB microphone"}};
    const bool chat = role == RoomProfile::Device::VoiceOutput;
    return {{Source::SystemOutput,L"headset-id",L"SteelSeries Sonar - Gaming",!chat},
            {Source::SystemOutput,L"speaker-id",L"SteelSeries Sonar - Chat",chat}};
}
void SelectAudioDevice(QWidget* owner, const char* name, int index) {
    auto* field = owner->findChild<QComboBox*>(name);
    Check(field && field->isVisible() && index < field->count());
    field->setCurrentIndex(index);
    field->activated(index);
}
QtRoomSession::Factory Factory(std::shared_ptr<proof::AudioEvidence> audio, QSize captureSize=QSize(320,180), std::shared_ptr<std::atomic_bool> closed={}, std::shared_ptr<std::atomic_bool> minimized={}, std::shared_ptr<std::atomic_bool> failed={}, webrtc::scoped_refptr<webrtc::I420Buffer> example={}) {
    return [audio,captureSize,closed,minimized,failed,example](WindowsRoomRuntimeOptions windows) -> RoomRuntimeFactory {
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        windows.capture.sourceType = screenshare::CaptureSourceType::Window;
        windows.capture.windowHandle = reinterpret_cast<uint64_t>(captureWindow);
        windows.audioEndpoints = proof::SyntheticAudio(audio);
        windows.audioForSelection = [audio](auto selection) { return proof::SyntheticAudioSelectionWithEvidence(selection, audio); };
        windows.playbackForSelection = [audio](auto selection) { return proof::SyntheticPlayback(selection, audio); };
        return WindowsRoomRuntimeFactory(std::move(windows));
#else
        return [windows, audio,captureSize,closed,minimized,failed,example](auto identity, auto send) {
            NativeRoomRuntimeOptions options; options.preferences = windows.preferences; options.frames = windows.frames;
            options.presentation = windows.presentation;
            options.viewerQuality = windows.viewerQuality;
            options.inputSink = windows.inputSink;
            auto endpoints = proof::SyntheticAudio(audio);
            if (!identity.host) {
                options.playback = std::make_shared<PlaybackControl>(PlaybackSelection{windows.playbackDeviceId, windows.playbackVolume, windows.playbackMuted}, endpoints.playout);
                endpoints.playout = [control = options.playback] { return std::make_unique<ControlledPcmPlayout>(control); };
                options.playbackForSelection = [audio](auto selection) { return proof::SyntheticPlayback(selection, audio); };
            }
            if (identity.host) {
                options.audioSwitch = std::make_shared<AudioSwitchControl>(AudioSelection{}, endpoints.capture, ProcessMicrophone);
                endpoints.capture = [control = options.audioSwitch] { return std::make_unique<SwitchablePcmCapture>(control); };
                options.audioForSelection = [audio](auto selection) { return proof::SyntheticAudioSelectionWithEvidence(selection, audio); };
            }
            options.engine = [endpoints] {
                return std::make_unique<MediaEngine>(CreatePcmAudioDeviceModule(endpoints,
                    std::make_shared<PcmAudioDiagnostics>()), std::make_unique<MfVideoEncoderFactory>(), std::make_unique<MfVideoDecoderFactory>());
            };
            options.capture = [captureSize] { return std::make_unique<SyntheticCaptureSource>(captureSize.width(), captureSize.height(), 30); };
            if(windows.inputTarget)options.capture=[target=windows.inputTarget] {return std::make_unique<MappedSyntheticCapture>(320,180,30,target);};
            options.captureForSelection = [closed,minimized,failed](CaptureSelection selection) -> CaptureSession::Factory {
                return [selection,closed,minimized,failed]() -> std::unique_ptr<ICaptureSource> {
                    if (selection.display == 63 || selection.window == 1) throw std::runtime_error("Injected capture startup failure");
                    return std::make_unique<ClosingCapture>(std::make_unique<SyntheticCaptureSource>(640, 360, selection.fps),closed,minimized,failed);
                };
            };
            if(windows.inputTarget)options.captureForSelection=[target=windows.inputTarget,closed,minimized,failed](auto selection)->CaptureSession::Factory {
                return [=]() -> std::unique_ptr<ICaptureSource> {
                    if(selection.display==63 || selection.window==1)throw std::runtime_error("Injected capture startup failure");
                    return std::make_unique<ClosingCapture>(std::make_unique<MappedSyntheticCapture>(640,360,selection.fps,target,minimized),
                        closed,nullptr,failed);
                };
            };
            options.deliver = [](auto& source, const auto& sample) { source.Push(*std::static_pointer_cast<SyntheticCaptureResource>(sample.resource), sample.capturedAt,sample.resource->inputGeneration); };
            if (example) options.deliver=[example](auto& source,const auto& sample) {
                source.PushBuffer(example,sample.capturedAt,sample.resource->inputGeneration);
            };
            return CreateNativeRoomRuntime(identity, std::move(send), std::move(options));
        };
#endif
    };
}
class HeldRuntime final : public RoomRuntime {
    std::shared_future<void> barrier_;
    std::shared_ptr<std::atomic<bool>> fail_;
    bool stopping_ = false;
public:
    explicit HeldRuntime(std::shared_future<void> barrier, std::shared_ptr<std::atomic<bool>> fail = {}) : barrier_(barrier), fail_(std::move(fail)) {}
    void Advance() override { if (!stopping_ && fail_ && fail_->load()) throw std::runtime_error("Injected media failure"); }
    bool Ready(const std::string&) override { return true; }
    bool Add(const std::string&) override { return true; }
    void Remove(const std::string&) noexcept override {}
    bool Receive(const std::string&, RoomPeerSignal) override { return true; }
    std::shared_future<void> BeginStop() override { stopping_ = true; return barrier_; }
};
QFileDialog* OpenReportExport(RoomSessionWindow& window) {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto* save = window.findChild<QPushButton*>("saveRoomReport"); Check(save && save->isEnabled());
    save->click();
    auto* dialog = window.findChild<QFileDialog*>("saveRoomReportDialog");
    Check(dialog && dialog->isVisible() && dialog->acceptMode() == QFileDialog::AcceptSave);
    Check(!save->isEnabled() && dialog->defaultSuffix() == "json" && !dialog->testOption(QFileDialog::DontConfirmOverwrite));
    save->click(); Check(window.findChildren<QFileDialog*>("saveRoomReportDialog").size() == 1);
    return dialog;
}
void AcceptReportExport(RoomSessionWindow& window, const QString& path) {
    auto* dialog = OpenReportExport(window);
    dialog->selectFile(path); Check(QMetaObject::invokeMethod(dialog, "accept"));
    Wait([&] { return window.findChild<QPushButton*>("saveRoomReport")->isEnabled(); });
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}
void ReportExportScenario() {
    QTemporaryDir output; Check(output.isValid());
    Check(QDir(output.path()).mkdir("Example folder"));
    { QFile example(output.filePath("previous-report.json")); Check(example.open(QIODevice::WriteOnly)); example.write("{}"); }
    for (bool hosting : {true, false}) {
        RoomSessionConfig config; config.room.origin = "http://127.0.0.1:1"; config.room.host = hosting;
        config.room.roomId = "test-room"; config.room.nickname = "Private nickname";
        if (hosting) config.reportFile = output.filePath("host.json");
        RoomSessionWindow window(config, {}, true); window.show();
        window.findChild<QPushButton*>("sessionDetails")->click();
        auto* feedback = window.findChild<QLabel*>("roomReportResult"); const auto initial = feedback->text();
        auto* dialog = OpenReportExport(window);
        const auto suggested = dialog->selectedFiles().value(0);
        Check(hosting ? suggested == config.reportFile : QFileInfo(suggested).fileName().startsWith("screenshare-viewer-"));
        Check(suggested.endsWith(".json"));
        dialog->setDirectory(output.path()); dialog->setViewMode(QFileDialog::Detail); dialog->resize(780,480);
        auto* files = dialog->findChild<QTreeView*>("treeView"); Check(files);
        auto* model = qobject_cast<QFileSystemModel*>(files->model()); Check(model);
        Wait([&] { return model->rowCount(files->rootIndex()) >= 2; });
        for (auto* view : dialog->findChildren<QAbstractItemView*>()) {
            view->ensurePolished();
            Check(qGray(view->palette().color(QPalette::Base).rgb()) < 80);
            Check(qGray(view->palette().color(QPalette::Text).rgb()) > 160);
        }
        const auto example = model->index(output.filePath("previous-report.json")); Check(example.isValid());
        files->setCurrentIndex(example);
        if (const auto previews = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !previews.isEmpty()) {
            QDir().mkpath(previews); QCoreApplication::processEvents();
            Check(dialog->grab().save(QDir(previews).filePath(QString("report-save-dialog-%1.png").arg(hosting ? "host" : "viewer"))));
        }
        dialog->selectFile(output.filePath("cancelled.json")); dialog->reject();
        Check(feedback->text() == initial && !QFileInfo::exists(config.reportFile) && !QFileInfo::exists(output.filePath("cancelled.json")));
        const auto destination = output.filePath(hosting ? "chosen-host" : "chosen-viewer");
        AcceptReportExport(window, destination);
        QFile saved(destination + ".json"); Check(saved.open(QIODevice::ReadOnly));
        const auto bytes = saved.readAll(); Check(QJsonDocument::fromJson(bytes).isObject() && !bytes.contains("Private nickname"));
        Check(!QFileInfo::exists(config.reportFile) && feedback->text().startsWith("Saved diagnostic report:"));
        const auto previousResult = feedback->text(), previousPath = feedback->toolTip();
        dialog = OpenReportExport(window); Check(dialog->selectedFiles().value(0) == destination + ".json");
        dialog->reject(); Check(feedback->text() == previousResult && feedback->toolTip() == previousPath);
        for (const auto size : {QSize(740,600), QSize(1000,820)}) {
            window.resize(size); QCoreApplication::processEvents(); Check(feedback->isVisible());
            if (const auto previews = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !previews.isEmpty()) {
                QDir().mkpath(previews);
                Check(window.grab().save(QDir(previews).filePath(QString("report-export-%1-%2.png").arg(hosting ? "host" : "viewer").arg(size.width()))));
            }
        }
        QPointer<QFileDialog> pending = OpenReportExport(window);
        window.close(); Wait([&] { return !window.isVisible() && !window.session().running(); });
        Check((!pending || !pending->isVisible()) && feedback->text() == previousResult);
    }
}
void DirectoryStateScenario() {
    int joins = 0;
    RoomDirectoryWidget directory({}, [&](const QString& id) { Check(id == "room-one"); ++joins; });
    directory.setStyleSheet(uiStyleSheet()); directory.resize(900, 420); directory.show();
    directory.findChild<QLineEdit*>("roomSearch")->setText("not present");
    Check(directory.findChild<QLabel*>("HomeEmptyState")->text().contains("Connecting"));
    directory.findChild<QLineEdit*>("roomSearch")->clear();
    HomeActiveRoom room{"room-one", "Game night", 2, false, 0, true, "Alex", 4};
    directory.setPushedRooms({room});
    auto* row = directory.findChild<QFrame*>("HomeRoomRow"); Check(row);
    auto* join = row->findChild<QPushButton*>("HomeTinyButton");
    auto* viewers = row->findChild<QLabel*>("HomeViewerCount");
    Check(row->height()==54 && row->findChild<QLabel*>("HomeHostNickname")->text()=="Hosted by Alex");
    auto* count = directory.findChild<QLabel*>("HomeRoomCount");
    directory.findChild<QLineEdit*>("roomSearch")->setText("aLex");
    Check(count->text()=="1" && !row->isHidden());
    directory.findChild<QLineEdit*>("roomSearch")->clear();
    Check(viewers->text() == "2 / 4" && viewers->accessibleName().contains("2 of 4"));
    join->click(); Check(joins == 1);
    directory.activateWindow(); join->setFocus(); Wait([&] { return join->hasFocus(); });
    const auto publicIcon = row->findChild<QLabel*>("HomeRoomAccessIcon")->pixmap().toImage();
    room.passwordProtected = true; directory.setPushedRooms({room});
    Check(directory.findChild<QFrame*>("HomeRoomRow") == row && join->hasFocus());
    Check(row->findChild<QLabel*>("HomeLockedStatus") && !row->findChild<QLabel*>("HomePublicStatus"));
    Check(row->findChild<QLabel*>("HomeRoomAccessIcon")->pixmap().toImage() != publicIcon);
    room.passwordProtected = false; directory.setPushedRooms({room});
    Check(row->findChild<QLabel*>("HomePublicStatus") && !row->findChild<QLabel*>("HomeLockedStatus"));
    auto* search = directory.findChild<QLineEdit*>("roomSearch"); search->setText("not present");
    auto* empty = directory.findChild<QLabel*>("HomeEmptyState");
    Check(row->isHidden() && empty && empty->isVisible() && empty->text() == "No matching rooms" && count->text()=="0");
    auto* clear = directory.findChild<QPushButton*>("clearRoomSearch"); Check(clear && clear->isVisible());
    if (const auto output = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !output.isEmpty()) {
        QDir().mkpath(output); QCoreApplication::processEvents();
        Check(directory.grab().save(QDir(output).filePath("directory-no-matches.png")));
    }
    clear->click(); Check(search->text().isEmpty() && !row->isHidden() && search->hasFocus());
    QCoreApplication::processEvents(); const auto actionGeometry = join->geometry();
    room.peerCount = 4; room.availability = HomeActiveRoom::Availability::Full;
    directory.setPushedRooms({room});
    Check(directory.findChild<QFrame*>("HomeRoomRow") == row && viewers->text() == "4 / 4");
    Check(!join->isEnabled() && join->icon().isNull() && join->text() == "Full" && join->toolTip().contains("increase the limit"));
    Check(join->accessibleDescription() == join->toolTip()); join->click(); Check(joins == 1);
    room.availability = HomeActiveRoom::Availability::Reconnecting;
    directory.setPushedRooms({room});
    Check(!join->isEnabled() && join->text() == "Wait…" && join->toolTip().contains("host is reconnecting"));
    directory.setPushedRooms({}, "Connecting…");
    Check(!join->isEnabled() && join->text() == "Wait…" && join->toolTip() == "Connecting…");
    room.availability = HomeActiveRoom::Availability::Full;
    directory.setPushedRooms({room}); Check(!join->isEnabled() && join->text() == "Full");
    room.availability = HomeActiveRoom::Availability::Open; room.viewerLimit = 6;
    directory.setPushedRooms({room}); Check(join->isEnabled() && join->icon().isNull() && join->text() == "Join" && viewers->text() == "4 / 6");
    Check(!join->toolTip().contains("reconnecting") && !join->toolTip().contains("full"));
    QCoreApplication::processEvents(); Check(join->geometry() == actionGeometry);
    join->click(); Check(joins == 2);
    room.viewerLimit = 0; directory.setPushedRooms({room}); Check(viewers->text() == "4");
    directory.setPushedRooms({});
    Check(empty->isVisible() && empty->text() == "No public rooms yet" && clear->isHidden());
}
void DirectoryAvailabilityScenario() {
    using Directory = screenshare::room::qt::RoomDirectory;
    QTemporaryDir settings;
    RoomApplication application(QUrl("http://127.0.0.1:1"), {}, true, settings.filePath("profile.ini"), false, true);
    application.show();
    Directory::Status status; status.phase = Directory::Phase::Ready;
    status.rooms = {{"open-room", "Game night", "open", 2, 4, false, "Alex"},
        {"full-room", "Work together", "full", 4, 4, true, "Sam"},
        {"reconnecting-room", "Movie night", "reconnecting", 1, 6, false, "Robin"}};
    for (bool home : {true, false}) {
        if (!home) {
            application.browser()->OpenJoin();
            application.browser()->presentPage(application.browser());
        }
        application.browser()->directory().Stop();
        Wait([&] { return !application.browser()->directory().running(); });
        application.browser()->directory().changed(status);
        QWidget* page = home ? static_cast<QWidget*>(application.home()) : static_cast<QWidget*>(application.browser());
        const auto rows = page->findChildren<QFrame*>("HomeRoomRow"); Check(rows.size() == 3);
        for (int i = 0; i < 3; ++i) {
            auto* action = rows[i]->findChild<QPushButton*>("HomeTinyButton");
            Check(action->text() == (i == 0 ? "Join" : i == 1 ? "Full" : "Wait…"));
            Check(action->isEnabled() == (i == 0));
            Check(rows[i]->findChild<QLabel*>("HomeViewerCount")->text() == (i == 0 ? "2 / 4" : i == 1 ? "4 / 4" : "1 / 6"));
        }
        for (int width : {740, 1000}) {
            application.window().resize(width, 820); QCoreApplication::processEvents();
            for (auto* row : rows) {
                auto* action = row->findChild<QPushButton*>("HomeTinyButton");
                Check(row->rect().contains(QRect(action->mapTo(row, QPoint()), action->size())));
                Check(action->fontMetrics().horizontalAdvance(action->text()) < action->width() - 16);
            }
            if (const auto output = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !output.isEmpty()) {
                QDir().mkpath(output);
                Check(application.window().grab().save(QDir(output).filePath(QString("directory-availability-%1-%2.png").arg(home ? "home" : "join").arg(width))));
            }
        }
        if (home) {
            QVector<HomeActiveRoom> sample;
            for (int count : {1, 12}) {
                while (sample.size() < count) {
                    const int n = sample.size();
                    sample.push_back({QString::number(n), n ? QString("Game night %1").arg(n) : QString("My room"),
                                      n % 4 + 1, n % 3 == 2, 0, true, n % 2 ? "Sam" : "Alex", 5});
                }
                application.home()->setPushedRooms(sample, {}, true);
                QCoreApplication::processEvents();
                const auto visibleRows = page->findChildren<QFrame*>("HomeRoomRow");
                Check(visibleRows.size() == count);
                Check(visibleRows.front()->findChild<QPushButton*>("HomeTinyButton")->isEnabled());
                if (const auto output = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !output.isEmpty())
                    Check(application.window().grab().save(QDir(output).filePath(QString("home-rooms-%1.png").arg(count))));
            }
        }
    }
    application.window().close();
    Wait([&] { return !application.window().isVisible(); });
}
void MediaFailureCleanup(const std::string& origin) {
    using Directory = screenshare::room::qt::RoomDirectory;
    Directory directory(true);
    Check(directory.Start(QUrl(QString::fromStdString(origin))));
    Wait([&] { return directory.status().phase == Directory::Phase::Ready && directory.status().rooms.empty(); });
    std::promise<void> ready; ready.set_value(); auto barrier = ready.get_future().share();
    auto hostFailure = std::make_shared<std::atomic<bool>>(false), viewerFailure = std::make_shared<std::atomic<bool>>(false);
    auto factory = [barrier](auto fail) -> QtRoomSession::Factory {
        return [barrier, fail](auto) { return [barrier, fail](auto, auto) { return std::make_unique<HeldRuntime>(barrier, fail); }; };
    };
    QtRoomSession host(nullptr, factory(hostFailure), true), viewer(nullptr, factory(viewerFailure), true);
    RoomSessionConfig config; config.room.origin = origin; config.room.host = true; config.room.nickname = "Failure host"; config.room.name = "Media failure cleanup";
    Check(host.start(config));
    Wait([&] { return host.status().phase == RoomPhase::Active && directory.status().rooms.size() == 1; });
    config.room.host = false; config.room.roomId = host.status().roomId; config.room.nickname = "Failure viewer";
    Check(viewer.start(config));
    Wait([&] { return viewer.status().phase == RoomPhase::Active && host.status().members.size() == 2 && directory.status().rooms.front().viewers == 1; });
    viewerFailure->store(true);
    Wait([&] { return !viewer.running(); });
    Check(viewer.status().error == RoomError::Media);
    Wait([&] { return host.status().members.size() == 1 && directory.status().rooms.size() == 1 && directory.status().rooms.front().viewers == 0; });
    Check(directory.status().rooms.front().status == "open");
    viewerFailure->store(false);
    Check(viewer.start(config));
    Wait([&] { return viewer.status().phase == RoomPhase::Active && host.status().members.size() == 2; });
    hostFailure->store(true);
    Wait([&] { return !host.running(); });
    Check(host.status().error == RoomError::Media);
    Wait([&] { return directory.status().rooms.empty() && !viewer.running(); });
    directory.Stop();
}
struct MutationBarrier { std::atomic<bool> pause{false}, entered{false}; std::promise<void> release; std::shared_future<void> ready = release.get_future().share(); };
class PausedRuntime final : public RoomRuntime {
    std::shared_ptr<MutationBarrier> barrier_;
public:
    explicit PausedRuntime(std::shared_ptr<MutationBarrier> barrier) : barrier_(std::move(barrier)) {}
    void Advance() override { if (barrier_->pause) { barrier_->entered = true; barrier_->ready.wait(); } }
    bool Ready(const std::string&) override { return true; }
    bool Add(const std::string&) override { return true; }
    void Remove(const std::string&) noexcept override {}
    bool Receive(const std::string&, RoomPeerSignal) override { return true; }
    std::shared_future<void> BeginStop() override { std::promise<void> done; done.set_value(); return done.get_future().share(); }
};
void MutationLifecycle(const std::string& origin) {
    auto barrier = std::make_shared<MutationBarrier>();
    RoomSession session([barrier](auto, auto) { return std::make_unique<PausedRuntime>(barrier); }, true);
    RoomOptions options; options.origin = origin; options.host = true; options.nickname = "Lifecycle"; options.name = "Mutation lifecycle";
    auto start = session.Start(options); Wait([&] { return start.wait_for(0ms) == std::future_status::ready; }); Check(start.get().error == RoomError::None);
    RoomSession guest([](auto, auto) { return std::make_unique<PausedRuntime>(std::make_shared<MutationBarrier>()); }, true);
    auto guestOptions=options;guestOptions.host=false;guestOptions.roomId=session.Status().roomId;guestOptions.nickname="Guest";
    auto joined=guest.Start(guestOptions);Wait([&]{return joined.wait_for(0ms)==std::future_status::ready;});Check(joined.get().error==RoomError::None);
    Wait([&]{return session.Status().members.size()==2;});
    Check(guest.RemoveViewer(session.Status().peerId).get().error==RoomUpdateError::Forbidden);
    Check(session.RemoveViewer(session.Status().peerId).get().error==RoomUpdateError::Forbidden);
    Check(session.RemoveViewer("unknown-viewer").get().error==RoomUpdateError::NotFound);
    Check(session.RemoveViewer("bad peer id").get().error==RoomUpdateError::Invalid);
    Check(session.RemoveViewer(std::string(129,'x')).get().error==RoomUpdateError::Invalid);
    const auto revision = session.Status().revision;
    Check(session.UpdateNickname("Invalid revision", UINT64_MAX).get().error == RoomUpdateError::Invalid);
    Check(session.UpdateNickname(std::string(1, char(0xff)), revision).get().error == RoomUpdateError::Invalid);
    barrier->pause = true;
    try {
        Wait([&] { return barrier->entered.load(); });
        auto pending = session.RemoveViewer(guest.Status().peerId);
        auto pendingSource = session.SwitchCaptureSource({});
        auto pendingAudio = session.SwitchAudioSource({});
        auto pendingPlayback = session.UpdatePlayback({});
        Check(session.UpdatePlayback({}).get().error == AudioUpdateError::Busy);
        Check(session.SwitchAudioSource({}).get().error == AudioUpdateError::Busy);
        Check(session.SwitchCaptureSource({}).get().error == CaptureUpdateError::Busy);
        Check(session.UpdateNickname("Overflow", revision).get().error == RoomUpdateError::Busy);
        Check(session.RemoveViewer(guest.Status().peerId).get().error == RoomUpdateError::Busy);
        auto stopping = session.Stop();
        Check(session.UpdateNickname("Stopped", revision).get().error == RoomUpdateError::Unavailable);
        Check(session.RemoveViewer(guest.Status().peerId).get().error == RoomUpdateError::Unavailable);
        barrier->release.set_value();
        Wait([&] { return stopping.wait_for(0ms) == std::future_status::ready; }); stopping.get();
        Check(pending.get().error == RoomUpdateError::Unconfirmed);
        Check(pendingSource.get().error == CaptureUpdateError::Cancelled);
        Check(pendingAudio.get().error == AudioUpdateError::Cancelled);
        Check(pendingPlayback.get().error == AudioUpdateError::Cancelled);
        Check(session.UpdatePlayback({}).get().error == AudioUpdateError::Unavailable);
        Check(session.SwitchAudioSource({}).get().error == AudioUpdateError::Unavailable);
        Check(session.SwitchCaptureSource({}).get().error == CaptureUpdateError::Unavailable);
    } catch (...) { if (barrier->ready.wait_for(0ms) != std::future_status::ready) barrier->release.set_value(); throw; }
}
class RecordingInputPresentation final:public FramePresentationBackend {
public:
    bool Present(HWND,uint32_t,uint32_t,bool,bool,const screenshare::Nv12D3D11Presenter::FrameView& frame,screenshare::Nv12D3D11Presenter::ScaleMode) override {return frame.width>0 && (frame.texture || frame.dataSize>0);}
    void Reset() noexcept override {}
    void Update(HWND,uint32_t,uint32_t,bool,bool,screenshare::Nv12D3D11Presenter::ScaleMode) override {}
    uint32_t MaximumFrameLatency() const noexcept override {return 1;}
};
FramePresentationFactory InputProofPresentation() {
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    // Offscreen Qt HWNDs can be unavailable to DXGI. Input proofs still require
    // successful presentation; native rendering has separate Windows coverage.
    return [] {return std::make_unique<RecordingInputPresentation>();};
#else
    return {};
#endif
}
// Run on the Windows Qt platform so the cursor is actually confined and freed.
void GameMouseUnlockScenario() {
    using namespace screenshare::input;
    auto evidence=std::make_shared<DesktopInputEvidence>();
    auto pad=std::make_shared<RecordingGamepadSink>();
    auto target=std::make_shared<DesktopTargetState>();
    DesktopTarget geometry{1,0,0,0,0,320,180};
    auto generation=target->Publish(geometry);
    auto sink=std::make_shared<DesktopSink>(target,pad,[&](auto,uint8_t){return std::make_unique<RecordingDesktopDevice>(evidence);});
    Service host(true,sink);auto viewer=std::make_shared<Service>(false);
    host.Bind("viewer","unlock",true);viewer->Bind("host","unlock",true);
    RoomStatus room;room.phase=RoomPhase::Active;room.members={{"host","Host",true},{"viewer","Viewer",false}};
    QWidget window;QVBoxLayout body(&window);
    VideoFrameWidget video(&window,[]{return std::make_unique<RecordingInputPresentation>();});body.addWidget(&video);
    std::atomic<uint16_t> buttons{1};
    RoomGamepadControl controls(false,[&]{return viewer;},[&]{return room;},&window,
        []{return std::vector<screenshare::ViewerGamepadDevice>{{"pad","Test controller"}};},
        [&](auto)->std::optional<screenshare::RemoteGamepadState>{screenshare::RemoteGamepadState p;p.buttons=buttons.load();return p;});
    controls.SetVideo(&video);controls.setGameMouse(true);controls.hide();
    window.resize(400,240);window.show();window.activateWindow();
    QTimer tick;QObject::connect(&tick,&QTimer::timeout,[&] {
        target->Touch(geometry);
        for(const auto& p:host.Drain("viewer",true,true))viewer->Receive("host",p.reliable,p.bytes);
        for(const auto& p:viewer->Drain("host",true,true))host.Receive("viewer",p.reliable,p.bytes);
        screenshare::Nv12VideoFrame frame;frame.width=320;frame.height=180;frame.nv12.resize(320*180*3/2);
        frame.inputMapping={generation,320,180,0,0,320,180};video.setVideoFrame(std::move(frame));
    });tick.start(16);
    auto* surface=video.findChild<QWidget*>("D3DVideoSurface");Check(surface);
    auto mouse=[&](QEvent::Type type,Qt::MouseButton button) {
        auto point=QPointF(surface->rect().center());
        QMouseEvent e(type,point,point,button,type==QEvent::MouseButtonPress?button:Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(surface,&e);
    };
    auto click=[&]{mouse(QEvent::MouseButtonPress,Qt::LeftButton);mouse(QEvent::MouseButtonRelease,Qt::LeftButton);};
    auto key=[&](QEvent::Type type,int code,Qt::KeyboardModifiers mods,bool repeat=false){
        const auto f1=code==Qt::Key_F1;
        QKeyEvent event(type,code,mods,f1?0x3b:0x11,f1?VK_F1:'W',0,{},repeat);QApplication::sendEvent(surface,&event);
    };
    Wait([&]{return video.presentedInputMapping().Valid() && viewer->Read().front().ready;});
    for(const uint8_t caps:{uint8_t(Mouse|Keyboard|Gamepad),uint8_t(Mouse)}) {
        Check(host.Grant("viewer",caps));
        Wait([&]{return viewer->Read().front().granted==caps && video.hasMouseTracking();});
        const auto epoch=viewer->Read().front().permission;
        const auto ups=evidence->buttonUps.load(), keys=evidence->keys.load();
        click();Check(video.gameMouseCaptured());
        const auto before=evidence->applied.load();
        mouse(QEvent::MouseButtonPress,Qt::RightButton);Wait([&]{return evidence->applied>before;});
        if(caps&Keyboard)key(QEvent::KeyPress,Qt::Key_W,Qt::NoModifier);
        key(QEvent::KeyPress,Qt::Key_F1,Qt::ShiftModifier);
        Check(!video.gameMouseCaptured() && controls.gameMouse());
        key(QEvent::KeyPress,Qt::Key_F1,Qt::NoModifier,true);
        key(QEvent::KeyRelease,Qt::Key_F1,Qt::NoModifier);
        mouse(QEvent::MouseButtonRelease,Qt::RightButton);
        Wait([&]{return evidence->buttonUps==ups+1;});
        if(caps&Keyboard){
            Check(evidence->keyUps==0);key(QEvent::KeyRelease,Qt::Key_W,Qt::NoModifier);
            // With the cursor free the same chord belongs to the game.
            key(QEvent::KeyPress,Qt::Key_F1,Qt::ShiftModifier);key(QEvent::KeyRelease,Qt::Key_F1,Qt::NoModifier);
            buttons=2;Wait([&]{return pad->buttons==2 && evidence->keys==keys+4;});
        }
        click();Check(video.gameMouseCaptured());
        mouse(QEvent::MouseButtonPress,Qt::RightButton);mouse(QEvent::MouseButtonRelease,Qt::RightButton);
        Wait([&]{return evidence->buttonUps==ups+2;}); // Neither capture click fired in the game.
        for(auto state:{host.Read().front(),viewer->Read().front()})Check(state.granted==caps && state.permission==epoch);
        host.Revoke();Wait([&]{return !video.gameMouseCaptured() && !video.hasMouseTracking() && !viewer->Read().front().granted;});
        click();Check(!video.gameMouseCaptured());
    }
    // A physical key-up can arrive after the permission packet but before
    // the next UI refresh. It still belongs to the previous keyboard grant.
    Check(host.Grant("viewer",Mouse|Keyboard));
    Wait([&]{return viewer->Read().front().granted==(Mouse|Keyboard) && video.hasMouseTracking();});
    const auto before=evidence->keys.load();
    // Windows can deliver repeats for a key first pressed on a different
    // stream. Only a fresh down in this grant may start typing here.
    key(QEvent::KeyPress,Qt::Key_W,Qt::NoModifier,true);
    key(QEvent::KeyRelease,Qt::Key_W,Qt::NoModifier);
    key(QEvent::KeyPress,Qt::Key_W,Qt::NoModifier);
    key(QEvent::KeyPress,Qt::Key_W,Qt::NoModifier,true);
    key(QEvent::KeyRelease,Qt::Key_W,Qt::NoModifier);
    Wait([&]{return evidence->keyUps>=3;});
    Check(evidence->keys==before+3);
    key(QEvent::KeyPress,Qt::Key_W,Qt::NoModifier);Wait([&]{return evidence->keys==before+4;});
    tick.stop();
    Check(host.Grant("viewer",Mouse));host.Bind("second","handoff",true);Check(host.Grant("second",Keyboard));
    Wait([&]{auto s=host.Read();return s.size()==2 && s.front().granted==Keyboard && s.back().granted==Mouse;});
    for(const auto& p:host.Drain("viewer",true,true))viewer->Receive("host",p.reliable,p.bytes);
    key(QEvent::KeyRelease,Qt::Key_W,Qt::NoModifier);
    Check(viewer->Read().front().granted==Mouse && !viewer->Read().front().revokePending);
    tick.start();click();Check(video.gameMouseCaptured());
    const auto ups=evidence->buttonUps.load();mouse(QEvent::MouseButtonPress,Qt::RightButton);mouse(QEvent::MouseButtonRelease,Qt::RightButton);
    Wait([&]{return evidence->buttonUps==ups+1;});
    Check(host.Read().front().granted==Keyboard && host.Read().back().granted==Mouse);
}
void ControllerLagKeepsPermission() {
    using namespace screenshare::input;
    auto sink=std::make_shared<RecordingGamepadSink>();
    auto host=std::make_shared<Service>(true,sink),viewer=std::make_shared<Service>(false);
    host->Bind("viewer","controller-lag",true);viewer->Bind("host","controller-lag",true);
    auto pump=[&] {
        for(const auto& packet:host->Drain("viewer",true,true))viewer->Receive("host",packet.reliable,packet.bytes);
        for(const auto& packet:viewer->Drain("host",true,true))host->Receive("viewer",packet.reliable,packet.bytes);
    };
    RoomStatus room;room.phase=RoomPhase::Active;room.stream.capture.state=HostMediaState::Running;
    room.members={{"host","Host",true},{"viewer","Controller viewer",false}};
    const auto devices=[] {return std::vector<screenshare::ViewerGamepadDevice>{{"test-pad","Recording controller"}};};
    std::atomic<uint16_t> buttons{1};
    const auto read=[&](std::string_view)->std::optional<screenshare::RemoteGamepadState>{screenshare::RemoteGamepadState pad;pad.buttons=buttons.load();return pad;};
    RoomGamepadControl hostControls(true,[host]{return host;},[&]{return room;},nullptr,devices,read);
    hostControls.setObjectName("SessionCard");hostControls.setAttribute(Qt::WA_StyledBackground);
    hostControls.setStyleSheet(uiStyleSheet());hostControls.layout()->setContentsMargins(16,16,16,16);
    hostControls.resize(500,180);hostControls.show();
    QWidget watching;auto* body=new QVBoxLayout(&watching);
    // Deterministic presentation for the permission/poller lifecycle, without
    // depending on an offscreen HWND's DXGI availability or injecting OS input.
    auto* video=new VideoFrameWidget(&watching,[]{return std::make_unique<RecordingInputPresentation>();});
    body->addWidget(video);
    auto* controls=new RoomGamepadControl(false,[viewer]{return viewer;},[&]{return room;},&watching,devices,read);
    controls->SetVideo(video);body->addWidget(controls);watching.resize(500,500);watching.show();watching.activateWindow();
    bool forwarding=true;
    QTimer network(&watching);network.setInterval(10);QObject::connect(&network,&QTimer::timeout,[&]{if(forwarding)pump();});network.start();
    QTimer frames(&watching);frames.setInterval(40);QObject::connect(&frames,&QTimer::timeout,[&]{
        screenshare::Nv12VideoFrame frame;frame.width=320;frame.height=180;frame.nv12.assign(320*180*3/2,128);
        Check(video->setVideoFrame(std::move(frame)));
    });frames.start();
    QPushButton* grant=nullptr;
    auto* selected=controls->findChild<QToolButton*>("selectControllerInput");
    Wait([&]{
        for(auto* button:hostControls.findChildren<QPushButton*>("PeerCapability"))if(button->property("capability").toUInt()==Gamepad)grant=button;
        return grant && grant->isEnabled() && selected->isEnabled() && viewer->Read().front().permission && video->hasFreshFrame();
    });
    Check(host->Grant("viewer",Gamepad));
    Wait([&]{return sink->buttons==1 && grant->isChecked() && selected->isChecked();});
    for(unsigned gap=0;gap<2;++gap) {
        const auto epoch=viewer->Read().front().permission;forwarding=false;frames.stop();
        Wait([&]{return host->Read().front().paused && sink->buttons==0 &&
            hostControls.findChild<QLabel*>("PeerControlState")->text()=="Input paused";});
        Check(grant->isChecked() && selected->isChecked() && sink->grants==1 && !sink->released);
        Check(grant->toolTip().contains("permission is kept"));
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
            Check(hostControls.grab().save(QDir(output).filePath("controller-lag-permission-kept.png")));
        forwarding=true;frames.start();
        Wait([&]{return viewer->Read().front().permission>epoch && sink->buttons==1 && !host->Read().front().paused &&
            grant->isChecked() && selected->isChecked();});
        Check(sink->grants==1 && !sink->released); // No host click, regrant or device allocation.
    }
    room.stream.remoteShare.state=HostShareState::SourceMinimized;controls->SetVideoAvailable(false);
    Wait([&]{return !sink->buttons;});
    const auto epoch=viewer->Read().front().permission;
    room.stream.remoteShare.state=HostShareState::Live;buttons=3;controls->SetVideoAvailable(true);
    Wait([&]{return sink->buttons==2;}); // The old button is still physically held, the new one works.
    buttons=0;Wait([&]{return !sink->buttons;});buttons=1;Wait([&]{return sink->buttons==1;});
    Check(viewer->Read().front().permission==epoch && sink->grants==1);
    controls->SetViewingOnly(true);
    Wait([&]{return !sink->buttons;});
    // Dragging and clicking a floating video must not reactivate forwarding.
    QMouseEvent press(QEvent::MouseButtonPress,QPointF(12,12),QPointF(12,12),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(video,&press);
    buttons=4;
    const auto until=std::chrono::steady_clock::now()+125ms;
    Wait([&]{Check(!sink->buttons);return std::chrono::steady_clock::now()>=until;});
    buttons=0;controls->SetViewingOnly(false);
    QApplication::sendEvent(video,&press);
    buttons=8;
    Wait([&]{return sink->buttons==8;});
    Check(viewer->Read().front().permission==epoch && sink->grants==1);
    host->Revoke();Wait([&]{return !viewer->Read().front().granted && !grant->isChecked() && sink->released>0;});
}
void ViewerRemovalScenario(const std::string& origin) {
    auto sink=std::make_shared<RecordingGamepadSink>();
    RoomSessionConfig config;config.room.origin=origin;config.room.host=true;
    config.room.nickname="Host";config.room.name="Viewer removal";config.media.inputSink=sink;
    RoomSessionWindow host(config,Factory(std::make_shared<proof::AudioEvidence>()),true);host.show();
    Wait([&]{return host.session().status().phase==RoomPhase::Active;});
    const auto roomId=host.session().status().roomId;
    config.room.host=false;config.room.roomId=roomId;config.room.nickname="Same viewer <one & two>";config.media.inputSink.reset();
    const auto devices=[] {return std::vector<screenshare::ViewerGamepadDevice>{{"test-pad","Recording controller"}};};
    const auto read=[](std::string_view) -> std::optional<screenshare::RemoteGamepadState> { screenshare::RemoteGamepadState value;value.buttons=1;return value; };
    RoomSessionWindow target(config,Factory(std::make_shared<proof::AudioEvidence>()),true,nullptr,devices,read,InputProofPresentation());target.show();
    RoomSessionWindow survivor(config,Factory(std::make_shared<proof::AudioEvidence>()),true);survivor.show();
    unsigned targetFrames=0,survivorFrames=0;
    auto showTarget=target.session().frameReady,showSurvivor=survivor.session().frameReady;
    target.session().frameReady=[&](auto frame){++targetFrames;if(showTarget)showTarget(std::move(frame));};
    survivor.session().frameReady=[&](auto frame){++survivorFrames;if(showSurvivor)showSurvivor(std::move(frame));};
    Wait([&]{return targetFrames>=10 && survivorFrames>=10 && host.session().status().members.size()==3;});
    const auto targetId=target.session().status().peerId,survivorId=survivor.session().status().peerId;
    Check(targetId!=survivorId && target.session().status().roomId==roomId);
    Check(target.findChildren<QPushButton*>("removeRoomViewer").empty());
    auto buttonFor=[&](const std::string& peer) -> QPushButton* {
        for(auto* button:host.findChildren<QPushButton*>("removeRoomViewer"))if(button->property("peerId").toString().toStdString()==peer)return button;
        return nullptr;
    };
    Wait([&]{return buttonFor(targetId) && buttonFor(targetId)->isEnabled() && buttonFor(survivorId);});
    auto* targetButton=buttonFor(targetId);
    for(const auto size:{QSize(740,600),QSize(1000,820)}) {
        host.resize(size);QCoreApplication::processEvents();
        auto* row=targetButton->parentWidget();
        auto* caption=row->findChild<QLabel*>("PeerName");
        Wait([&]{return !caption->text().isEmpty() && caption->fontMetrics().horizontalAdvance(caption->text())<=caption->width();});
        Check(caption->accessibleName()==QString::fromStdString(config.room.nickname));
        auto* viewport=host.findChild<QScrollArea*>("SessionControlsScroll")->viewport();
        const auto removeRect=QRect(targetButton->mapTo(row,QPoint()),targetButton->size());
        Check(targetButton->text().isEmpty() && !targetButton->icon().isNull() && row->rect().contains(removeRect));
        Check(viewport->rect().contains(QRect(targetButton->mapTo(viewport,QPoint()),targetButton->size())));
        Check(targetButton->accessibleName().contains(QString::fromStdString(config.room.nickname)));
        for(auto* control:row->findChildren<QPushButton*>("PeerCapability")) {
            const auto controlRect=QRect(control->mapTo(row,QPoint()),control->size());
            Check(row->rect().contains(controlRect) && controlRect.center().y()==removeRect.center().y());
            Check(viewport->rect().contains(QRect(control->mapTo(viewport,QPoint()),control->size())));
            Check(controlRect.right()<removeRect.left());
        }
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);Check(host.grab().save(QDir(output).filePath(QString("viewer-actions-inline-%1.png").arg(size.width()))));
        }
    }
    host.activateWindow();Wait([&]{return QApplication::activeWindow()==&host;});targetButton->setFocus();targetButton->click();
    auto* dialog=host.findChild<QDialog*>("RemoveViewerDialog");Check(dialog && dialog->isVisible());
    auto* explanation=dialog->findChild<QLabel*>("removeViewerExplanation");
    Check(explanation->textFormat()==Qt::PlainText && explanation->text().contains(QString::fromStdString(config.room.nickname)) && explanation->text().contains("join again"));
    auto* cancel=dialog->findChild<QPushButton*>("cancelViewerRemoval");Check(cancel->hasFocus());cancel->click();
    Check(!dialog->isVisible() && targetButton->hasFocus());
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    Check(host.session().status().members.size()==3 && !host.session().roomUpdatePending());
    // Grant real transported control to a recording sink; removal must retire it.
    auto* request=target.findChild<QToolButton*>("selectControllerInput");Wait([&]{return request->isEnabled();});request->click();
    RespondToInputRequest(host,screenshare::input::Gamepad,true,targetId);
    target.activateWindow();Wait([&]{return sink->buttons==1;});
    const auto grantedBeforePause=target.session().input()->Read();Check(grantedBeforePause.size()==1);
    auto resumeVideo=target.session().frameReady;target.session().frameReady=[](auto) {};
    Wait([&]{return sink->buttons==0 && target.findChild<QWidget*>("roomVideo")->accessibleDescription().contains("Video interrupted");});
    const auto duringStall=target.session().input()->Read();
    Check(duringStall.size()==1 && duringStall.front().permission==grantedBeforePause.front().permission &&
        duringStall.front().granted==screenshare::input::Gamepad && target.session().status().phase==RoomPhase::Active);
    target.session().frameReady=std::move(resumeVideo);
    Wait([&]{return sink->buttons==1 && target.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
    const int pauseCycles=std::clamp(qEnvironmentVariableIntValue("SCREENSHARE_PAUSE_CYCLES"),3,30);
    for(int cycle=0;cycle<pauseCycles;++cycle) {
        auto pausedPreferences=host.session().status().stream.preferences;pausedPreferences.videoPaused=true;host.session().apply(pausedPreferences);
        Wait([&]{return target.session().status().stream.remoteShare.state==HostShareState::VideoPaused && sink->buttons==0;});
        const auto duringPause=target.session().input()->Read();
        Check(duringPause.size()==1 && duringPause.front().permission==grantedBeforePause.front().permission &&
            duringPause.front().granted==screenshare::input::Gamepad);
        const auto holdUntil=std::chrono::steady_clock::now()+std::chrono::milliseconds(std::clamp(qEnvironmentVariableIntValue("SCREENSHARE_PAUSE_HOLD_MS"),0,5000));
        Wait([&]{return std::chrono::steady_clock::now()>=holdUntil;});
        // Exercise resumption while another window owns focus, too. The
        // fixture's several windows do not guarantee activation across pause.
        // Fresh video must not bypass the real application's focus protection.
        if(cycle%2) {
            survivor.activateWindow();
            Wait([&]{return QApplication::activeWindow()==&survivor && sink->buttons==0;});
        }
        pausedPreferences.videoPaused=false;host.session().apply(pausedPreferences);
        try {
            Wait([&]{return target.session().status().stream.remoteShare.state==HostShareState::Live &&
                target.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
            const auto afterResume=target.session().input()->Read();
            Check(afterResume.size()==1 && afterResume.front().permission==grantedBeforePause.front().permission &&
                afterResume.front().granted==screenshare::input::Gamepad);
            if(QApplication::activeWindow()!=&target) {
                Check(sink->buttons==0);
                target.activateWindow();
                Wait([&]{return QApplication::activeWindow()==&target;});
            }
            Wait([&]{return sink->buttons==1;});
        } catch (...) {
            auto* video=static_cast<VideoFrameWidget*>(target.findChild<QWidget*>("roomVideo"));
            const auto frames=target.session().frameStatistics();const auto presented=video->presentationStats();
            const QJsonObject evidence{{"cycle",cycle},{"activeTarget",QApplication::activeWindow()==&target},
                {"sinkButtons",int(sink->buttons.load())},{"targetFrames",int(targetFrames)},
                {"received",qint64(frames.received)},{"delivered",qint64(frames.delivered)},
                {"presented",qint64(presented.presentedFrames)},{"fresh",video->hasFreshFrame()},
                {"videoStatus",video->accessibleDescription()},{"renderer",PresentationDiagnosticsJson(presented.renderer)},
                {"inputHint",target.findChild<QLabel*>("gameMouseHint")->text()},
                {"host",RoomDiagnosticReport(host.session().status(),host.session().input()->Read())},
                {"viewer",RoomDiagnosticReport(target.session().status(),target.session().input()->Read())}};
            std::cerr<<"PAUSE_RESUME "<<QJsonDocument(evidence).toJson(QJsonDocument::Compact).constData()<<'\n';
            throw;
        }
    }
    const auto retainedInput=target.session().input();
    std::string hostId;for(const auto& member:target.session().status().members)if(member.host)hostId=member.peerId;
    uint64_t permission=0;for(const auto& state:retainedInput->Read())if(state.peer==hostId)permission=state.permission;
    Check(permission!=0);
    const auto releaseCount=sink->released.load();
    auto generationFor=[&](const std::string& peer) {
        for(const auto& connection:host.session().status().stream.connections)if(connection.peerId==peer && !connection.retained)return connection.generation;
        return uint64_t(0);
    };
    const auto survivorGeneration=generationFor(survivorId);Check(survivorGeneration!=0);
    host.activateWindow();targetButton->setFocus();targetButton->click();
    dialog=host.findChild<QDialog*>("RemoveViewerDialog");Check(dialog && dialog->isVisible());
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            host.resize(size);QCoreApplication::processEvents();
            Check(host.grab().save(QDir(output).filePath(QString("remove-viewer-confirm-%1.png").arg(size.width()))));
        }
    }
    dialog->findChild<QPushButton*>("confirmViewerRemoval")->click();
    Check(host.session().roomUpdatePending() && host.session().removingViewer()==targetId);
    Check(!host.session().removeViewer(survivorId)); // A double action cannot queue another removal.
    Wait([&]{return !host.session().roomUpdatePending() && !target.session().running() && host.session().status().members.size()==2;});
    Check(target.session().status().removedByHost && target.session().status().closeReason==RoomCloseReason::RemovedByHost &&
        target.isVisible() && target.findChild<QLabel*>("roomError")->text().contains("host removed"));
    Wait([&]{return !buttonFor(targetId) && sink->released>releaseCount && sink->buttons==0;});
    for(const auto& state:host.session().input()->Read())Check(state.peer!=targetId);
    screenshare::input::Event stale;stale.kind=screenshare::input::Kind::Pad;stale.buttons=1;
    Check(!retainedInput->SubmitIfCurrent(hostId,permission,stale));
    const auto stoppedFrames=targetFrames,remainingFrames=survivorFrames;
    Wait([&]{return survivorFrames>=remainingFrames+10;});
    Check(targetFrames==stoppedFrames && host.session().status().phase==RoomPhase::Active && generationFor(survivorId)==survivorGeneration);
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    // A fresh membership is permitted: removal is explicitly not a room ban.
    QTemporaryDir profile;Check(profile.isValid());const auto profilePath=profile.filePath("viewer.ini");
    {RoomProfile saved(profilePath);Check(saved.saveNickname(QString::fromStdString(config.room.nickname)));}
    RoomBrowserWindow browser(QUrl(QString::fromStdString(origin)),Factory(std::make_shared<proof::AudioEvidence>()),true,profilePath,false);
    browser.OpenJoin(QString::fromStdString(roomId));browser.show();browser.findChild<QPushButton*>("joinV2Room")->click();
    Wait([&]{return browser.activeSession() && browser.activeSession()->session().status().activePeers==1 && host.session().status().members.size()==3;});
    const auto newPeer=browser.activeSession()->session().status().peerId;Check(newPeer!=targetId);
    Wait([&]{return buttonFor(newPeer) && buttonFor(newPeer)->isEnabled();});buttonFor(newPeer)->click();
    dialog=host.findChild<QDialog*>("RemoveViewerDialog");Check(dialog && dialog->isVisible());
    browser.activeSession()->close();
    Wait([&]{return !browser.activeSession() && host.session().status().members.size()==2;});
    Wait([&]{return !dialog->findChild<QPushButton*>("confirmViewerRemoval")->isEnabled();});
    Check(dialog->findChild<QLabel*>("removeViewerExplanation")->text().contains("already left"));
    dialog->reject();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    browser.OpenJoin(QString::fromStdString(roomId));browser.show();browser.findChild<QPushButton*>("joinV2Room")->click();
    Wait([&]{return browser.activeSession() && browser.activeSession()->session().status().activePeers==1 && host.session().status().members.size()==3;});
    const auto finalPeer=browser.activeSession()->session().status().peerId;
    Wait([&]{return buttonFor(finalPeer) && buttonFor(finalPeer)->isEnabled();});buttonFor(finalPeer)->click();
    dialog=host.findChild<QDialog*>("RemoveViewerDialog");Check(dialog && dialog->isVisible());
    dialog->findChild<QPushButton*>("confirmViewerRemoval")->click();
    Wait([&]{return !browser.activeSession() && browser.isVisible() && host.session().status().members.size()==2;});
    Check(browser.findChild<QLabel*>("browserError")->text()=="The host removed you from the room.");
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
        Check(browser.grab().save(QDir(output).filePath("removed-viewer-return.png")));
    browser.close();target.close();survivor.close();host.close();
    Wait([&]{return !survivor.session().running() && !host.session().running();});
}
void ProfileSettingsScenario() {
    {
        RoomStatus room; room.members.push_back({"failed-viewer", "Viewer", false});
        screenshare::media::PeerConnectionStatus connection;
        connection.peerId = "failed-viewer";
        room.stream.connections.push_back(connection);
        RoomGamepadControl controls(true, [] { return std::shared_ptr<screenshare::input::Port>{}; },
            [&] { return room; }, nullptr, [] { return std::vector<screenshare::ViewerGamepadDevice>{}; },
            [](auto) { return std::optional<screenshare::RemoteGamepadState>{}; });
        Wait([&] { const auto* label = controls.findChild<QLabel*>("PeerControlState");
            return label && label->text() == QString::fromUtf8("Connecting…"); });
        room.stream.connections[0].recovery.state = PeerLifecycleState::Failed;
        room.stream.connections[0].retained = true;
        Wait([&] { return controls.findChild<QLabel*>("PeerControlState")->text().contains("Connection failed"); });
        room.phase=RoomPhase::Failed;
        Wait([&] { return controls.findChild<QLabel*>("PeerControlState")->text()=="Room ended — start sharing again"; });
        room.phase=RoomPhase::Active;
        room.stream.connections[0].recovery.state = PeerLifecycleState::Connecting;
        room.stream.connections[0].retained = false;
        Wait([&] { return controls.findChild<QLabel*>("PeerControlState")->text() == QString::fromUtf8("Connecting…"); });
    }
    PeerStreamStatus diagnostic;
    Check(StreamPeerState(diagnostic, 2) == "pending");
    Check(StreamPeerJson(diagnostic, 2)["transportSendBps"].isNull());
    Check(StreamPeerJson(diagnostic, 2)["source"].toObject()["activeImage"].isNull());
    diagnostic.appliedRevision = 2;
    Check(StreamPeerState(diagnostic, 2) == "upload-paused");
    diagnostic.appliedVideoBitrateBps = 1000000;
    Check(StreamPeerState(diagnostic, 2) == "waiting-for-source");
    diagnostic.observedRevision = 2;
    Check(StreamPeerState(diagnostic, 2) == "source-observed");
    diagnostic.transportSendBps = 0;
    Check(StreamSampleState(diagnostic) == "fresh" && StreamPeerJson(diagnostic, 2)["transportSendBps"].isDouble());
    diagnostic.transportSampleStale = true;
    Check(StreamSampleState(diagnostic) == "stale" && StreamPeerJson(diagnostic, 2)["transportSendBps"].isNull());
    diagnostic.rejected = true;
    Check(StreamPeerState(diagnostic, 3) == "rejected");
    diagnostic.receiver.observation = ReceiverVideoObservation{320, 180, 0, 0};
    diagnostic.receiver.observation->presentation = ReceiverPresentationObservation{12, 3, 1, 3};
    diagnostic.receiver.observation->decoderDrops = 4;
    diagnostic.receiver.observation->jitterBufferMeanMs = 5;
    diagnostic.receiver.observation->jitterBufferRecentMs = 0;
    Check(StreamPeerJson(diagnostic, 3)["receiver"].toObject()["jitterBufferRecentMs"].toInt(-1) == 0);
    diagnostic.receiver.observation->decoder = CodecImplementation::MfH264Software;
    Check(StreamPeerJson(diagnostic, 3)["receiver"].toObject()["decodeFps"].toDouble(-1) == 0);
    Check(StreamPeerJson(diagnostic, 3)["receiver"].toObject()["presentation"].toObject()["dropped"].toInteger() == 3);
    diagnostic.receiver.stale = true;
    const auto expiredReceiver = StreamPeerJson(diagnostic, 3)["receiver"].toObject();
    Check(expiredReceiver["sampleState"] == "stale" && expiredReceiver["width"].isNull() && expiredReceiver["framesDecoded"].isNull());
    Check(expiredReceiver["presentation"].isNull() && expiredReceiver["decoderDrops"].isNull() &&
        expiredReceiver["jitterBufferMeanMs"].isNull() && expiredReceiver["jitterBufferRecentMs"].isNull() && expiredReceiver["decoder"] == "unknown");
    StreamStatus partial; partial.requestedRevision = 2;
    diagnostic.settingsError = SettingsApplyError::SenderRejected;
    diagnostic.appliedPreferences = StreamPreferences{};
    partial.peers.push_back(diagnostic); // Rejection takes precedence even with matching prior revisions.
    auto success = diagnostic; success.rejected = false; success.settingsError = SettingsApplyError::None;
    partial.peers.push_back(success); partial.peers.push_back(PeerStreamStatus{});
    const auto application = StreamApplicationJson(partial);
    Check(application["state"] == "partial" && application["applied"] == 1 && application["rejected"] == 1 && application["pending"] == 1);
    Check(StreamPeerJson(diagnostic, 2)["settingsError"] == "sender-rejected" &&
        StreamPeerJson(diagnostic, 2)["appliedPreferences"].toObject()["width"] == 1920);
    partial.capture = {HostMediaState::Recovering, CaptureFailure::Source, 9};
    partial.codec = {true, true, false, 12, 1};
    const auto pipeline = PipelineDiagnosticsJson(partial);
    Check(pipeline["captureState"] == "recovering" && pipeline["captureFailure"] == "source" &&
        pipeline["hardwarePipeline"].toObject()["fallbackState"] == "hardware-quarantined");
    Check(PipelineDiagnosticsJson(StreamStatus{})["hardwarePipeline"].isNull());
    partial.capture.state = HostMediaState::Minimized;
    partial.capture.source = {CaptureImplementation::DesktopDuplication, true};
    Check(PipelineDiagnosticsJson(partial)["captureState"] == "minimized" &&
        PipelineDiagnosticsJson(partial)["captureBackend"] == "dxgi" && PipelineDiagnosticsJson(partial)["captureFallback"] == true);
    partial.capture.state = HostMediaState::SourceClosed;
    Check(PipelineDiagnosticsJson(partial)["captureState"] == "source-closed");
    QTemporaryDir files; Check(files.isValid()); const auto path = files.filePath("profile.ini");
    RoomProfile profile(path);
    const auto guest = profile.nickname(); Check(guest.startsWith("Guest-") && guest.size() == 14);
    Check(RoomProfile(path).nickname() == guest);
    for (int preset = 0; preset < 2; ++preset) for (int resolution = 0; resolution < 3; ++resolution)
    for (int fps = 0; fps < 2; ++fps) for (int bitrate = 0; bitrate < 2; ++bitrate) {
        StreamPreferences settings; settings.preset = StreamPreset(preset); settings.resolution = ResolutionMode(resolution);
        settings.width = 1280; settings.height = 720; settings.fps = 144; settings.fpsMode = SettingMode(fps);
        settings.bitrateMode = SettingMode(bitrate); settings.bitrateLimitBps = 9000000; settings.aggregateUploadLimitBps = 30000000;
        Check(profile.saveStreamPreferences(settings));
        const auto saved = RoomProfile(path).streamPreferences();
        Check(StreamPreferencesJson(saved) == StreamPreferencesJson(settings));
        const auto config = ParseRoomSessionConfig(QJsonObject{{"origin", "https://example.invalid"}, {"host", true}, {"stream", StreamPreferencesJson(saved)}});
        Check(StreamPreferencesJson(config.media.preferences) == StreamPreferencesJson(saved));
    }
    StreamPreferences automatic; Check(profile.saveStreamPreferences(automatic));
    Check(!RoomProfile(path).streamPreferences().bitrateLimitBps);
    auto invalid = automatic; invalid.width = 3; Check(!profile.saveStreamPreferences(invalid));
    Check(profile.streamPreferences().width == 1920);
    Check(profile.savePlayback({23, true})); Check(!profile.savePlayback({101, false}));
    Check(RoomProfile(path).playback().volume == 23 && RoomProfile(path).playback().muted);
    for (const auto& bytes : {QByteArray("[]"), QByteArray("{\"width\":3}"), QByteArray("{\"bitrateMode\":\"manual\"}"),
            QByteArray("{\"width\":\"1280\"}"), QByteArray("{\"password\":\"never-accepted\"}"), QByteArray(5000, 'x')}) {
        { QSettings raw(path, QSettings::IniFormat); raw.setValue("stream/v1", bytes); raw.sync(); }
        Check(RoomProfile(path).streamPreferences().width == 1920);
        Check(RoomProfile(path).playback().volume == 23); // Corrupt stream does not reset playback or nickname.
        Check(RoomProfile(path).nickname() == guest);
    }
    { QSettings raw(path, QSettings::IniFormat); raw.setValue("playback/v1", QByteArray("{\"volume\":50.5,\"muted\":true}")); raw.sync(); }
    Check(RoomProfile(path).playback().volume == 100 && !RoomProfile(path).playback().muted);
    Check(profile.saveDecoder("software") && RoomProfile(path).decoder() == "software");
    { QSettings raw(path, QSettings::IniFormat); raw.setValue("decoder/v1", "unsupported"); raw.sync(); }
    Check(RoomProfile(path).decoder() == "auto");
    // A directory cannot be a settings file. Failed writes must not change the
    // in-memory defaults later consumed by browser sessions.
    RoomProfile unwritable(files.path());
    Check(!unwritable.savePlayback({12, true})); Check(unwritable.playback().volume == 100);
    Check(!unwritable.saveDecoder("software") && unwritable.decoder() == "auto");
    auto valid = automatic; valid.width = 1280;
    Check(!unwritable.saveStreamPreferences(valid)); Check(unwritable.streamPreferences().width == 1920);
}
void NormalHomeScenario(const QUrl& origin) {
    using Directory = screenshare::room::qt::RoomDirectory;
    QTemporaryDir profiles; Check(profiles.isValid());
    auto audio = std::make_shared<proof::AudioEvidence>();
    const auto hostFile = profiles.filePath("normal-host.ini");
    RoomProfile profile(hostFile);
    StreamPreferences prefs; prefs.resolution = ResolutionMode::Fixed; prefs.width = 320; prefs.height = 180; prefs.fps = 30;
    Check(profile.saveStreamPreferences(prefs));
    StreamPreferences createdPreferences;
    RoomApplication host(origin, [factory = Factory(audio), &createdPreferences](WindowsRoomRuntimeOptions options) {
        createdPreferences = options.preferences; return factory(std::move(options));
    }, true, hostFile, false, true);
    const auto viewerProfile = profiles.filePath("normal-viewer.ini");
    Check(RoomProfile(viewerProfile).saveDeviceKey(RoomProfile::Device::Output, AudioDevices::key(L"headset-id")));
    RoomApplication viewer(origin, Factory(audio), true, viewerProfile, false, true);
    viewer.browser()->listDevices = TestAudioDevices;
    bool attached = true;
    host.browser()->listDevices = [&](RoomProfile::Device role) { return attached ? TestAudioDevices(role) : AudioDevices::List{}; };
    host.show(); viewer.show();
    Check(host.window().focusWidget() == &host.window());
    Check(viewer.window().focusWidget() == &viewer.window());
    auto* stack = host.window().findChild<QStackedWidget*>("AppPageStack");
    Check(host.home() && viewer.home() && stack->currentWidget() == host.home());
    Check(!host.home()->findChild<QNetworkAccessManager*>()); // No legacy /rooms client.
    Wait([&] { return host.browser()->directory().status().phase == Directory::Phase::Ready &&
        viewer.browser()->directory().status().phase == Directory::Phase::Ready; });
    const auto attempts = host.browser()->directory().connectionAttempts();
    const auto previews = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");
    auto snapshot = [&](const QString& name) {
        if (previews.isEmpty()) return;
        QCoreApplication::processEvents();
        Check(QDir().mkpath(previews));
        const auto ratio = host.window().devicePixelRatioF();
        QPixmap rendered(host.window().size() * ratio); rendered.setDevicePixelRatio(ratio); rendered.fill(Qt::transparent);
        host.window().render(&rendered);
        Check(rendered.save(QDir(previews).filePath(name + ".png")));
    };
    host.window().findChild<QPushButton*>("TitleProfile")->click();
    auto* preferences = host.window().findChild<QWidget*>("ProfilePreferences"); Check(preferences);
    Check(!preferences->isWindow() && !host.home()->isVisible());
    const auto originalName = host.browser()->profileName();
    preferences->findChild<QLineEdit*>("profileNickname")->setText(" ");
    Check(!preferences->findChild<QPushButton*>("saveProfile"));
    Check(preferences->isVisible() && !preferences->findChild<QLabel*>("profileError")->text().isEmpty());
    Check(host.browser()->profileName() == originalName);
    preferences->findChild<QLineEdit*>("profileNickname")->setText("Auto saved");
    Check(RoomProfile(hostFile).nickname() == "Auto saved");
    snapshot("profile");
    preferences->findChild<QPushButton*>("preferencesBack")->click();
    Check(host.home()->isVisible() && host.browser()->profileName() == "Auto saved");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    for (const auto size : {QSize(740,600), QSize(800,600), QSize(1000,820), QSize(1200,850)}) {
        host.window().resize(size); QCoreApplication::processEvents();
        snapshot(QString("home-%1").arg(size.width()));
        host.home()->findChild<QPushButton*>("HomePrimary")->click();
        Check(!host.browser()->findChild<QLineEdit*>("roomNickname"));
        Check(host.browser()->findChild<QPushButton*>("createV2Room")->isVisible());
        Check(!host.browser()->findChild<QPushButton*>("joinV2Room")->isVisible());
        host.browser()->findChild<QLineEdit*>("roomName")->setText("Friday games");
        auto* passwordField = host.browser()->findChild<QLineEdit*>("roomPassword");
        auto* eye = passwordField->findChild<QAction*>("togglePasswordVisibility");
        eye->trigger(); Check(passwordField->echoMode() == QLineEdit::Normal);
        eye->trigger(); Check(passwordField->echoMode() == QLineEdit::Password);
        auto* visibility = host.browser()->findChild<QWidget*>("RoomVisibility")->findChild<QButtonGroup*>();
        visibility->button(1)->click(); Check(!host.browser()->findChild<QCheckBox*>("publicRoom")->isChecked());
        visibility->button(0)->click();
        auto* selectedPreview=host.browser()->findChild<QLabel*>("createSourcePreview");
        Check(selectedPreview && selectedPreview->isVisible() && !selectedPreview->pixmap().isNull());
        auto* sourceChoice = host.browser()->findChild<QPushButton*>("chooseCaptureSource");
        sourceChoice->setFocus(); sourceChoice->click(); QCoreApplication::processEvents();
        auto* picker = host.browser()->findChild<QDialog*>("SourcePickerDialog");
        Check(picker && picker->isVisible() && !picker->isWindow());
        auto* cards = picker->findChild<QListWidget*>("SourceCards");
        Check(cards->height() > 140 && cards->currentItem());
        const auto selectedBefore = host.browser()->findChild<QComboBox*>("captureSource")->currentData();
        picker->findChild<QButtonGroup*>("SourceKinds")->button(1)->click();
        Check(!picker->findChild<QPushButton*>("confirmSourceSelection")->isEnabled());
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(picker,&escape);
        Check(!picker->isVisible() && host.browser()->findChild<QComboBox*>("captureSource")->currentData()==selectedBefore);
        Check(host.window().focusWidget()==sourceChoice);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        sourceChoice->setFocus(); sourceChoice->click(); QCoreApplication::processEvents();
        picker=host.browser()->findChild<QDialog*>("SourcePickerDialog");
        picker->findChild<QPushButton*>("confirmSourceSelection")->click();
        Check(!picker->isVisible() && !host.browser()->findChild<QLabel*>("createSourceSummary")->text().isEmpty());
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        host.window().resize(size + QSize(20,20)); QCoreApplication::processEvents(); host.window().resize(size);
        Check(host.browser()->findChild<QLineEdit*>("roomName")->text() == "Friday games");
        host.window().findChild<QPushButton*>("TitleSettings")->click();
        auto* settingsPage = host.window().findChild<QWidget*>("ProfilePreferences"); Check(settingsPage && !settingsPage->isWindow());
        snapshot(QString("settings-%1").arg(size.width()));
        auto* audioTab = settingsPage->findChild<QPushButton*>("preferencesAudio");
        audioTab->click();
        SelectAudioDevice(settingsPage,"profileMicrophone",2);
        auto* voiceOutput = settingsPage->findChild<QComboBox*>("profileVoiceOutput");
        Check(voiceOutput && voiceOutput->currentText().endsWith("Sonar - Chat"));
        Check(settingsPage->findChild<QComboBox*>("profileOutput")->currentText().endsWith("Sonar - Gaming"));
        SelectAudioDevice(settingsPage,"profileVoiceOutput",2);
        SelectAudioDevice(settingsPage,"profileOutput",1);
        using Device = RoomProfile::Device;
        Check(RoomProfile(hostFile).deviceKey(Device::Microphone)==AudioDevices::key(L"mic-id-2"));
        Check(RoomProfile(hostFile).deviceKey(Device::Output)==AudioDevices::key(L"headset-id"));
        Check(RoomProfile(hostFile).deviceKey(Device::VoiceOutput)==AudioDevices::key(L"speaker-id"));
        QFile savedProfile(hostFile);
        Check(savedProfile.open(QIODevice::ReadOnly));
        const auto bytes=savedProfile.readAll(); savedProfile.close();
        Check(!bytes.contains("headset-id") && !bytes.contains("mic-id") && !bytes.contains("USB microphone"));
        snapshot(QString("audio-%1").arg(size.width()));
        auto* micTest = settingsPage->findChild<QPushButton*>("testMicrophone");
        auto* testStatus = settingsPage->findChild<QLabel*>("micTestStatus");
        auto* level = settingsPage->findChild<QProgressBar*>("micTestLevel");
        Check(micTest && micTest->isVisible() && testStatus && level && !level->isVisible());
        auto evidence = std::make_shared<proof::AudioEvidence>();
        std::wstring testMic, testOutput;
        auto* prefs = static_cast<AppPreferences*>(settingsPage);
        prefs->micTestDevices = [&,evidence](std::wstring input, std::wstring output) {
            testMic = input; testOutput = output;
            return proof::SyntheticAudio(evidence);
        };
        if (size.width()==740) {
            auto* suppression = settingsPage->findChild<QComboBox*>("profileNoiseSuppression");
            Check(suppression && suppression->count()==5 && suppression->currentText()=="Low");
            micTest->click();
            Wait([&]{ return level->isVisible() && level->value()>0 && testStatus->text()=="Listening live"; });
            Check(testMic==L"mic-id-2" && testOutput==L"speaker-id" && evidence->audibleBlocks>0);
            snapshot("mic-live");
            for (int value : {0,2,3,4,1}) {
                SelectAudioDevice(settingsPage,"profileNoiseSuppression",value);
                Check(int(RoomProfile(hostFile).noiseSuppression())==value);
                Check(evidence->liveCaptures==1 && evidence->liveOutputs==1 && micTest->text()=="Stop");
            }
            Check(evidence->captureStarts==1 && evidence->outputStarts==1);
            micTest->click();
            Check(!level->isVisible() && !evidence->liveOutputs && !evidence->liveCaptures);
        }
        micTest->click();
        Wait([&]{ return evidence->liveCaptures>0; });
        const auto outputs = evidence->outputStarts.load();
        attached=false;
        settingsPage->findChild<QPushButton*>("preferencesGeneral")->click();
        Check(!evidence->liveCaptures && evidence->outputStarts==outputs);
        audioTab->click();
        auto* input=settingsPage->findChild<QComboBox*>("profileMicrophone");
        Check(input->currentText().contains("unavailable") && !input->currentData().isValid());
        Check(voiceOutput->currentText().contains("communications") && !voiceOutput->currentData().isValid());
        const auto starts = evidence->captureStarts.load();
        micTest->click();
        Check(evidence->captureStarts==starts && micTest->text()=="Test mic");
        Check(settingsPage->findChild<QLabel*>("playbackError")->text().contains("available microphone"));
        Check(RoomProfile(hostFile).deviceKey(Device::Microphone)==AudioDevices::key(L"mic-id-2"));
        attached=true;
        settingsPage->findChild<QPushButton*>("preferencesGeneral")->click();
        Check(!settingsPage->findChild<QLabel*>("playbackError")->isVisible());
        audioTab->click();
        Check(input->currentIndex()==2 && settingsPage->findChild<QComboBox*>("profileOutput")->currentIndex()==1);
        Check(voiceOutput->currentIndex()==2);
        Check(input->itemText(1)!=input->itemText(2));
        SelectAudioDevice(settingsPage,"profileMicrophone",0);
        SelectAudioDevice(settingsPage,"profileOutput",0);
        Check(RoomProfile(hostFile).deviceKey(Device::VoiceOutput)==AudioDevices::key(L"speaker-id"));
        SelectAudioDevice(settingsPage,"profileVoiceOutput",0);
        Check(RoomProfile(hostFile).deviceKey(Device::VoiceOutput).isEmpty());
        micTest->click();
        Wait([&]{ return evidence->liveCaptures>0; });
        Check(testMic.empty() && testOutput.empty());
        micTest->click();
        Check(!evidence->liveCaptures && !evidence->liveOutputs && evidence->outputStarts==outputs+1);
        Check(RoomProfile(hostFile).deviceKey(Device::Microphone).isEmpty() && RoomProfile(hostFile).deviceKey(Device::Output).isEmpty());
        auto* focusedVolume = settingsPage->findChild<QSpinBox*>("profileVolume");
        focusedVolume->setFocus();
        QMouseEvent emptyClick(QEvent::MouseButtonPress, QPointF(4,4), QPointF(settingsPage->mapToGlobal(QPoint(4,4))), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(settingsPage, &emptyClick);
        Check(host.window().focusWidget() == nullptr);
        settingsPage->findChild<QPushButton*>("preferencesSharing")->click();
        auto* fps = settingsPage->findChild<QComboBox*>("profileFps");
        auto* include = settingsPage->findChild<QCheckBox*>("profileAudio");
        Check(fps->isVisible() && include->isVisible());
        const auto index = fps->currentIndex();
        fps->setCurrentIndex(fps->findData(60));
        Check(RoomProfile(hostFile).streamPreferences().fps == 60);
        fps->setCurrentIndex(index);
        include->click(); Check(!RoomProfile(hostFile).includeAudio());
        snapshot(QString("sharing-defaults-%1").arg(size.width()));
        include->click(); Check(RoomProfile(hostFile).includeAudio());
        settingsPage->findChild<QPushButton*>("preferencesGeneral")->click();
        settingsPage->findChild<QPushButton*>("preferencesShortcuts")->click();
        auto bind=[&](int index,int key,Qt::KeyboardModifiers modifiers=Qt::NoModifier) {
            auto* button=settingsPage->findChild<QPushButton*>("bindShortcut"+QString::number(index));
            Check(button && button->isVisible());
            button->click();
            QKeyEvent press(QEvent::KeyPress,key,modifiers);
            QApplication::sendEvent(button,&press);
            return button;
        };
        auto* talk=bind(1,Qt::Key_F8);
        Check(talk->text()=="F8" && RoomProfile(hostFile).shortcut("talk")!=0);
        auto* conflict=bind(2,Qt::Key_F8);
        Check(settingsPage->findChild<QLabel*>("shortcutHelp")->text().contains("Already used"));
        QKeyEvent cancel(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
        QApplication::sendEvent(conflict,&cancel);
        Check(conflict->text()=="Set shortcut" && RoomProfile(hostFile).shortcut("playback")==0);
        bind(0,Qt::Key_M,Qt::ControlModifier|Qt::ShiftModifier);
        bind(3,Qt::Key_P,Qt::ControlModifier|Qt::ShiftModifier);
        snapshot(QString("shortcuts-%1").arg(size.width()));
        for(int i:{0,1,3})settingsPage->findChild<QPushButton*>("clearShortcut"+QString::number(i))->click();
        Check(RoomProfile(hostFile).shortcut("talk")==0 && talk->text()=="Set shortcut");
        settingsPage->findChild<QPushButton*>("preferencesGeneral")->click();
        if (!previews.isEmpty()) {
            audioTab->click();
            auto* volume = settingsPage->findChild<QSpinBox*>("profileVolume");
            volume->setFocus(); volume->selectAll();
            snapshot(QString("volume-focused-%1").arg(size.width()));
            settingsPage->findChild<QPushButton*>("preferencesGeneral")->click();
            auto* decoder = settingsPage->findChild<QComboBox*>("profileDecoder");
            decoder->showPopup(); QCoreApplication::processEvents();
            Check(!decoder->view()->verticalScrollBar()->isVisible());
            Check(decoder->view()->viewport()->rect().contains(decoder->view()->visualRect(decoder->model()->index(1,0))));
            Check(QApplication::activePopupWidget());
            Check(QApplication::activePopupWidget()->y() >= decoder->mapToGlobal(QPoint(0, decoder->height())).y() + 6);
            Check(decoder->grab().save(QDir(previews).filePath(QString("dropdown-open-control-%1.png").arg(size.width()))));
            Check(QApplication::activePopupWidget()->grab().save(QDir(previews).filePath(QString("dropdown-%1.png").arg(size.width()))));
            auto* viewport = decoder->view()->viewport();
            const auto point = decoder->view()->visualRect(decoder->model()->index(1,0)).center();
            QMouseEvent hover(QEvent::MouseMove, QPointF(point), QPointF(viewport->mapToGlobal(point)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &hover); QCoreApplication::processEvents();
            const auto hoveredImage = viewport->grab().toImage();
            Check(hoveredImage.save(QDir(previews).filePath(QString("dropdown-hover-%1.png").arg(size.width()))));
            const auto chosenPoint = decoder->view()->visualRect(decoder->model()->index(0,0)).center();
            QMouseEvent chosenHover(QEvent::MouseMove, QPointF(chosenPoint), QPointF(viewport->mapToGlobal(chosenPoint)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &chosenHover); QCoreApplication::processEvents();
            const auto chosenHoveredImage = viewport->grab().toImage();
            Check(chosenHoveredImage.save(QDir(previews).filePath(QString("dropdown-chosen-hover-%1.png").arg(size.width()))));
            QEvent leave(QEvent::Leave); QApplication::sendEvent(viewport, &leave); QCoreApplication::processEvents();
            Check(hoveredImage != viewport->grab().toImage());
            Check(chosenHoveredImage != viewport->grab().toImage());
            Check(QApplication::activePopupWidget()->grab().save(QDir(previews).filePath(QString("dropdown-left-%1.png").arg(size.width()))));
            decoder->hidePopup();
            for (int option = 0; option < 20; ++option) decoder->addItem(QString("Option %1").arg(option));
            decoder->showPopup(); QCoreApplication::processEvents();
            Check(decoder->view()->verticalScrollBar()->isVisible());
            Check(QApplication::activePopupWidget()->grab().save(QDir(previews).filePath(QString("dropdown-scroll-%1.png").arg(size.width()))));
            decoder->hidePopup();
        }
        settingsPage->findChild<QPushButton*>("preferencesBack")->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        Check(host.browser()->isVisible() && host.browser()->findChild<QLineEdit*>("roomName")->text() == "Friday games");
        snapshot(QString("create-%1").arg(size.width()));
        sourceChoice->setFocus(); sourceChoice->click(); QCoreApplication::processEvents();
        picker=host.browser()->findChild<QDialog*>("SourcePickerDialog");
        auto* sources=picker->findChild<QListWidget*>("SourceCards");
        // Check a larger source list, long titles, and stable wrapping while scrolling.
        for(int index=0;index<9;++index) sources->addItem(new QListWidgetItem(*sources->item(0)));
        sources->item(1)->setText(QString(160,'W'));
        QCoreApplication::processEvents();
        const auto sourceGrid=sources->gridSize();
        for(int frame=0;frame<10;++frame){QCoreApplication::processEvents();Check(sources->gridSize()==sourceGrid);}
        Check(sources->verticalScrollBar()->maximum()>0);
        snapshot(QString("source-picker-%1").arg(size.width()));
        picker->reject();
        auto* advanced = host.browser()->findChild<QPushButton*>("OptionsDisclosure");
        Check(advanced && advanced->height() >= 30);
        for (auto* label : advanced->findChildren<QLabel*>()) {
            if (!label->text().isEmpty()) Check(label->width() >= label->sizeHint().width());
        }
        auto* section = host.browser()->findChild<QScrollArea*>("StreamSectionScroll");
        const auto beforeOptions = section->geometry();
        const auto beforeViewport = section->viewport()->size();
        const auto beforeResolutionSize = host.browser()->findChild<QComboBox*>("createResolution")->size();
        const int beforeScroll = section->verticalScrollBar()->value();
        advanced->click(); QCoreApplication::processEvents();
        auto* options = host.browser()->findChild<QWidget*>("AdvancedOptionsContent");
        Check(options && options->isVisible() && !options->isWindow());
        Check(section->geometry()==beforeOptions);
        Check(section->viewport()->size()==beforeViewport);
        Check(host.browser()->findChild<QComboBox*>("createResolution")->size()==beforeResolutionSize);
        Check(section->verticalScrollBar()->value()==beforeScroll);
        auto* resolution = host.browser()->findChild<QComboBox*>("createResolution");
        resolution->setFocus(); const int chosen = resolution->currentIndex();
        QWheelEvent wheel(QPointF(5,5),QPointF(resolution->mapToGlobal(QPoint(5,5))),QPoint(),QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
        QApplication::sendEvent(resolution,&wheel); Check(resolution->currentIndex()==chosen);
        if (const auto output = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !output.isEmpty())
            Check(section->grab().save(QDir(output).filePath(QString("advanced-%1.png").arg(size.width()))));
        advanced->click(); Check(!options->isVisible());
        if (size.height() >= 820) Check(host.browser()->findChild<QScrollArea*>("RoomBrowserScroll")->verticalScrollBar()->maximum() == 0);
        host.browser()->findChild<QPushButton*>("roomBack")->click();
        host.home()->findChild<QPushButton*>("HomeSecondary")->click();
        auto* invite = host.home()->findChild<QDialog*>("JoinRoomDialog");
        Check(invite && !invite->isWindow() && invite->isVisible() && stack->currentWidget()==host.home());
        Check(!host.browser()->findChild<QPushButton*>("createV2Room")->isVisible());
        snapshot(QString("join-%1").arg(size.width()));
        invite->findChild<QPushButton*>("closeJoinRoom")->click();
        Check(!invite->isVisible() && stack->currentWidget()==host.home());
    }
    for (int i = 0; i < 3; ++i) {
        host.home()->findChild<QPushButton*>("HomePrimary")->click();
        Check(stack->currentWidget() == host.browser() && !host.keepingScreenAwake());
        host.browser()->findChild<QLineEdit*>("roomPassword")->setText("discard-on-back");
        host.browser()->findChild<QPushButton*>("roomBack")->click();
        Check(stack->currentWidget() == host.home() && host.browser()->findChild<QLineEdit*>("roomPassword")->text().isEmpty());
        host.home()->refreshRooms();
    }
    Check(host.browser()->directory().connectionAttempts() >= attempts && stack->count() == 2);
    viewer.home()->findChild<QPushButton*>("HomeSecondary")->click();
    auto* inviteDialog=viewer.home()->findChild<QDialog*>("JoinRoomDialog");
    Check(inviteDialog && inviteDialog->findChild<QLineEdit*>("roomInvite")->text().isEmpty());
    inviteDialog->reject();
    host.home()->findChild<QPushButton*>("HomePrimary")->click();
    host.browser()->findChild<QLineEdit*>("roomName")->setText("<b>Normal home</b>");
    host.browser()->findChild<QWidget*>("StreamPresets")->findChild<QButtonGroup*>()->button(1)->click();
    host.browser()->findChild<QComboBox*>("createBitrate")->setCurrentIndex(1);
    host.browser()->findChild<QLineEdit*>("roomPassword")->setText("normal-home-secret");
    host.browser()->findChild<QPushButton*>("createV2Room")->click();
    auto selectedRow = [&]() -> QWidget* {
        if (!host.session()) return nullptr;
        const auto id = QString::fromStdString(host.session()->session().status().roomId);
        for (auto* row : viewer.home()->findChildren<QWidget*>("HomeRoomRow"))
            if (row->property("roomId").toString() == id) return row;
        return nullptr;
    };
    Wait([&] { return host.session() && host.session()->session().status().phase == RoomPhase::Active &&
        !host.browser()->directory().running() && selectedRow(); });
    Check(host.keepingScreenAwake() && stack->count() == 3);
    Check(createdPreferences.preset == StreamPreset::Quality && createdPreferences.width == 320 &&
        createdPreferences.height == 180 && createdPreferences.fps == 30 &&
        createdPreferences.bitrateMode == SettingMode::Manual && createdPreferences.bitrateLimitBps == 2000000);
    auto* title = selectedRow()->findChild<QLabel*>("HomeInfoPrimary");
    Check(title && title->text() == "<b>Normal home</b>" && title->textFormat() == Qt::PlainText);
    auto* search = viewer.home()->findChild<QLineEdit*>("roomSearch");
    search->setText("no matching title"); Check(selectedRow()->isHidden());
    if (!previews.isEmpty()) { QCoreApplication::processEvents(); Check(viewer.window().grab().save(QDir(previews).filePath("room-search-empty.png"))); }
    search->clear(); Check(!selectedRow()->isHidden());
    const auto* stableRow = selectedRow();
    viewer.home()->setPushedRooms({{QString::fromStdString(host.session()->session().status().roomId), "<b>Normal home</b>", 0, true, 0, true}});
    if(!previews.isEmpty()){QCoreApplication::processEvents();Check(viewer.window().grab().save(QDir(previews).filePath("room-list-populated.png")));}
    Check(selectedRow() == stableRow);
    selectedRow()->findChild<QPushButton*>("HomeTinyButton")->click();
    Check(!viewer.session() && viewer.window().findChild<QStackedWidget*>("AppPageStack")->currentWidget()==viewer.home());
    auto* passwordPrompt=viewer.home()->findChild<QDialog*>("JoinRoomDialog");
    Check(passwordPrompt && passwordPrompt->findChild<QLineEdit*>("joinPassword")->isVisible());
    passwordPrompt->findChild<QLineEdit*>("joinPassword")->setText("normal-home-secret");
    passwordPrompt->findChild<QPushButton*>("joinWithPassword")->click();
    Wait([&] { return viewer.session() && viewer.session()->session().status().phase == RoomPhase::Active; });
    Wait([&] { return viewer.session()->session().frameStatistics().received >= 3; });
    Check(viewer.session()->session().status().playback.selected.deviceId==L"headset-id");
    std::optional<RoomCloseReason> observedClosure;
    auto observeEnd=viewer.session()->session().statusChanged;
    viewer.session()->session().statusChanged=[&,observeEnd](const auto& status) {
        if(status.closeReason)observedClosure=status.closeReason;
        if(observeEnd)observeEnd(status);
    };
    host.session()->findChild<QPushButton*>("stopRoom")->click();
    Wait([&] { return !host.session() && host.home()->isVisible() && !viewer.session() && viewer.home()->isVisible(); });
    Check(!viewer.keepingScreenAwake());
    Check(observedClosure==RoomCloseReason::HostLeft);
    QWidget* endToast=nullptr;
    Wait([&] {
        for(auto* toast:viewer.window().findChildren<QWidget*>("Toast"))
            if(auto* text=toast->findChild<QLabel*>("ToastText");text && text->text()=="The host ended the room." && toast->isVisible()) {
                endToast=toast;return true;
            }
        return false;
    });
    Check(viewer.window().findChild<QStackedWidget*>("AppPageStack")->currentWidget()==viewer.home());
    if(!previews.isEmpty()) {
        Wait([&]{return endToast->windowOpacity()>=0.99;});
        Check(endToast->grab().save(QDir(previews).filePath("room-ended-notice.png")));
    }
    const auto windowControls=host.window().findChildren<QPushButton*>("WindowControlButton");
    Check(windowControls.size()==2);windowControls[1]->click();
    Wait([&]{return host.window().isMaximized();});
    host.window().close(); viewer.window().close();
    Wait([&] { return host.finished() && viewer.finished(); });
    Check(!host.browser()->directory().running() && !viewer.browser()->directory().running());
    // Exercise the normal application's opt-in and profile-isolated storage,
    // independently of the low-level shell placement cases.
    RoomApplication reopened(origin,Factory(audio),true,hostFile,false,true);reopened.show();
    Wait([&]{return reopened.window().isMaximized();});Check(!reopened.window().isFullScreen());
    reopened.window().close();Wait([&]{return reopened.finished();});
}
void RoomEndNoticePolicyChecks() {
    RoomStatus ended;
    Check(RoomEndNotice(ended).isEmpty()); // A local Leave has no room.closed reason.
    ended.closeReason=RoomCloseReason::HostExpired;
    Check(RoomEndNotice(ended).contains("expired"));
    ended.closeReason=RoomCloseReason::ServerShutdown;
    Check(RoomEndNotice(ended).contains("room service"));
    ended.closeReason=RoomCloseReason::RemovedByHost;
    Check(RoomEndNotice(ended).isEmpty()); // Keep the persistent removal explanation.
    ended.closeReason=RoomCloseReason::HostLeft;ended.host=true;
    Check(RoomEndNotice(ended).isEmpty()); // A host's own Stop stays quiet.
}
void AdmissionFeedbackScenario() {
    QTcpServer service;Check(service.listen(QHostAddress::LocalHost,0));
    int responseStatus=409,admissions=0,runtimeStarts=0;
    QJsonObject lastAdmission;
    bool holdAdmissions=false;
    QByteArray responseCode="full";
    QObject::connect(&service,&QTcpServer::newConnection,&service,[&] {
        auto* peer=service.nextPendingConnection();
        QObject::connect(peer,&QTcpSocket::disconnected,peer,&QObject::deleteLater);
        auto buffer=std::make_shared<QByteArray>();auto handled=std::make_shared<bool>(false);
        QObject::connect(peer,&QTcpSocket::readyRead,&service,[&,peer,buffer,handled] {
            *buffer+=peer->readAll();if(*handled)return;
            const auto end=buffer->indexOf("\r\n\r\n");if(end<0)return;
            qint64 length=0;
            for(const auto& line:buffer->left(end).split('\n'))
                if(line.toLower().startsWith("content-length:"))length=line.mid(15).trimmed().toLongLong();
            Check(length>=0 && length<16384);if(buffer->size()<end+4+length)return;
            *handled=true;
            const bool admission=buffer->startsWith("POST ");
            if(admission){++admissions;lastAdmission=QJsonDocument::fromJson(buffer->mid(end+4,length)).object();}
            if(admission && holdAdmissions)return;
            const auto body=QByteArray("{\"v\":2,\"error\":\"")+(admission?responseCode:QByteArray("not_found"))+"\"}";
            peer->write("HTTP/1.1 "+QByteArray::number(admission?responseStatus:404)+" Result\r\nContent-Type: application/json\r\nContent-Length: "+
                QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);peer->disconnectFromHost();
        });
    });
    QTemporaryDir profile;Check(profile.isValid());const auto profilePath=profile.filePath("feedback.ini");
    {RoomProfile saved(profilePath);Check(saved.saveNickname("Feedback viewer"));}
    QtRoomSession::Factory factory=[&](auto) -> RoomRuntimeFactory {
        return [&](auto,auto) -> std::unique_ptr<RoomRuntime> {++runtimeStarts;throw std::runtime_error("Rejected admission started media");};
    };
    RoomBrowserWindow browser(QUrl("http://127.0.0.1:"+QString::number(service.serverPort())),factory,true,profilePath,false);
    unsigned returnedHome=0;
    browser.ShowBackButton();browser.back=[&]{Check(!browser.activeSession());++returnedHome;};
    const auto invite=MakeRoomLink("feedback-room");browser.OpenJoin(invite);browser.resize(740,600);browser.show();
    auto* inviteField=browser.findChild<QLineEdit*>("joinRoomId");
    auto* joinButton=browser.findChild<QPushButton*>("joinV2Room");
    auto* cancelJoin=browser.findChild<QPushButton*>("pasteRoomLink");
    auto* rooms=browser.findChild<QWidget*>("publicRooms");
    auto geometry=[&]{return std::array{inviteField->geometry(),joinButton->geometry(),cancelJoin->geometry(),rooms->geometry()};};
    for(const bool home:{false,true}) {
        holdAdmissions=true;QCoreApplication::processEvents();const auto before=geometry();
        const auto beforeRequests=admissions;
        const auto beforeHome=returnedHome;
        joinButton->click();Check(browser.activeSession());
        Wait([&]{return admissions==beforeRequests+1;});
        Check(inviteField->isReadOnly() && !rooms->isEnabled() && !joinButton->isEnabled());
        Check(joinButton->text()=="Joining…" && cancelJoin->text()=="Cancel" && cancelJoin->isEnabled());
        Check(cancelJoin->accessibleName()=="Cancel joining room");
        Check(browser.findChild<QLabel*>("browserError")->text()=="Joining room…");
        if(geometry()!=before) {
            const auto after=geometry();
            for(size_t i=0;i<before.size();++i)std::cerr<<"Join layout "<<i<<": "<<before[i].x()<<','<<before[i].y()<<','<<before[i].width()<<','<<before[i].height()
                <<" -> "<<after[i].x()<<','<<after[i].y()<<','<<after[i].width()<<','<<after[i].height()<<'\n';
            Check(false);
        }
        auto* pending=browser.activeSession();
        joinButton->click();browser.JoinListedRoom("another-room");
        Check(browser.activeSession()==pending && inviteField->text()==invite && admissions==beforeRequests+1);
        if(!home)if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);const auto previousSize=browser.size();
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                browser.resize(size);QCoreApplication::processEvents();
                Check(browser.grab().save(QDir(output).filePath(QString("join-in-progress-%1.png").arg(size.width()))));
            }
            browser.resize(previousSize);QCoreApplication::processEvents();
        }
        auto delayedStatus=pending->session().statusChanged;
        if(home)browser.findChild<QPushButton*>("roomBack")->click();else cancelJoin->click();
        Check(returnedHome==beforeHome && !joinButton->isEnabled() && !cancelJoin->isEnabled());
        // An already queued success notification cannot reopen a cancelled join.
        auto late=pending->session().status();late.phase=RoomPhase::Connecting;delayedStatus(late);
        Check(browser.isVisible() && !pending->isVisible());
        cancelJoin->click(); // A repeated cancel cannot queue more work.
        Wait([&]{return !browser.activeSession();});
        Check(returnedHome==beforeHome+unsigned(home) && inviteField->text()==invite && !inviteField->isReadOnly());
        Check(joinButton->isEnabled() && joinButton->text()=="Join room" && rooms->isEnabled() && cancelJoin->text()=="Paste");
        Check(browser.findChild<QLabel*>("browserError")->text().isEmpty() && !browser.findChild<QDialog*>("RoomPasswordDialog"));
        Check(geometry()==before && runtimeStarts==0 && admissions==beforeRequests+1);
    }
    holdAdmissions=false;
    struct Failure {int status;const char* code;RoomError error;const char* message;};
    const Failure failures[]{
        {409,"full",RoomError::RoomFull,"This room is full. Wait for a viewer to leave or ask the host to increase the viewer limit."},
        {409,"closed",RoomError::RoomClosed,"This room is closed. Ask the host to start a new room."},
        {404,"not_found",RoomError::RoomNotFound,"This room could not be found. Ask the host for a current invite."},
        {429,"rate_limited",RoomError::RateLimited,"Too many room requests. Wait a moment before trying again."},
        {500,"full",RoomError::AdmissionUnconfirmed,"Could not confirm whether you entered the room. Wait a moment before trying again."},
    };
    for(const auto& failure:failures) {
        responseStatus=failure.status;responseCode=failure.code;
        const auto requestsBefore=admissions;auto observed=RoomError::None;
        auto* join=browser.findChild<QPushButton*>("joinV2Room");join->click();Check(browser.activeSession());
        auto update=browser.activeSession()->session().statusChanged;
        browser.activeSession()->session().statusChanged=[&,update](const auto& status) {
            if(status.phase==RoomPhase::Failed)observed=status.error;if(update)update(status);
        };
        auto* error=browser.findChild<QLabel*>("browserError");
        Wait([&]{return !browser.activeSession() && error->text()==failure.message;});
        Check(observed==failure.error && browser.isVisible() && error->isVisible() && join->isEnabled());
        Check(browser.findChild<QLineEdit*>("joinRoomId")->text()==invite && !browser.findChild<QDialog*>("RoomPasswordDialog"));
        Check(admissions==requestsBefore+1 && runtimeStarts==0);
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty() && failure.error==RoomError::RoomFull) {
            QDir().mkpath(output);
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                browser.resize(size);QCoreApplication::processEvents();
                Check(browser.grab().save(QDir(output).filePath(QString("join-room-full-%1.png").arg(size.width()))));
            }
        }
    }
    browser.OpenCreate();browser.activateWindow();
    auto* roomName=browser.findChild<QLineEdit*>("roomName");
    auto* roomPassword=browser.findChild<QLineEdit*>("roomPassword");
    auto* create=browser.findChild<QPushButton*>("createV2Room");
    const auto beforeValidation=admissions;
    for(const auto& invalid:QStringList{"   ",QString(65,'x'),QString("Room")+QChar(0x202e)}) {
        roomName->setText(invalid);create->click();QCoreApplication::processEvents();
        Check(!browser.activeSession() && roomName->text()==invalid && roomName->hasFocus());
        Check(browser.findChild<QLabel*>("browserError")->text().contains("1–64") && admissions==beforeValidation);
    }
    roomName->setText(QString(64,QChar(0x00e9))); // 64 Unicode characters, not 64 UTF-8 bytes.
    const QStringList invalidPasswords{QString(129,'x'),QString(65,QChar(0x00e9)),QString("secret")+QChar(0x7f)};
    for(const auto& invalid:invalidPasswords) {
        roomPassword->setText(invalid);create->click();QCoreApplication::processEvents();
        Check(!browser.activeSession() && roomPassword->text()==invalid && roomPassword->hasFocus() && admissions==beforeValidation);
        Check(!browser.findChild<QLabel*>("browserError")->text().isEmpty());
    }
    for(const auto size:{QSize(740,600),QSize(1000,820)}) {
        browser.resize(size);QCoreApplication::processEvents();
        auto* viewport=browser.findChild<QScrollArea*>("RoomBrowserScroll")->viewport();
        auto* card=roomPassword->parentWidget()->parentWidget();
        Wait([&]{return roomName->height()>=roomName->sizeHint().height() && roomPassword->height()>=roomPassword->sizeHint().height() &&
            card->rect().contains(QRect(roomPassword->mapTo(card,QPoint()),roomPassword->size())) &&
            viewport->rect().contains(QRect(roomPassword->mapTo(viewport,QPoint()),roomPassword->size()));});
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            Check(browser.grab().save(QDir(output).filePath(QString("create-invalid-password-%1.png").arg(size.width()))));
        }
    }
    const auto boundaryPassword=QString(64,QChar(0x00e9));roomPassword->setText(boundaryPassword);responseStatus=409;responseCode="full";
    create->click();Check(browser.activeSession());
    Wait([&]{return !browser.activeSession()->session().running();});
    Check(admissions==beforeValidation+1 && lastAdmission["password"].toString()==boundaryPassword);
    Check(lastAdmission["policy"].toObject()["name"].toString()==roomName->text() && runtimeStarts==0);
    browser.activeSession()->close();Wait([&]{return !browser.activeSession();});
    browser.OpenJoin(invite);responseStatus=403;responseCode="forbidden";joinButton->click();
    Wait([&]{return !browser.activeSession() && browser.findChild<QDialog*>("RoomPasswordDialog");});
    auto* passwordDialog=browser.findChild<QDialog*>("RoomPasswordDialog");
    auto* passwordEntry=passwordDialog->findChild<QLineEdit*>("joinPassword");
    auto* submitPassword=passwordDialog->findChild<QPushButton*>("joinWithPassword");
    const auto beforePasswordValidation=admissions;
    for(const auto& invalid:invalidPasswords) {
        passwordEntry->setText(invalid);submitPassword->click();QCoreApplication::processEvents();
        Check(passwordDialog->isVisible() && !browser.activeSession() && passwordEntry->hasFocus());
        Check(passwordEntry->text()==invalid && admissions==beforePasswordValidation && inviteField->text()==invite);
        Check(!passwordDialog->findChild<QLabel*>("joinPasswordFeedback")->text().isEmpty());
    }
    passwordEntry->setText(QString(65,QChar(0x00e9)));submitPassword->click();
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            browser.resize(size);QCoreApplication::processEvents();
            auto* message=passwordDialog->findChild<QLabel*>("joinPasswordFeedback");
            Check(passwordDialog->rect().contains(QRect(message->mapTo(passwordDialog,QPoint()),message->size())));
            Check(browser.grab().save(QDir(output).filePath(QString("join-invalid-password-%1.png").arg(size.width()))));
        }
    }
    responseStatus=409;responseCode="full";
    const auto acceptedPassword=QString(64,QChar(0x00e9));passwordEntry->setText(acceptedPassword);submitPassword->click();
    Wait([&]{return !browser.activeSession() && browser.findChild<QLabel*>("browserError")->text().startsWith("This room is full");});
    Check(admissions==beforePasswordValidation+1 && lastAdmission["password"].toString()==acceptedPassword && runtimeStarts==0);
    bool closed=false;browser.closed=[&]{closed=true;};browser.close();Wait([&]{return closed;});
    // The same service code means capacity exhaustion when creating a room.
    // Standalone sessions must explain that without suggesting viewer removal.
    responseStatus=409;responseCode="full";QString hostError;
    QtRoomSession host(nullptr,factory,true);host.error=[&](const auto& text){hostError=text;};
    RoomSessionConfig config;config.room.host=true;config.room.nickname="Host";config.room.name="Capacity check";
    config.room.origin="http://127.0.0.1:"+std::to_string(service.serverPort());
    Check(host.start(config));Wait([&]{return !host.running();});
    Check(host.status().error==RoomError::RoomFull && runtimeStarts==0 &&
        hostError=="The room service has reached its room limit. Wait for a room to close, then try again.");
    for(const bool hosting:{true,false}) {
        config.room.host=hosting;config.room.roomId=hosting?"":"feedback-room";
        RoomSessionWindow capacity(config,factory,true);capacity.show();
        Wait([&]{return !capacity.session().running();});
        auto* message=capacity.findChild<QLabel*>("roomError");
        const auto expected=hosting?hostError:QString::fromUtf8(failures[0].message);
        Check(message && message->isVisible() && message->text()==expected);
        auto status=capacity.session().status();capacity.session().statusChanged(status);
        Check(message->text()==expected); // Status refresh must retain the typed cause.
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                capacity.resize(size);QCoreApplication::processEvents();
                Check(capacity.grab().save(QDir(output).filePath(QString("session-capacity-%1-%2.png").arg(hosting?"host":"viewer").arg(size.width()))));
            }
        }
        // Exercise active-session failure pushes separately from admission. A
        // prior action error must not hide a new terminal room failure.
        status.phase=RoomPhase::Active;status.error=RoomError::None;capacity.session().statusChanged(status);
        message->setText("Could not complete the previous room action.");
        status.phase=RoomPhase::Failed;status.error=RoomError::Media;capacity.session().statusChanged(status);
        const auto recovery=hosting?"Stop sharing and start a new room":"Leave and rejoin the room";
        Check(message->text().contains("audio or video failed") && message->text().contains(recovery));
        status.error=RoomError::Transport;capacity.session().statusChanged(status);
        Check(message->text().contains("connection to the room service was lost") && message->text().contains(recovery));
        Check(capacity.findChild<QPushButton*>("stopRoom")->isEnabled() && runtimeStarts==0);
        if(hosting) {
            status.phase=RoomPhase::Active;status.error=RoomError::None;
            status.audio.selected.kind=AudioKind::SharedSource;status.audio.health.state=AudioEndpointState::Failed;
            capacity.session().statusChanged(status);
            auto* health=capacity.findChild<QLabel*>("audioHealth");Check(health->text().contains("Retrying automatically"));
            const auto previews=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");
            if(!previews.isEmpty()) {
                capacity.findChild<QPushButton*>("sessionDetails")->click();
                capacity.findChild<QTabWidget*>("SessionDetailsTabs")->setCurrentIndex(1);
            }
            for(const auto kind:{AudioKind::SharedSource,AudioKind::System,AudioKind::Microphone}) {
                status.audio.selected.kind=kind;capacity.session().statusChanged(status);
                Check(health->text().contains("Retrying automatically"));
                if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
                    for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                        capacity.resize(size);QCoreApplication::processEvents();
                        for(auto* parent=health->parentWidget();parent;parent=parent->parentWidget())
                            if(auto* scroll=qobject_cast<QScrollArea*>(parent))scroll->ensureWidgetVisible(health);
                        QCoreApplication::processEvents();Check(health->isVisible());
                        Check(capacity.grab().save(QDir(output).filePath(QString("host-%1-audio-retrying-%2.png").arg(AudioKindName(kind)).arg(size.width()))));
                    }
                }
            }
            status.audio.selected={AudioKind::Process,{},123};capacity.session().statusChanged(status);
            Check(!health->text().contains("Retrying automatically") && health->text().contains("Retry or select"));
        }
        capacity.close();
    }
}
void BrowserScenario(const QUrl& origin) {
    ProfileSettingsScenario();
    using Directory = screenshare::room::qt::RoomDirectory;
    QTemporaryDir profiles; Check(profiles.isValid());
    const auto hostFile = profiles.filePath("host.ini"), viewerFile = profiles.filePath("viewer.ini");
    {
        QSettings raw(hostFile, QSettings::IniFormat); raw.setValue("nickname", QString("Bad") + QChar(0x202e)); raw.sync();
    }
    RoomProfile profile(hostFile);
    Check(profile.nickname().startsWith("Guest-") && profile.nickname().size() == 14);
    Check(RoomProfile(hostFile).nickname() == profile.nickname());
    Check(!profile.saveNickname(QString("Bad") + QChar(0x202e)));
    Check(!profile.saveNickname(QString(33, 'a')));
    Check(profile.saveNickname(QStringLiteral(" Cafe\u0301 ")) && profile.nickname() == QStringLiteral("Caf\u00e9"));
    Check(RoomProfile(hostFile).nickname() == QStringLiteral("Caf\u00e9"));
    auto audio = std::make_shared<proof::AudioEvidence>();
    RoomApplication hostApp(origin, Factory(audio), true, hostFile, false);
    bool softwareDecoderSelected = false;
    RoomApplication viewerApp(origin, [factory = Factory(audio), &softwareDecoderSelected](WindowsRoomRuntimeOptions options) {
        softwareDecoderSelected = !options.preferHardwareDecoding; return factory(std::move(options));
    }, true, viewerFile, false);
    auto& host = *hostApp.browser(); auto& viewer = *viewerApp.browser();
    Directory audit(true); Check(audit.Start(origin)); hostApp.show(); viewerApp.show();
    viewer.OpenJoin();
    auto* hostStack = hostApp.window().findChild<QStackedWidget*>("AppPageStack");
    auto* viewerStack = viewerApp.window().findChild<QStackedWidget*>("AppPageStack");
    Check(hostStack && viewerStack && hostStack->count() == 1 && !host.isWindow());
    Check(!hostApp.keepingScreenAwake() && !viewerApp.keepingScreenAwake());
    Check(!hostApp.window().hasActiveSession() && !viewerApp.window().hasActiveSession());
    Wait([&] { return audit.status().phase == Directory::Phase::Ready && host.directory().status().phase == Directory::Phase::Ready && viewer.directory().status().phase == Directory::Phase::Ready; });
    Check(audit.status().rooms.empty() && host.directory().connectionAttempts() == 1);
    Check(!host.findChild<QLineEdit*>("roomNickname") && host.profileName() == QStringLiteral("Caf\u00e9"));
    host.findChild<QLineEdit*>("roomName")->setText("<b>Plain room</b>");
    host.findChild<QLineEdit*>("roomPassword")->setText("browser-test-secret");
    host.findChild<QPushButton*>("createV2Room")->click();
    Wait([&] { return host.activeSession() && host.activeSession()->session().status().phase == RoomPhase::Active &&
        !host.directory().running() && viewer.directory().status().rooms.size() == 1 && audit.status().rooms.size() == 1; });
    auto* list = viewer.findChild<QWidget*>("publicRooms");
    Check(list && list->findChildren<QFrame*>("HomeRoomRow").size()==1);
    Check(list->findChild<QLabel*>("HomeInfoPrimary")->text()=="<b>Plain room</b>" && list->findChild<QLabel*>("HomeLockedStatus"));
    list->findChild<QLineEdit*>("roomSearch")->setText("not present");
    Check(list->findChild<QFrame*>("HomeRoomRow")->isHidden());
    list->findChild<QLineEdit*>("roomSearch")->clear();
    const auto hostAttempts = host.directory().connectionAttempts();
    Check(hostStack->currentWidget() == host.activeSession() && hostStack->count() == 2);
    Check(host.activeSession()->window() == &hostApp.window() && hostApp.window().isVisible());
    Check(hostApp.keepingScreenAwake() && !host.isVisible());
    Check(hostApp.window().hasActiveSession());
    // Admission status can become Active before the Qt snapshot enables the
    // copy button. Wait for the actual control, not just the earlier room ID.
    Wait([&] { return !host.activeSession()->findChild<QLineEdit*>("roomLink")->text().isEmpty() &&
        host.activeSession()->findChild<QPushButton*>("copyRoomLink")->isEnabled(); });
    const auto roomLink = host.activeSession()->findChild<QLineEdit*>("roomLink")->text();
    Check(roomLink == MakeRoomLink(QString::fromStdString(host.activeSession()->session().status().roomId)));
    Check(!roomLink.contains("browser-test-secret") && !roomLink.contains(origin.toString()));
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    // Offscreen Qt clipboard only. Never replace the user's real Windows clipboard.
    host.activeSession()->findChild<QPushButton*>("copyRoomLink")->click(); Check(QApplication::clipboard()->text() == roomLink);
    viewer.findChild<QPushButton*>("pasteRoomLink")->click(); Check(viewer.findChild<QLineEdit*>("joinRoomId")->text() == roomLink);
#endif
    for (const auto& invalid : {roomLink + "?password=secret", roomLink + "#token", QString("https://other.example/room"), QString("screenshare://user:secret@room/v2/id"), QString("screenshare://room/v3/id"), QString("screenshare://room/v2/%2e%2e")}) {
        Check(!ParseRoomReference(invalid));
        viewer.findChild<QLineEdit*>("joinRoomId")->setText(invalid); viewer.findChild<QPushButton*>("joinV2Room")->click();
        Check(!viewer.activeSession() && !viewer.findChild<QLabel*>("browserError")->text().isEmpty());
    }
    Check(!ParseRoomReference(QString(129, 'x')) && !MakeRoomLink(roomLink).size());
    const auto parsed = ParseRoomSessionConfig(QJsonObject{{"origin", origin.toString()}, {"roomId", roomLink}}, true);
    Check(parsed.room.origin == origin.toString().toStdString() && parsed.room.roomId == host.activeSession()->session().status().roomId);
    list->findChild<QPushButton*>("HomeTinyButton")->click();
    Wait([&] { return !viewer.activeSession() && viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    auto* passwordPrompt = viewer.findChild<QDialog*>("RoomPasswordDialog");
    Check(passwordPrompt->isVisible() && !passwordPrompt->isWindow() && viewer.rect().contains(passwordPrompt->geometry()));
    if (const auto previews = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !previews.isEmpty()) {
        QCoreApplication::processEvents(); QDir().mkpath(previews);
        const auto ratio = passwordPrompt->devicePixelRatioF(); QPixmap image(passwordPrompt->size()*ratio);
        image.setDevicePixelRatio(ratio); image.fill(Qt::transparent); passwordPrompt->render(&image);
        Check(image.save(QDir(previews).filePath("join-protected.png")));
    }
    viewer.findChild<QPushButton*>("cancelRoomPassword")->click();
    Wait([&] { QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);return !viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    Wait([&] { return viewer.directory().status().phase == Directory::Phase::Ready && list->findChildren<QFrame*>("HomeRoomRow").size()==1; });
    list->findChild<QPushButton*>("HomeTinyButton")->click();
    Wait([&] { return !viewer.activeSession() && viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    viewer.findChild<QLineEdit*>("joinPassword")->setText("wrong-password");
    viewer.findChild<QPushButton*>("joinWithPassword")->click();
    Wait([&] { return !viewer.activeSession() && viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    viewer.findChild<QPushButton*>("cancelRoomPassword")->click();
    Wait([&] { QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);return !viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    Wait([&] { return !viewer.activeSession() && viewer.isVisible() && viewer.directory().status().phase == Directory::Phase::Ready; });
    Check(viewerStack->count() == 1 && viewerStack->currentWidget() == &viewer && !viewerApp.keepingScreenAwake());
    viewerApp.window().findChild<QPushButton*>("TitleProfile")->click();
    auto* profileDialog = viewerApp.window().findChild<QWidget*>("ProfilePreferences");
    Check(profileDialog);
    profileDialog->findChild<QLineEdit*>("profileNickname")->setText(QString(33, 'x'));
    // The edit enforces the persisted profile's 32-character limit.
    Check(profileDialog->findChild<QLineEdit*>("profileNickname")->text().size() == 32);
    profileDialog->findChild<QLineEdit*>("profileNickname")->setText(" Browser viewer ");
    auto* initialVolume = profileDialog->findChild<QSpinBox*>("profileVolume");
    initialVolume->setValue(76);
    Check(RoomProfile(viewerFile).playback().volume == 76);
    initialVolume->setValue(100);
    auto* initialMute = profileDialog->findChild<QCheckBox*>("profileMuted");
    initialMute->setChecked(true); Check(RoomProfile(viewerFile).playback().muted);
    initialMute->setChecked(false);
    auto* automatic = profileDialog->findChild<QCheckBox*>("automaticUpdates");
    Check(automatic && automatic->isVisible() && automatic->isChecked());
    automatic->click();
    Check(!RoomProfile(viewerFile).automaticUpdates());
    auto* initialDecoder = profileDialog->findChild<QComboBox*>("profileDecoder");
    initialDecoder->setCurrentIndex(1); Check(RoomProfile(viewerFile).decoder() == "software");
    profileDialog->findChild<QPushButton*>("preferencesBack")->click();
    Check(viewer.profileName() == "Browser viewer");
    viewer.findChild<QLineEdit*>("joinRoomId")->setText(roomLink);
    viewer.findChild<QPushButton*>("joinV2Room")->click();
    Wait([&] { return !viewer.activeSession() && viewer.findChild<QDialog*>("RoomPasswordDialog"); });
    viewer.findChild<QLineEdit*>("joinPassword")->setText("browser-test-secret");
    viewer.findChild<QPushButton*>("joinWithPassword")->click(); Check(viewer.activeSession());
    Check(softwareDecoderSelected && RoomProfile(viewerFile).decoder() == "software");
    unsigned frames = 0; auto present = viewer.activeSession()->session().frameReady;
    viewer.activeSession()->session().frameReady = [&](auto frame) { ++frames; present(std::move(frame)); };
    Wait([&] { return frames >= 10 && !viewer.directory().running() && audit.status().rooms.size() == 1 && audit.status().rooms[0].viewers == 1; });
    Check(host.directory().connectionAttempts() == hostAttempts); // Hidden browser never reopens.
    Check(viewer.findChild<QLineEdit*>("roomPassword")->text().isEmpty());
    Check(RoomProfile(viewerFile).nickname() == "Browser viewer");
    { QSettings saved(hostFile, QSettings::IniFormat); Check(saved.allKeys() == QStringList{"nickname"}); }
    { QSettings saved(viewerFile, QSettings::IniFormat); Check(saved.allKeys() == QStringList{"decoder/v1", "nickname", "playback/v1", "updates/automatic"}); }
    auto* hostWindow = host.activeSession(); auto* viewerWindow = viewer.activeSession();
    for(auto* browser:{&host,&viewer}) {
        browser->OpenPreferences(false);
        auto* editor=browser->window()->findChild<QLineEdit*>("profileNickname");Check(editor);
        const auto newName=browser==&host?QString("Renamed host"):QString("Renamed viewer");
        editor->setText("Typing");editor->setText(newName);
        const auto peer=browser->activeSession()->session().status().peerId;
        Wait([&]{for(const auto& member:(browser==&host?viewerWindow:hostWindow)->session().status().members)if(member.peerId==peer&&member.nickname==newName.toStdString())return true;return false;});
        Wait([&]{return !browser->activeSession()->session().roomUpdatePending()&&browser->activeSession()->findChild<QPushButton*>("updateNickname")->isEnabled();});
        browser->window()->findChild<QPushButton*>("preferencesBack")->click();QCoreApplication::processEvents();
        Check(browser->activeSession()->session().status().peerId==peer);
    }
    // Status refreshes during a live room must not steal navigation from chrome.
    for(const char* button:{"TitleProfile","TitleSettings"}) {
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        viewerApp.window().findChild<QPushButton*>(button)->click();
        auto* preferences=viewerApp.window().findChild<QWidget*>("ProfilePreferences");
        auto* stack=viewerApp.window().findChild<QStackedWidget*>("AppPageStack");
        Check(preferences && stack->currentWidget()==preferences);
        const auto before=frames;
        Wait([&]{return frames>before+10;});
        Check(stack->currentWidget()==preferences && preferences->isVisible());
        Check(preferences->findChild<QStackedWidget*>("PreferencePages")->currentIndex()==0);
        Check(preferences->findChild<QLineEdit*>("profileNickname")->isVisible());
        preferences->findChild<QPushButton*>("preferencesBack")->click();
        Check(stack->currentWidget()==viewerWindow && viewerWindow->isVisible());
    }
    const auto streamRevision = hostWindow->session().status().stream.requestedRevision;
    hostWindow->findChild<QSpinBox*>("streamWidth")->setValue(1280);
    hostWindow->findChild<QSpinBox*>("streamHeight")->setValue(720);
    hostWindow->findChild<QComboBox*>("streamResolutionMode")->setCurrentIndex(int(ResolutionMode::Fixed));
    hostWindow->findChild<QComboBox*>("streamFpsMode")->setCurrentIndex(int(SettingMode::Manual));
    hostWindow->findChild<QComboBox*>("streamBitrateMode")->setCurrentIndex(int(SettingMode::Manual));
    hostWindow->findChild<QSpinBox*>("streamFps")->setValue(120);
    hostWindow->findChild<QSpinBox*>("streamBitrate")->setValue(9000000);
    for (int preset : {1, 0, 1}) {
        hostWindow->findChild<QComboBox*>("streamPreset")->setCurrentIndex(preset);
        Check(hostWindow->findChild<QSpinBox*>("streamWidth")->value() == 1280 &&
            hostWindow->findChild<QSpinBox*>("streamHeight")->value() == 720 &&
            hostWindow->findChild<QSpinBox*>("streamFps")->value() == 120 &&
            hostWindow->findChild<QSpinBox*>("streamBitrate")->value() == 9000000);
    }
    hostWindow->findChild<QCheckBox*>("uploadBudgetEnabled")->setChecked(true);
    hostWindow->findChild<QSpinBox*>("uploadBudget")->setValue(8000000);
    Check(!hostWindow->findChild<QPushButton*>("saveSessionDefaults"));
    viewerWindow->findChild<QSpinBox*>("playbackVolume")->setValue(37);
    viewerWindow->findChild<QCheckBox*>("playbackMuted")->setChecked(true);
    Check(!viewerWindow->findChild<QPushButton*>("saveSessionDefaults"));
    viewerWindow->findChild<QCheckBox*>("playbackMuted")->clicked(true);
    Wait([&]{return RoomProfile(viewerFile).playback().volume == 37 && RoomProfile(viewerFile).playback().muted;});
    Wait([&] { return hostWindow->session().status().members.size() == 2 && viewerWindow->findChild<QPushButton*>("updateNickname")->isEnabled(); });
    const auto staleRevision = hostWindow->session().status().revision;
    // Hold a host edit while another authenticated member advances the revision.
    hostWindow->findChild<QLineEdit*>("liveRoomName")->setText("Preserved draft");
    viewerWindow->findChild<QLineEdit*>("liveNickname")->setText(" New viewer ");
    viewerWindow->findChild<QPushButton*>("updateNickname")->click();
    Wait([&] {
        const auto state = hostWindow->session().status();
        return state.revision > staleRevision && state.members.size() == 2 && state.members[1].nickname == "New viewer" && !viewerWindow->session().roomUpdatePending();
    });
    Check(RoomProfile(viewerFile).nickname() == "Renamed viewer"); // Session-only customization.
    hostWindow->findChild<QPushButton*>("updateRoomPolicy")->click();
    Wait([&] { return hostWindow->findChild<QLabel*>("roomUpdateState")->text().contains("changed while"); });
    Check(hostWindow->session().status().policy.name == "<b>Plain room</b>");
    Check(hostWindow->findChild<QLineEdit*>("liveRoomName")->text() == "Preserved draft");
    hostWindow->findChild<QPushButton*>("reloadRoomValues")->click();
    Wait([&] { return hostWindow->findChild<QLineEdit*>("liveRoomName")->text() == "<b>Plain room</b>"; });
    hostWindow->findChild<QLineEdit*>("liveRoomName")->setText(" Renamed room ");
    hostWindow->findChild<QSpinBox*>("liveViewerLimit")->setValue(1);
    hostWindow->findChild<QPushButton*>("updateRoomPolicy")->click();
    Wait([&] { return audit.status().rooms.size() == 1 && audit.status().rooms[0].name == "Renamed room" &&
        audit.status().rooms[0].status == "full" && viewerWindow->session().status().policy.viewerLimit == 1 &&
        hostWindow->findChild<QLineEdit*>("liveRoomName")->text() == "Renamed room"; });
    hostWindow->findChild<QCheckBox*>("livePublicRoom")->setChecked(false);
    hostWindow->findChild<QPushButton*>("updateRoomPolicy")->click();
    Wait([&] { return audit.status().rooms.empty() && !viewerWindow->session().status().policy.publicRoom && !hostWindow->session().roomUpdatePending(); });
    const auto frameCount = frames;
    Wait([&] { return frames >= frameCount + 10; }); // Mutations preserve the media session.
    RoomUpdateError mutationError = RoomUpdateError::None;
    viewerWindow->session().roomUpdated = [&](const auto& result) { mutationError = result.error; };
    viewerWindow->session().updatePolicy({"Unauthorized", true, 4}, viewerWindow->session().status().revision);
    Wait([&] { return !viewerWindow->session().roomUpdatePending(); }); Check(mutationError == RoomUpdateError::Forbidden);
    viewerWindow->session().updateNickname(std::string(33, 'x'), viewerWindow->session().status().revision);
    Wait([&] { return !viewerWindow->session().roomUpdatePending(); }); Check(mutationError == RoomUpdateError::Invalid);
    host.activeSession()->close();
    Wait([&] { return !host.activeSession() && host.isVisible() && audit.status().rooms.empty() &&
        !viewer.activeSession(); });
    Wait([&] { return !viewer.activeSession() && viewer.directory().status().phase == Directory::Phase::Ready; });
    // New room and viewer sessions consume saved defaults, including actual
    // runtime settings. Passwords/source handles/device identifiers stay absent.
    host.findChild<QPushButton*>("createV2Room")->click();
    Wait([&] { return host.activeSession() && host.activeSession()->session().status().phase == RoomPhase::Active; });
    Check(host.activeSession()->findChild<QSpinBox*>("streamWidth")->value() == RoomProfile(hostFile).streamPreferences().width);
    Check(host.activeSession()->session().status().stream.preferences.width == RoomProfile(hostFile).streamPreferences().width);
    viewer.findChild<QLineEdit*>("joinRoomId")->setText(QString::fromStdString(host.activeSession()->session().status().roomId));
    viewer.findChild<QPushButton*>("joinV2Room")->click();
    Wait([&] { return viewer.activeSession() && viewer.activeSession()->session().status().activePeers == 1; });
    Check(viewer.activeSession()->findChild<QSpinBox*>("playbackVolume")->value() == 37);
    Check(viewer.activeSession()->findChild<QCheckBox*>("playbackMuted")->isChecked());
    Check(viewer.activeSession()->session().status().playback.selected.volume == 37);
    Check(viewer.activeSession()->session().status().playback.selected.muted);
    for (const auto& path : {hostFile, viewerFile}) {
        QSettings saved(path, QSettings::IniFormat);
        for (const auto& key : saved.allKeys()) Check(key == "nickname" || key == "stream/v1" || key == "playback/v1" ||
            key == "decoder/v1" || (path == viewerFile && key == "updates/automatic"));
    }
    for(auto* toast:viewer.window()->findChildren<QWidget*>("Toast"))toast->close();
    viewer.activeSession()->close();
    Wait([&]{return !viewer.activeSession() && viewer.directory().status().phase==Directory::Phase::Ready;});
    Check(host.activeSession() && host.activeSession()->session().status().phase==RoomPhase::Active);
    for(auto* toast:viewer.window()->findChildren<QWidget*>("Toast"))Check(!toast->isVisible());
    host.activeSession()->close();
    Wait([&] { return !host.activeSession() && !viewer.activeSession() && viewer.directory().status().phase == Directory::Phase::Ready; });
    // Rapid visibility changes during an outstanding stop reopen just one current subscription.
    viewer.hide(); viewer.show(); viewer.hide(); viewer.show();
    Wait([&] { return viewer.directory().status().phase == Directory::Phase::Ready; });
    const auto attempts = viewer.directory().connectionAttempts();
    Check(viewer.directory().Start(origin));
    QTimer idle; bool idleDone = false; idle.setSingleShot(true); QObject::connect(&idle, &QTimer::timeout, [&] { idleDone = true; }); idle.start(150);
    Wait([&] { return idleDone; }); Check(viewer.directory().connectionAttempts() == attempts);
    // Close the real shell during a live session, including repeated close clicks.
    host.findChild<QPushButton*>("createV2Room")->click();
    Wait([&] { return host.activeSession() && host.activeSession()->session().status().phase == RoomPhase::Active; });
    unsigned hostClosed = 0, viewerClosed = 0;
    hostApp.closed = [&] { ++hostClosed; }; viewerApp.closed = [&] { ++viewerClosed; };
    Check(!hostApp.window().close()); Check(!hostApp.window().close());
    Check(hostApp.window().isVisible());
    viewerApp.window().close(); audit.Stop();
    Wait([&] { return hostClosed == 1 && viewerClosed == 1 && !host.directory().running() && !viewer.directory().running() && !audit.running(); });
    Check(!host.activeSession() && !hostApp.window().isVisible() && !viewerApp.window().isVisible());
    Check(!hostApp.keepingScreenAwake() && !viewerApp.keepingScreenAwake());
    Check(hostStack->count() == 1 && viewerStack->count() == 1);
    // Production facade rejects plaintext without opening a connection.
    Directory secure; Check(!secure.Start(origin)); Check(secure.connectionAttempts() == 0 && secure.status().phase == Directory::Phase::Failed);
    // Cancellation before the first network event must drain through the same
    // shell path, without briefly reopening the directory or orphaning a page.
    {
        RoomApplication pending(origin, Factory(audio), true, profiles.filePath("pending.ini"), false);
        unsigned closed = 0; pending.closed = [&] { ++closed; };
        pending.show(); pending.window().close(); pending.window().close();
        Wait([&] { return closed == 1 && !pending.browser()->directory().running(); });
        Check(pending.finished() && !pending.window().isVisible() && !pending.keepingScreenAwake());
    }
    {
        RoomSessionConfig config; config.room.origin = origin.toString().toStdString();
        config.room.host = true; config.room.nickname = "Cancelled host"; config.room.name = "Cancelled room";
        RoomApplication pending(config, Factory(audio), true);
        unsigned closed = 0; pending.closed = [&] { ++closed; };
        pending.show(); pending.window().close(); pending.window().close();
        Wait([&] { return closed == 1 && !pending.session()->session().running(); });
        Check(pending.finished() && !pending.window().isVisible() && !pending.keepingScreenAwake());
    }
}
void SourcePickerSearchScenario() {
    QWidget owner;owner.setStyleSheet(uiStyleSheet());owner.resize(1000,820);
    auto* layout=new QVBoxLayout(&owner);auto* opener=new QPushButton("Choose source");layout->addWidget(opener);
    owner.show();owner.activateWindow();opener->setFocus();Wait([&]{return opener->hasFocus();});
    for(const bool window:{false,true}) {
        CaptureSelection current;current.kind=window?CaptureKind::Window:CaptureKind::Display;
        current.window=window?42:0;current.fps=30;
        SourcePickerDialog picker(current,false,&owner);
        unsigned selections=0;CaptureSelection selected;
        picker.chosen=[&](const auto& value){++selections;selected=value;};picker.open();
        auto* search=picker.findChild<QLineEdit*>("sourceSearch");
        auto* cards=picker.findChild<QListWidget*>("SourceCards");
        auto* share=picker.findChild<QPushButton*>("confirmSourceSelection");
        Check(search && search->hasFocus() && cards->count()==1);
        auto* original=cards->item(0);
        // Synthetic titles reuse the real diagnostic selection; no desktop enumeration.
        auto* editor=new QListWidgetItem(*original);editor->setText("Editor — Project Atlas");cards->addItem(editor);
        auto* notes=new QListWidgetItem(*original);notes->setText("Editor — Notes");cards->addItem(notes);
        auto* browser=new QListWidgetItem(*original);browser->setText("Browser — Team call");cards->addItem(browser);
        auto* terminal=new QListWidgetItem(*original);terminal->setText("Terminal — Build");cards->addItem(terminal);
        auto* meeting=new QListWidgetItem(*original);meeting->setText("Meeting — Planning");cards->addItem(meeting);
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            owner.resize(size);QCoreApplication::processEvents();const bool three=size.width()>=1000;
            Wait([&]{
                const auto first=cards->visualItemRect(original),third=cards->visualItemRect(notes);
                return !first.isEmpty() && !third.isEmpty() && ((first.top()==third.top())==three);
            });
            const auto first=cards->visualItemRect(original),second=cards->visualItemRect(editor);
            Check(first.top()==second.top() && first.right()<second.left() && cards->currentItem()==original);
            if(three) {
                Check(cards->visualItemRect(browser).top()>first.top());
                Check(cards->viewport()->rect().contains(cards->visualItemRect(meeting)));
            }
            const auto grid=cards->gridSize();
            for(int frame=0;frame<10;++frame){QCoreApplication::processEvents();Check(cards->gridSize()==grid);}
            if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
                QDir().mkpath(output);Check(picker.grab().save(QDir(output).filePath(QString("source-grid-%1-%2.png").arg(window?"window":"display").arg(size.width()))));
            }
        }
        search->setText("  eDiToR  ");
        Check(original->isHidden() && browser->isHidden() && !editor->isHidden() && !notes->isHidden());
        Check(cards->currentItem()==editor && share->isEnabled() && search->hasFocus());
        cards->setCurrentItem(notes);search->setText("editor");Check(cards->currentItem()==notes);
        // Thumbnail updates must not clear filtering, selection or keyboard focus.
        editor->setIcon(uiIcon("window"));Check(cards->currentItem()==notes && search->hasFocus());
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                owner.resize(size);QCoreApplication::processEvents();
                Check(picker.grab().save(QDir(output).filePath(QString("source-search-matches-%1-%2.png").arg(window?"window":"display").arg(size.width()))));
            }
        }
        search->setText("not an open source");
        Check(!share->isEnabled() && !cards->currentItem() && picker.selectedName().isEmpty());
        Check(cards->accessibleDescription()==(window?"No matching windows":"No matching displays"));
        share->click();Check(selections==0 && picker.isVisible());
        QKeyEvent enterEmpty(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(search,&enterEmpty);
        Check(selections==0 && picker.isVisible() && search->hasFocus());
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
            Check(picker.grab().save(QDir(output).filePath(QString("source-search-empty-%1.png").arg(window?"window":"display"))));
        auto* clear=picker.findChild<QAction*>("clearSourceSearch");Check(clear && clear->isVisible());clear->trigger();
        Check(search->text().isEmpty() && !clear->isVisible() && search->hasFocus());
        Check(!original->isHidden() && !browser->isHidden() && share->isEnabled());
        search->setText(window?"current":"default");
        const auto query=search->text();
        picker.findChild<QPushButton*>("refreshShareSources")->click();
        Check(search->text()==query && cards->count()==1 && share->isEnabled());
        picker.findChild<QButtonGroup*>("SourceKinds")->button(window?0:1)->click();
        Check(search->text()==query && !share->isEnabled() && cards->accessibleDescription().startsWith("No available"));
        picker.findChild<QButtonGroup*>("SourceKinds")->button(window?1:0)->click();
        Check(search->text()==query && share->isEnabled());
        QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(search,&enter);
        Check(cards->hasFocus() && picker.isVisible() && selections==0);
        share->click();Check(selections==1 && !picker.isVisible());
        Check(selected.kind==current.kind && selected.window==current.window && selected.display==current.display && selected.fps==30);
        Check(opener->hasFocus());
    }
    owner.close();
}
void SourcePickerWheelScenario() {
    QWidget owner;
    owner.setStyleSheet(uiStyleSheet());
    owner.resize(1000,820);
    owner.show();
    CaptureSelection current;
    current.kind=CaptureKind::Window;
    current.window=42;
    SourcePickerDialog picker(current,false,&owner);
    picker.open();
    auto* cards=picker.findChild<QListWidget*>("SourceCards");
    auto* selected=cards->currentItem();
    Check(selected);
    for(int index=1;index<=30;++index) {
        auto* item=new QListWidgetItem(*selected);
        item->setText(QString("Window %1").arg(index));
        cards->addItem(item);
    }

    auto* bar=cards->verticalScrollBar();
    auto* viewport=cards->viewport();
    const auto wheel=[viewport](QPoint pixels,QPoint angle) {
        const auto point=viewport->rect().center();
        QWheelEvent event(point,viewport->mapToGlobal(point),pixels,angle,
            Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
        QApplication::sendEvent(viewport,&event);
    };
    const int previousLines=QApplication::wheelScrollLines();
    QApplication::setWheelScrollLines(3);
    for(const QSize size:{QSize(1000,820),QSize(740,600)}) {
        owner.resize(size);
        QCoreApplication::processEvents();
        Wait([&]{return bar->maximum()>viewport->height();});
        bar->setValue(bar->minimum());
        const int start=cards->visualItemRect(selected).top();
        wheel({},QPoint(0,-120));
        const int distance=start-cards->visualItemRect(selected).top();
        Check(distance>0 && distance<cards->gridSize().height());
        wheel(QPoint(0,-12),QPoint(0,-120));
        Check(start-cards->visualItemRect(selected).top()==distance+12);
        wheel(QPoint(0,7),{});
        Check(start-cards->visualItemRect(selected).top()==distance+5);
        Check(cards->currentItem()==selected);
    }
    QApplication::setWheelScrollLines(previousLines);
}
void CapturePreviewOwnership() {
    // The exact-size path used to queue a QImage backed by freed frame pixels.
    for (const QSize size : {QSize(320,180),QSize(640,360),QSize(800,450)}) {
        screenshare::CapturedFrame frame;frame.width=size.width();frame.height=size.height();frame.rowPitch=frame.width*4;
        frame.pixels.assign(size_t(frame.rowPitch)*frame.height,std::byte{0x55});
        auto image=CapturePreviewImage(frame,{640,360});
        const auto expected=image.pixel(0,0);
        std::fill(frame.pixels.begin(),frame.pixels.end(),std::byte{0x22});
        Check(image.pixel(0,0)==expected);
        frame.pixels.clear();frame.pixels.shrink_to_fit();
        Check(image.copy().pixel(0,0)==expected);
    }
}
void HostPreviewQuality() {
    HostPreviewCaptureSize requested;
    requested.Update({900,600},2);Check(requested.Size()==QSize(1800,1200));
    requested.Update({600,400},1);Check(requested.Size()==QSize(600,400));
    requested.Update({4000,2500},2);Check(requested.Size()==QSize(2560,1440));
    // A one-device-pixel pattern must survive presentation at both normal and
    // high DPI. Scaling through logical pixels first destroys the 2x pattern.
    for(const int scale:{1,2}) {
        QImage source(600*scale,300*scale,QImage::Format_RGB32);source.fill(QColor("#15251f"));
        for(int y=0;y<16*scale;++y)for(int x=0;x<source.width();++x)
            source.setPixelColor(x,y,x%2?Qt::white:Qt::black);
        {
            QPainter text(&source);text.scale(scale,scale);text.setPen(Qt::white);
            QFont font("Segoe UI",14);text.setFont(font);
            text.drawText(QRect(24,40,550,220),Qt::AlignLeft|Qt::TextWordWrap,
                "Host preview\nReadable source text at the displayed resolution.\nFine detail should survive high-DPI presentation.");
        }
        SourcePreviewLabel label;
        label.resize(600, 300);
        {
            screenshare::CapturedFrame frame;
            frame.width = source.width(); frame.height = source.height();
            frame.rowPitch = frame.width * 4 + 16;
            frame.pixels.resize(size_t(frame.rowPitch) * frame.height);
            for (int y = 0; y < frame.height; ++y) {
                const auto* row = reinterpret_cast<const std::byte*>(source.constScanLine(y));
                std::copy_n(row, frame.width * 4, frame.pixels.data() + size_t(frame.rowPitch) * y);
            }
            const auto* readback = reinterpret_cast<const uchar*>(frame.pixels.data());
            auto image = TakeHostPreviewImage(std::move(frame));
            Check(image.constBits() == readback && image.bytesPerLine() == frame.rowPitch);
            Check(QMetaObject::invokeMethod(&label, [&label, image = std::move(image)]() mutable {
                label.setPixmap(QPixmap::fromImage(std::move(image)));
            }, Qt::QueuedConnection));
        }
        QCoreApplication::sendPostedEvents(&label, QEvent::MetaCall);
        Check(label.pixmap().toImage().convertToFormat(QImage::Format_RGB32) == source);
        QImage rendered(source.size(),QImage::Format_RGB32);rendered.setDevicePixelRatio(scale);rendered.fill(Qt::red);
        label.render(&rendered);
        for(int x=32;x<64;++x)Check(rendered.pixelColor(x,8)==source.pixelColor(x,8));
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);Check(rendered.save(QDir(output).filePath(QString("host-preview-%1x.png").arg(scale))));
        }
    }
}
QJsonArray SourceSwitchScenario(const std::string& origin) {
    QJsonArray steadySamples;
    RoomSessionConfig config; config.room.origin = origin; config.room.host = true;
    config.room.nickname = "Source host"; config.room.name = "Source switch";
    // Both media fixtures publish input mappings. Record the final driver calls.
    auto target=std::make_shared<screenshare::input::DesktopTargetState>();
    auto desktop=std::make_shared<DesktopInputEvidence>();
    auto pad=std::make_shared<RecordingGamepadSink>();
    config.media.inputTarget=target;
    config.media.inputSink=std::make_shared<screenshare::input::DesktopSink>(target,pad,
        [desktop](auto,uint8_t){return std::make_unique<RecordingDesktopDevice>(desktop);});
    config.media.audio.source = screenshare::AudioCaptureSource::SystemOutput;
    config.media.preferences.resolution = ResolutionMode::Native;
    auto hostAudio = std::make_shared<proof::AudioEvidence>(); hostAudio->captureUnavailable = true;
    auto closedSource=std::make_shared<std::atomic_bool>(false);
    auto minimizedSource=std::make_shared<std::atomic_bool>(false);
    auto failedSource=std::make_shared<std::atomic_bool>(false);
    RoomApplication hostApp(config, Factory(hostAudio,QSize(320,180),closedSource,minimizedSource,failedSource), true); hostApp.show();
    auto& host = *hostApp.session();
    try { Wait([&] { return host.session().status().phase == RoomPhase::Active; }); }
    catch (...) {
        const auto status=host.session().status();
        std::cerr<<"Source test startup: phase="<<int(status.phase)<<" error="<<int(status.error)<<'\n';
        if(status.sessionEvents.records)for(const auto& event:*status.sessionEvents.records) {
            for(const auto& [key,value]:event.labels)std::cerr<<key<<'='<<value<<' ';
            for(const auto& [key,value]:event.numbers)std::cerr<<key<<'='<<value<<' ';
            std::cerr<<'\n';
        }
        throw;
    }
    config.room.host = false; config.room.roomId = host.session().status().roomId;
    config.media.inputSink.reset();config.media.inputTarget.reset();
    auto audio = std::make_shared<proof::AudioEvidence>();
    RoomApplication viewerApp(config, Factory(audio), true,InputProofPresentation()); viewerApp.show();
    auto& viewer = *viewerApp.session();
    unsigned frames = 0, lastWidth = 0; auto present = viewer.session().frameReady;
    viewer.session().frameReady = [&](auto frame) { ++frames; lastWidth = frame.width; present(std::move(frame)); };
    Wait([&] { return frames >= 10 && host.findChild<QPushButton*>("switchCaptureSource")->isEnabled(); });
    Wait([&] { return host.session().status().audio.health.state == AudioEndpointState::Failed &&
        host.findChild<QLabel*>("audioHealth")->text().contains("Audio capture failed"); });
    const auto silentFrames = frames;
    Wait([&] { return frames >= silentFrames + 10 && audio->quietStreak >= 10; });
    Wait([&] { return hostAudio->captureStarts >= 2; });
    Check(audio->audibleBlocks == 0 && host.session().status().audio.revision == 1 &&
        host.findChild<QLabel*>("audioHealth")->text().contains("Retrying automatically"));
    hostAudio->captureUnavailable = false;
    auto* retryCaptureAudio = host.findChild<QPushButton*>("switchAudioSource");
    Check(retryCaptureAudio->text() == "Retry");
    Wait([&] { return host.session().status().audio.health.state == AudioEndpointState::Running && audio->audibleBlocks >= 10; });
    Check(host.session().status().audio.health.failures == 1 && host.session().status().audio.revision == 1 &&
        host.session().status().audio.selected.kind == AudioKind::System && host.session().status().audio.selected.deviceId.empty());
    const auto roomBefore = host.session().status(); const auto widthBefore = lastWidth;
    auto* choices = host.findChild<QComboBox*>("liveCaptureSource");
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    proof::TestWindow replacement; replacement.Resize();
    choices->addItem("Replacement proof window", QVariantMap{{"window", QVariant::fromValue<qulonglong>(reinterpret_cast<uint64_t>(replacement.handle()))}});
#else
    choices->addItem("Replacement synthetic display", QVariantMap{{"display", 1}});
#endif
    choices->setCurrentIndex(choices->count() - 1);
    host.findChild<QPushButton*>("switchCaptureSource")->click();
    try { Wait([&] { return !host.session().capturePending() && host.session().status().capture.revision == roomBefore.capture.revision + 1 && lastWidth != widthBefore; }); }
    catch (...) {
        const auto status = host.session().status();
        std::cerr << "Switch revision " << status.capture.revision << " before " << roomBefore.capture.revision << " widths " << widthBefore << "/" << lastWidth
            << " phase " << int(status.phase) << " pending " << host.session().capturePending() << " frames " << frames
            << " message " << host.findChild<QLabel*>("captureState")->text().toStdString() << '\n'; throw;
    }
    Check(host.session().status().roomId == roomBefore.roomId && host.session().status().peerId == roomBefore.peerId && host.session().status().activePeers == 1 &&
        host.session().status().revision == roomBefore.revision && host.session().status().stream.requestedRevision == roomBefore.stream.requestedRevision);
    const auto changedRevision = host.session().status().capture.revision;
    CaptureUpdateError error = CaptureUpdateError::None;
    auto notify = host.session().captureUpdated;
    host.session().captureUpdated = [&](const auto& result) { error = result.error; notify(result); };
    host.session().switchCapture({CaptureKind::Window, 0, 1, 30});
    Wait([&] { return !host.session().capturePending(); });
    Check(error == CaptureUpdateError::Failed && host.session().status().capture.revision == changedRevision);
    const auto beforeFrames = frames; const auto beforeAudio = audio->audibleBlocks.load();
    Wait([&] { return frames >= beforeFrames + 10 && audio->audibleBlocks > beforeAudio; });
    viewer.session().captureUpdated = [&](const auto& result) { error = result.error; };
    viewer.session().switchCapture({CaptureKind::Display, 0, 0, 30});
    Wait([&] { return !viewer.session().capturePending(); }); Check(error == CaptureUpdateError::Unsupported);
    // Switch the actual host widgets to production device-free silence. Verify
    // decoded Opus becomes silent, then resumes, without rebuilding the room/video.
    const auto audioRevision = host.session().status().audio.revision;
    auto* audioKind = host.findChild<QComboBox*>("liveAudioKind");
    auto* switchAudio = host.findChild<QPushButton*>("switchAudioSource");
    Wait([&] { return switchAudio->isEnabled(); }); audioKind->setCurrentIndex(3);
    Check(!host.findChild<QComboBox*>("liveAudioDevice")->isEnabled() &&
        !host.findChild<QSpinBox*>("liveAudioProcess")->isEnabled() &&
        !host.findChild<QPushButton*>("refreshAudioDevices")->isEnabled());
    switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.revision == audioRevision + 1; });
    Check(host.session().status().audio.selected.kind == AudioKind::None &&
        host.findChild<QLabel*>("audioState")->text() == "No audio is being shared.");
    const auto settle = std::chrono::steady_clock::now() + 3s;
    Wait([&] { Check(std::chrono::steady_clock::now() < settle); return audio->quietStreak >= 30; });
    const auto quiet = audio->audibleBlocks.load(); const auto videoBefore = frames;
    const auto quietUntil = std::chrono::steady_clock::now() + 300ms;
    Wait([&] { return std::chrono::steady_clock::now() >= quietUntil; });
    Check(audio->audibleBlocks == quiet && frames > videoBefore);
    auto* devices = host.findChild<QComboBox*>("liveAudioDevice");
    audioKind->setCurrentIndex(0); devices->addItem("Injected missing device", "invalid"); devices->setCurrentIndex(devices->count() - 1);
    Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending(); });
    Check(host.session().status().audio.revision == audioRevision + 1 && host.findChild<QLabel*>("audioState")->text().contains("previous source"));
    devices->setCurrentIndex(0); Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.revision == audioRevision + 2 && audio->audibleBlocks >= quiet + 10; });
    Check(!host.session().status().audio.microphoneProcessing);
    audioKind->setCurrentIndex(1); Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.microphoneProcessing &&
        host.findChild<QLabel*>("audioHealth")->text().contains("noise suppression") && audio->quietStreak >= 20; });
    const auto microphoneRevision = host.session().status().audio.revision;
    hostAudio->captureUnavailable = true;
    Wait([&] { return host.session().status().audio.health.state == AudioEndpointState::Failed; });
    const auto microphoneFailureFrames = frames;
    Wait([&] { return frames > microphoneFailureFrames + 10; });
    hostAudio->captureUnavailable = false;
    Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.revision == microphoneRevision + 1 &&
        host.session().status().audio.health.state == AudioEndpointState::Running; });
    Check(host.session().status().audio.microphoneProcessing);
    // Process audio must bypass the just-retired microphone processor too.
    audioKind->setCurrentIndex(2); host.findChild<QSpinBox*>("liveAudioProcess")->setValue(1);
    const auto beforeProcessAudio = audio->audibleBlocks.load();
    Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.selected.kind == AudioKind::Process &&
        !host.session().status().audio.microphoneProcessing && audio->audibleBlocks > beforeProcessAudio + 10; });
    audioKind->setCurrentIndex(0); Wait([&] { return switchAudio->isEnabled(); }); switchAudio->click();
    Wait([&] { return !host.session().audioPending() && host.session().status().audio.selected.kind == AudioKind::System; });
    const auto afterAudio = host.session().status();
    Check(afterAudio.roomId == roomBefore.roomId && afterAudio.peerId == roomBefore.peerId && afterAudio.revision == roomBefore.revision &&
        afterAudio.stream.requestedRevision == roomBefore.stream.requestedRevision && afterAudio.activePeers == 1);
    viewer.session().audioUpdated = [&](const auto& result) { error = result.error; };
    viewer.session().switchAudio({}); Wait([&] { return !viewer.session().audioPending(); }); Check(error == AudioUpdateError::Unsupported);
    const auto viewerBefore = viewer.session().status();
    auto* applyPlayback = viewer.findChild<QPushButton*>("applyPlayback");
    auto* mute = viewer.findChild<QCheckBox*>("playbackMuted");
    auto* volume = viewer.findChild<QSpinBox*>("playbackVolume");
    auto* output = viewer.findChild<QComboBox*>("playbackDevice");
    Wait([&] { return applyPlayback->isEnabled(); }); mute->setChecked(true); applyPlayback->click();
    Wait([&] { return !viewer.session().playbackPending() && audio->quietStreak >= 10; });
    Check(viewer.session().status().playback.selected.muted);
    const auto quietPlayback = audio->audibleBlocks.load(); const auto framesBeforePlayback = frames;
    Wait([&] { return frames >= framesBeforePlayback + 10; }); Check(audio->audibleBlocks == quietPlayback);
    output->addItem("Replacement synthetic output", "replacement"); output->setCurrentIndex(output->count() - 1);
    mute->setChecked(false); volume->setValue(50); Wait([&] { return applyPlayback->isEnabled(); }); applyPlayback->click();
    Wait([&] { return !viewer.session().playbackPending() && audio->audibleBlocks > quietPlayback + 10; });
    Check(viewer.session().status().playback.selected.volume == 50 && viewer.session().status().playback.selected.deviceId == L"replacement");
    const auto playbackRevision = viewer.session().status().playback.revision;
    output->addItem("Missing output", "invalid"); output->setCurrentIndex(output->count() - 1);
    Wait([&] { return applyPlayback->isEnabled(); }); applyPlayback->click();
    Wait([&] { return !viewer.session().playbackPending(); });
    Check(viewer.session().status().playback.revision == playbackRevision && viewer.findChild<QLabel*>("playbackState")->text().contains("Previous settings"));
    output->setCurrentIndex(output->findData("replacement"));
    audio->outputUnavailable = true;
    Wait([&] { return viewer.session().status().playback.health.state == AudioEndpointState::Failed &&
        viewer.findChild<QLabel*>("playbackHealth")->text().contains("Audio output failed"); });
    const auto failureFrames = frames; const auto startsBeforeRetry = audio->outputStarts.load();
    Wait([&] { return frames >= failureFrames + 10; });
    Check(viewer.session().status().playback.revision == playbackRevision &&
        viewer.findChild<QLabel*>("playbackHealth")->text().contains("Retrying automatically"));
    {
        viewer.findChild<QPushButton*>("openSessionSettings")->click();
        const auto settled=std::chrono::steady_clock::now()+250ms;Wait([&]{return std::chrono::steady_clock::now()>=settled;});
        Check(viewer.findChild<QLabel*>("playbackHealth")->isVisible());
        for(auto* field:{static_cast<QWidget*>(output),static_cast<QWidget*>(volume),static_cast<QWidget*>(mute),static_cast<QWidget*>(applyPlayback)}) {
            Check(field->isVisible() && field->height()>=field->sizeHint().height());
            Check(field->parentWidget()->rect().contains(field->geometry()));
            if(field!=applyPlayback)Check(!field->geometry().intersects(applyPlayback->geometry()));
        }
        if(const auto previews=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!previews.isEmpty()) {
            QDir().mkpath(previews);Check(viewer.grab().save(QDir(previews).filePath("viewer-output-retrying.png")));
        }
    }
    audio->outputUnavailable = false; const auto recoveredAudio = audio->audibleBlocks.load();
    // No Retry click or room restart: the selected output must recover itself.
    Wait([&] { return !viewer.session().playbackPending() && audio->audibleBlocks >= recoveredAudio + 10 &&
        viewer.session().status().playback.health.state == AudioEndpointState::Running; });
    Check(audio->outputStarts > startsBeforeRetry && viewer.session().status().playback.health.failures == 1 &&
        viewer.session().status().playback.revision == playbackRevision &&
        viewer.session().status().playback.selected.deviceId == L"replacement");
    Wait([&]{return applyPlayback->isHidden() && output->isVisible();});
    viewer.findChild<QPushButton*>("sessionSettingsBack")->click();
    Check(viewer.session().status().roomId == viewerBefore.roomId && viewer.session().status().peerId == viewerBefore.peerId &&
        viewer.session().status().revision == viewerBefore.revision);
    host.session().playbackUpdated = [&](const auto& result) { error = result.error; };
    host.session().updatePlayback({}); Wait([&] { return !host.session().playbackPending(); }); Check(error == AudioUpdateError::Unsupported);
    // Two existing viewers must survive source closure and receive a replacement
    // without renegotiating or recreating their room connections.
    auto secondAudio=std::make_shared<proof::AudioEvidence>();
    RoomApplication secondViewer(config,Factory(secondAudio),true,InputProofPresentation());secondViewer.show();
    unsigned secondFrames=0;auto secondPresent=secondViewer.session()->session().frameReady;
    secondViewer.session()->session().frameReady=[&](auto frame){++secondFrames;secondPresent(std::move(frame));};
    Wait([&]{return host.session().status().activePeers==2 && secondFrames>=5;});
    const int soakSeconds=qEnvironmentVariableIntValue("SCREENSHARE_SOURCE_SOAK_SECONDS");
    Check(soakSeconds>=0 && soakSeconds<=40);
    const auto soakStart=std::chrono::steady_clock::now();
    auto checkpoint=soakStart;
    auto previousFrames=frames,previousSecondFrames=secondFrames;
    while(std::chrono::steady_clock::now()-soakStart<std::chrono::seconds(soakSeconds)) {
        QCoreApplication::processEvents();std::this_thread::sleep_for(1ms);
        const auto current=host.session().status();
        Check(current.phase==RoomPhase::Active && current.activePeers==2 && !current.failedPeers);
        if(std::chrono::steady_clock::now()-checkpoint>=5s) {
            Check(frames>previousFrames && secondFrames>previousSecondFrames);
            previousFrames=frames;previousSecondFrames=secondFrames;checkpoint=std::chrono::steady_clock::now();
            steadySamples.append(QJsonObject{{"seconds",double(std::chrono::duration_cast<std::chrono::seconds>(checkpoint-soakStart).count())},
                {"firstFrames",double(frames)},{"secondFrames",double(secondFrames)},
                {"hardwareFrames",double(current.stream.codec.hardwareFrames)},
                {"softwareFallbacks",double(current.stream.codec.softwareFallbacks)}});
        }
    }
    const auto beforeClose=host.session().status();
    using namespace screenshare::input;
    const auto participant=viewer.session().status().peerId,publisher=beforeClose.peerId;
    const auto hostPort=host.session().input(),viewerPort=viewer.session().input();
    auto hold=[&] {
        Check(hostPort->Grant(participant,Mouse|Keyboard|Gamepad));
        Wait([&]{auto states=viewerPort->Read();return states.size()==1 && states.front().granted==7;});
        const auto epoch=viewerPort->Read().front().permission;
        Event key;key.kind=Kind::Key;key.key='W';key.scan=0x11;key.sourceGeneration=target->Read().generation;key.down=true;
        Event button;button.kind=Kind::Button;button.sourceGeneration=key.sourceGeneration;button.down=true;
        Event report;report.kind=Kind::Pad;report.buttons=0x1000;
        Check(key.sourceGeneration && viewerPort->SubmitIfCurrent(publisher,epoch,key) && viewerPort->SubmitIfCurrent(publisher,epoch,button));
        Wait([&]{Check(viewerPort->SubmitIfCurrent(publisher,epoch,report));return desktop->keyHeld && desktop->buttonHeld && pad->buttons==report.buttons;});
        return epoch;
    };
    const auto retired=hold();
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    replacement.Close();
#else
    *closedSource=true;
#endif
    Wait([&]{return host.session().status().stream.capture.state==HostMediaState::SourceUnavailable;});
    Wait([&]{return !desktop->keyHeld && !desktop->buttonHeld && !pad->buttons && !viewerPort->Read().front().granted;});
    Event late;late.kind=Kind::Pad;late.buttons=0x1000;
    Check(!hostPort->Grant(participant,Gamepad) && !viewerPort->SubmitIfCurrent(publisher,retired,late));
    const auto oldDesktopEvents=desktop->applied.load();
    Check(host.session().status().phase==RoomPhase::Active && host.session().status().activePeers==2);
    Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::SourceUnavailable &&
        secondViewer.session()->session().status().stream.remoteShare.state==HostShareState::SourceUnavailable;});
    Wait([&]{return viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().contains("choose a share source") &&
        secondViewer.session()->findChild<QWidget*>("roomVideo")->accessibleDescription().contains("choose a share source");});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
        Check(viewer.grab().save(QDir(output).filePath("viewer-source-unavailable.png")));
    Wait([&]{return host.findChild<QLabel*>("SessionSourceSummary")->text().contains("Everyone stays");});
    host.session().switchCapture({CaptureKind::Window,0,1,30});
    Wait([&]{return !host.session().capturePending();});
    Check(error==CaptureUpdateError::Failed && host.session().status().phase==RoomPhase::Active);
    *closedSource=false;
    const auto firstBefore=frames,secondBefore=secondFrames;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    host.session().switchCapture({CaptureKind::Window,0,reinterpret_cast<uint64_t>(captureWindow),30});
#else
    host.session().switchCapture({CaptureKind::Display,0,0,30});
#endif
    Wait([&]{return !host.session().capturePending() && frames>firstBefore+10 && secondFrames>secondBefore+10;});
    Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::Live &&
        viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty() &&
        secondViewer.session()->findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
    const auto resumed=host.session().status();
    Check(resumed.phase==RoomPhase::Active && resumed.roomId==beforeClose.roomId && resumed.peerId==beforeClose.peerId && resumed.activePeers==2);
    Check(resumed.stream.capture.generation==beforeClose.stream.capture.generation);
    for(const auto& peer:beforeClose.stream.connections) {
        const auto found=std::find_if(resumed.stream.connections.begin(),resumed.stream.connections.end(),[&](const auto& value){return value.peerId==peer.peerId;});
        Check(found!=resumed.stream.connections.end() && found->generation==peer.generation);
    }
    // The same status path must distinguish a temporary minimized-window pause.
    Check(!viewerPort->Read().front().granted && !viewerPort->SubmitIfCurrent(publisher,retired,late) && desktop->applied==oldDesktopEvents);
    hold();
    const auto allocations=pad->grants.load();
    const auto beforeMinimize=target->Identity();
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    ShowWindow(captureWindow,SW_MINIMIZE);
#else
    *minimizedSource=true;
#endif
    Wait([&]{return host.session().status().stream.capture.state==HostMediaState::Minimized &&
        viewer.session().status().stream.remoteShare.state==HostShareState::SourceMinimized &&
        secondViewer.session()->session().status().stream.remoteShare.state==HostShareState::SourceMinimized;});
    Wait([&]{return viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().contains("minimized");});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
        Check(viewer.grab().save(QDir(output).filePath("viewer-source-minimized.png")));
    const auto beforeRestore=frames;
    Check(target->Identity().awaitingFrame);
    Wait([&]{return !desktop->keyHeld && !desktop->buttonHeld && !pad->buttons;});
    Check(viewerPort->Read().front().granted==7 && pad->grants==allocations);
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    ShowWindow(captureWindow,SW_RESTORE);
#else
    *minimizedSource=false;
#endif
    Wait([&]{return frames>beforeRestore+10 && viewer.session().status().stream.remoteShare.state==HostShareState::Live &&
        viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
    Check(!target->Identity().awaitingFrame && !desktop->keyHeld && !desktop->buttonHeld && !pad->buttons);
    const auto postRestore=viewerPort->Read().front();
    if(postRestore.granted!=7 || pad->grants!=allocations){
        const auto restored=target->Identity();
        for(auto s:hostPort->Read())if(s.peer==participant)std::cerr<<"Restore host caps "<<int(s.granted)<<" reason "<<int(s.reason)<<" applied "<<s.applied<<" rejected "<<s.rejected<<'\n';
        std::cerr<<"Restore viewer caps "<<int(postRestore.granted)<<" target generations "<<beforeMinimize.generation<<" -> "<<restored.generation
            <<" final geometry unchanged "<<(beforeMinimize.target==restored.target)<<" allocations "<<allocations<<" -> "<<pad->grants.load()<<'\n';
    }
    // The queue watchdog can renew its packet epoch without changing the grant.
    Check(postRestore.granted==7 && pad->grants==allocations);
    Event fresh;fresh.kind=Kind::Key;fresh.key='A';fresh.scan=0x1e;fresh.down=true;fresh.sourceGeneration=target->Read().generation;
    Check(viewerPort->SubmitIfCurrent(publisher,postRestore.permission,fresh));Wait([&]{return desktop->keyHeld.load();});
    fresh.down=false;Check(viewerPort->SubmitIfCurrent(publisher,postRestore.permission,fresh));Wait([&]{return !desktop->keyHeld;});
    hostPort->Revoke(participant);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    const auto beforeFailure=host.session().status();
    *failedSource=true;
    Wait([&]{return host.session().status().stream.capture.state==HostMediaState::SourceUnavailable &&
        host.session().status().stream.capture.failure==CaptureFailure::Source &&
        host.findChild<QLabel*>("HostSourcePreview")->text()=="Capture unavailable" &&
        viewer.session().status().stream.remoteShare.state==HostShareState::SourceUnavailable &&
        secondViewer.session()->session().status().stream.remoteShare.state==HostShareState::SourceUnavailable;});
    Check(host.findChild<QPushButton*>("sessionChangeSource")->isEnabled() && host.session().status().activePeers==2);
    Wait([&]{for(auto* button:host.findChildren<QPushButton*>("PeerCapability"))if(button->isEnabled())return false;return true;});
    const auto playingDuringFailure=audio->audibleBlocks.load();
    Wait([&]{return audio->audibleBlocks>playingDuringFailure+10;});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        Check(host.grab().save(QDir(output).filePath("host-capture-unavailable.png")));
        Check(viewer.grab().save(QDir(output).filePath("viewer-capture-unavailable.png")));
        const auto original=hostApp.window().size();hostApp.window().resize(740,650);QCoreApplication::processEvents();
        Check(host.findChild<QPushButton*>("sessionChangeSource")->isVisible());
        Check(host.grab().save(QDir(output).filePath("host-capture-unavailable-compact.png")));
        hostApp.window().resize(original);QCoreApplication::processEvents();
    }
    *failedSource=false;
    const auto failedFrames=frames,secondFailedFrames=secondFrames;
    host.session().switchCapture({CaptureKind::Display,0,0,30});
    Wait([&]{return !host.session().capturePending() && frames>failedFrames+10 && secondFrames>secondFailedFrames+10 &&
        host.session().status().stream.capture.failure==CaptureFailure::None &&
        viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
    const auto afterFailure=host.session().status();
    Check(afterFailure.phase==RoomPhase::Active && afterFailure.roomId==beforeFailure.roomId && afterFailure.peerId==beforeFailure.peerId &&
        afterFailure.activePeers==2 && afterFailure.capture.revision==beforeFailure.capture.revision+1);
    Wait([&]{for(auto* button:host.findChildren<QPushButton*>("PeerCapability"))if(!button->isEnabled())return false;return true;});
#endif
    secondViewer.window().close();Wait([&]{return secondViewer.finished();});
    hostApp.window().close(); viewerApp.window().close();
    Wait([&] { return hostApp.finished() && viewerApp.finished() && !hostApp.window().isVisible() && !viewerApp.window().isVisible(); });
    Check(!host.session().running() && !viewer.session().running());
    Check(!hostApp.keepingScreenAwake() && !viewerApp.keepingScreenAwake());
    return steadySamples;
}
void MutationAcknowledgementScenario(const std::string& origin) {
    RoomSessionConfig config; config.room.origin = origin; config.room.host = true;
    config.room.nickname = "Initial host"; config.room.name = "Acknowledgement recovery";
    RoomSessionWindow host(config, Factory(std::make_shared<proof::AudioEvidence>()), true); host.show();
    Wait([&] { return host.session().status().phase == RoomPhase::Active; });
    config.room.host = false; config.room.roomId = host.session().status().roomId; config.room.nickname = "Viewer";
    RoomSessionWindow viewer(config, Factory(std::make_shared<proof::AudioEvidence>()), true); viewer.show();
    unsigned frames = 0; auto present = viewer.session().frameReady;
    viewer.session().frameReady = [&](auto frame) { ++frames; present(std::move(frame)); };
    Wait([&] { return frames >= 10 && host.session().status().members.size() == 2; });
    const auto revision = host.session().status().revision;
    std::vector<RoomUpdateResult> results;
    auto notify = host.session().roomUpdated;
    host.session().roomUpdated = [&](const auto& result) { results.push_back(result); notify(result); };
    const auto started = std::chrono::steady_clock::now();
    host.session().updateNickname("Committed without reply", revision);
    Wait([&] { return host.session().status().revision == revision + 1; });
    Check(host.session().roomUpdatePending());
    Wait([&] { return results.size() == 1; });
    Check(results[0].error == RoomUpdateError::Unconfirmed && std::chrono::steady_clock::now() - started >= 10s);
    Check(host.findChild<QLabel*>("roomUpdateState")->text().contains("unknown"));
    Check(host.session().status().revision == revision + 1 && frames >= 30); // No automatic mutation retry.
    host.session().updatePolicy({"Reviewed second change", false, 4}, revision + 1);
    Wait([&] { return host.session().status().revision == revision + 2; });
    // First request's late response must not resolve the newer in-flight request.
    Wait([&] { return std::chrono::steady_clock::now() - started >= 13s; });
    Check(host.session().roomUpdatePending() && results.size() == 1);
    Wait([&] { return results.size() == 2; });
    Check(results[1].error == RoomUpdateError::None);
    Check(host.session().status().revision == revision + 2 && viewer.session().status().policy.name == "Reviewed second change");
    host.close(); viewer.close(); Wait([&] { return !host.session().running() && !viewer.session().running(); });
    std::cout << "{\"passed\":true,\"missing_ack_timeout\":true,\"late_ack_isolated\":true,\"no_retry\":true,\"frames\":" << frames << "}\n";
}
void ControllerScenario(const std::string& origin, bool physicalReader = false) {
    const auto devices = physicalReader ? screenshare::ViewerGamepad::ConnectedDevices() :
        std::vector<screenshare::ViewerGamepadDevice>{{"test-pad", "Recording controller"}};
    if (devices.size() != 1) throw std::runtime_error("Controller fixture requires exactly one connected device; found " + std::to_string(devices.size()));
    auto sink = std::make_shared<RecordingGamepadSink>();
    RoomSessionConfig config; config.room.origin = origin; config.room.host = true;
    config.room.nickname = "Controller host"; config.room.name = "Controller test";
    config.media.preferences.resolution = ResolutionMode::Native;
    config.media.inputSink = sink;
    RoomSessionWindow host(config, Factory(std::make_shared<proof::AudioEvidence>()), true);
    host.setAttribute(Qt::WA_ShowWithoutActivating); host.show();
    try { Wait([&] { return host.session().status().phase == RoomPhase::Active; }); }
    catch (...) { throw std::runtime_error("Controller host startup: phase=" + std::to_string(int(host.session().status().phase)) +
        "; error=" + std::to_string(int(host.session().status().error))); }
    config.room.host = false; config.room.roomId = host.session().status().roomId;
    config.room.nickname = "Controller viewer"; config.media.inputSink.reset();
    std::atomic<bool> plugged{true}; std::atomic<uint16_t> buttons{1};
    auto availableDevices=devices;
    RoomSessionWindow viewer(config, Factory(std::make_shared<proof::AudioEvidence>()), true, nullptr,
        [&availableDevices] { return availableDevices; },
        [&](std::string_view device) -> std::optional<screenshare::RemoteGamepadState> {
            Check(device == devices.front().id); if (!plugged) return {};
            if (physicalReader) return screenshare::ViewerGamepad::ReadState(device);
            screenshare::RemoteGamepadState state; state.buttons = buttons.load(); return state;
        },InputProofPresentation());
    viewer.setAttribute(Qt::WA_ShowWithoutActivating); viewer.show();
    Wait([&] { return viewer.session().status().activePeers == 1 && viewer.session().input(); });
    auto* controllerChoice=viewer.findChild<QComboBox*>("controllerDevice");
    Check(controllerChoice->currentData().toString().toStdString()==devices.front().id);
    if(!physicalReader) {
        availableDevices.push_back({"second-pad","Second controller"});
        Wait([&]{return controllerChoice->count()==2;});
        controllerChoice->setCurrentIndex(1);
        std::reverse(availableDevices.begin(),availableDevices.end());
        Wait([&]{return controllerChoice->itemData(0).toString()=="second-pad";});
        Check(controllerChoice->currentData().toString()=="second-pad");
        availableDevices.clear();Wait([&]{return controllerChoice->count()==0;});
        availableDevices=devices;
        Wait([&]{return controllerChoice->currentData().toString().toStdString()==devices.front().id;});
    }
    auto* viewerConsent = viewer.findChild<QCheckBox*>("controllerConsent");
    auto* hostConsent = host.findChild<QCheckBox*>("controllerConsent");
    auto* request = viewer.findChild<QToolButton*>("selectControllerInput");
    auto* grant = host.findChild<QPushButton*>("controllerAction");
    auto* selectController = viewer.findChild<QToolButton*>("selectControllerInput");
    Check(selectController && !selectController->isChecked() && !viewer.findChild<QPushButton*>("controllerAction"));
    Check(viewer.findChild<QComboBox*>("inputCapabilities")->currentData().toUInt() == 0);
    Check(!viewer.findChild<QToolButton*>("selectMouseInput")->isChecked() && !viewer.findChild<QToolButton*>("selectKeyboardInput")->isChecked());
    viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
    auto* mouseChoice=viewer.findChild<QToolButton*>("selectMouseInput");
    auto* keyboardChoice=viewer.findChild<QToolButton*>("selectKeyboardInput");
    mouseChoice->setFocus(Qt::MouseFocusReason);
    QKeyEvent navigate(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);QApplication::sendEvent(mouseChoice,&navigate);
    Check(QApplication::focusWidget()==keyboardChoice && keyboardChoice->property("keyboardFocus").toBool());
    Check(!mouseChoice->isChecked() && !keyboardChoice->isChecked());
    keyboardChoice->setFocus(Qt::MouseFocusReason);
    // A mouse focus change clears keyboard-only indication without selecting.
    mouseChoice->setFocus(Qt::MouseFocusReason);
    Check(!keyboardChoice->property("keyboardFocus").toBool() && !mouseChoice->property("keyboardFocus").toBool());
    Wait([&] { return host.findChild<QComboBox*>("controllerPeer")->count() == 1; });
    Wait([&] { return viewer.findChild<QComboBox*>("controllerPeer")->count() == 1; });
    unsigned authorization = 0;
    std::deque<std::string> transitions;
    std::string previousTransition;
    QTimer trace;
    QObject::connect(&trace, &QTimer::timeout, [&] {
        std::string line = "grant=" + std::to_string(authorization);
        for (auto* window : {&host, &viewer}) {
            line += window == &host ? " host:" : " viewer:";
            if (auto port = window->session().input()) for (const auto& state : port->Read())
                line += " epoch=" + std::to_string(state.permission) + " granted=" + std::to_string(state.granted) +
                    " requested=" + std::to_string(state.requested) + " reason=" + std::to_string(int(state.reason)) +
                    " releasing=" + std::to_string(state.revokePending);
        }
        if (line != previousTransition) {
            previousTransition = line; transitions.push_back(std::move(line));
            if (transitions.size() > 64) transitions.pop_front();
        }
    });
    trace.start(1);
    auto authorize = [&] {
        ++authorization;
        const auto before = sink->applied.load();
        try { Wait([&] { return request->isEnabled(); }); }
        catch (...) { throw std::runtime_error("Controller request disabled: " + viewer.findChild<QLabel*>("controllerStatus")->text().toStdString() +
            "; consent=" + std::to_string(viewerConsent->isChecked()) + "; devices=" + std::to_string(viewer.findChild<QComboBox*>("controllerDevice")->count())); }
        if(authorization==1) {
            request->setFocus();
            QKeyEvent press(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),release(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
            QApplication::sendEvent(request,&press);QApplication::sendEvent(request,&release);
        } else request->click();
        Wait([&]{for(const auto& state:host.session().input()->Read())if(state.requested==screenshare::input::Gamepad)return true;return false;});
        RespondToInputRequest(host,screenshare::input::Gamepad);
        Check(!hostConsent->isChecked());
        viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
        try { Wait([&] { return physicalReader ? sink->applied > before : sink->buttons == (availableDevices.empty()?0:buttons.load()); }); }
        catch (...) {
            for (const auto& line : transitions) std::cerr << line << '\n';
            throw std::runtime_error("Controller state missing at grant " + std::to_string(authorization) +
            "; host=" + host.findChild<QLabel*>("controllerStatus")->text().toStdString() +
            "; viewer=" + viewer.findChild<QLabel*>("controllerStatus")->text().toStdString()); }
    };
    Check(!viewerConsent->isVisible() && !grant->isEnabled()); authorize();
    request->click(); // The controller indicator also releases its active grant.
    Wait([&]{return sink->buttons==0&&!viewerConsent->isChecked();});
    QPushButton* directGrant=nullptr;
    Wait([&] {
        for(auto* button:host.findChildren<QPushButton*>("PeerCapability"))
            if(button->property("capability").toUInt()==screenshare::input::Gamepad)directGrant=button;
        return directGrant&&directGrant->isEnabled();
    });
    // A fresh direct host grant works without a viewer request or checkbox.
    directGrant->click();
    Wait([&]{return physicalReader?sink->applied>0:sink->buttons==buttons.load();});
    Wait([&]{return directGrant->isEnabled()&&directGrant->isChecked();});directGrant->click();
    Wait([&]{return sink->buttons==0&&!viewerConsent->isChecked();});
    authorize();
    if(!physicalReader) {
        host.revokeControl();Wait([&]{return !viewerConsent->isChecked();});
        availableDevices.clear();Wait([&]{return controllerChoice->count()==0;});
        authorize(); // A grant can be accepted before hardware is connected.
        Wait([&]{return viewer.findChild<QToolButton*>("selectControllerInput")->property("granted").toBool();});
        availableDevices=devices;Wait([&]{return controllerChoice->count()==1 && sink->buttons==buttons.load();});
    }
    // Exercise complete permission/poller lifetimes without refreshing the
    // selected device. Every cycle requires new consent at both ends.
    for (int cycle = 0; cycle < 10; ++cycle) {
        host.revokeControl();
        Wait([&] { return sink->buttons == 0 && !viewerConsent->isChecked(); });
        authorize();
    }
    if (!physicalReader) { buttons = 2; Wait([&] { return sink->buttons == 2; }); }
    QEvent inactive(QEvent::WindowDeactivate); QApplication::sendEvent(&viewer, &inactive);
    auto* controllerHint=viewer.findChild<QLabel*>("gameMouseHint");
    Wait([&] { return sink->buttons == 0 && controllerHint->text().startsWith("Remote control paused. Click the video"); });
    Check(viewerConsent->isChecked());
    QEvent activeAgain(QEvent::WindowActivate);QApplication::sendEvent(&viewer,&activeAgain);
    Wait([&]{return sink->buttons==buttons.load() && !controllerHint->text().contains("Remote control paused");});
    host.revokeControl(); Wait([&] { return sink->buttons == 0 && !viewerConsent->isChecked(); });
    authorize();
    CaptureSelection selection;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    selection.kind = CaptureKind::Window; selection.window = reinterpret_cast<uint64_t>(captureWindow);
#else
    selection.display = 1;
#endif
    host.session().switchCapture(selection);
    Wait([&] { return !host.session().capturePending() && sink->buttons == 0 && !viewerConsent->isChecked(); });
    authorize(); plugged = false;
    Wait([&] { return sink->buttons == 0; });
    Check(viewerConsent->isChecked());
    plugged=true;Wait([&]{return sink->buttons==buttons.load();});
    host.revokeControl();Wait([&]{return !viewerConsent->isChecked();});
    Check(sink->released >= 3 && sink->applied >= 4 && host.session().status().activePeers == 1);
    plugged = true; sink->fail = true;
    viewerConsent->setChecked(true); Wait([&] { return request->isEnabled(); }); request->click();
    RespondToInputRequest(host,screenshare::input::Gamepad);
    Wait([&] { return !viewerConsent->isChecked() && host.findChild<QLabel*>("controllerStatus")->text().contains("unavailable"); });
    Check(host.session().status().activePeers == 1 && !sink->buttons);
    viewer.session().stop(); host.session().stop();
    Wait([&] { return !viewer.session().running() && !host.session().running(); });
}
void FullscreenEscapeScenario(RoomSessionWindow& host,RoomSessionWindow& viewer,VideoFrameWidget* video,
    const std::shared_ptr<DesktopInputEvidence>& evidence) {
    Wait([&]{for(const auto& peer:host.session().input()->Read())if(peer.ready)return true;return false;});
    Check(host.session().input()->Grant(viewer.session().status().peerId,screenshare::input::Keyboard));
    Wait([&]{for(const auto& state:viewer.session().input()->Read())if(state.granted==screenshare::input::Keyboard)return true;return false;});
    Wait([&]{return viewer.findChild<QToolButton*>("selectKeyboardInput")->property("granted").toBool();});
    auto* surface=video->findChild<QWidget*>("D3DVideoSurface");Check(surface);
    viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
    const QPointF center(surface->rect().center());
    QMouseEvent keyboardFocus(QEvent::MouseButtonPress,center,center,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(surface,&keyboardFocus);
    Check(QApplication::focusWidget()==surface);
    const auto keyboardBefore=evidence->keys.load();
    QKeyEvent keyboardPress(QEvent::KeyPress,Qt::Key_B,Qt::NoModifier,0x30,0x42,0);QApplication::sendEvent(surface,&keyboardPress);
    Wait([&]{return evidence->keys>keyboardBefore;});
    auto exitHint=[&]() -> QWidget* {
        for(auto* label:viewer.findChildren<QLabel*>("ToastText"))
            if(label->isVisible() && label->text()=="Exit fullscreen · Ctrl+Alt+Shift+F")return label->window();
        return nullptr;
    };
    auto escape=[&](QWidget* recipient,QEvent::Type type,bool repeat=false) {
        QKeyEvent key(type,Qt::Key_Escape,Qt::NoModifier,0x01,VK_ESCAPE,0,{},repeat);
        QApplication::sendEvent(recipient,&key);
    };
    auto forwardEscape=[&](QWidget* recipient) {
        const auto downs=evidence->escapeDowns.load(),ups=evidence->escapeUps.load();
        escape(recipient,QEvent::KeyPress);escape(recipient,QEvent::KeyRelease);
        Wait([&]{return evidence->escapeDowns==downs+1 && evidence->escapeUps==ups+1;});
    };
    forwardEscape(surface);Check(!exitHint()); // Windowed keyboard control.
    auto* full=viewer.findChild<QPushButton*>("sessionFullscreen");
    for(auto* recipient:{static_cast<QWidget*>(video),surface}) {
        full->click();Check(viewer.isFullScreen() && !exitHint());
        escape(recipient,QEvent::ShortcutOverride);Check(!exitHint());
        // A key held before entering fullscreen may already be repeating.
        const auto downs=evidence->escapeDowns.load(),ups=evidence->escapeUps.load();
        escape(recipient,QEvent::KeyPress,true);escape(recipient,QEvent::KeyRelease);
        Wait([&]{return evidence->escapeDowns==downs+1 && evidence->escapeUps==ups+1;});Check(!exitHint());
        forwardEscape(recipient);
        auto* first=exitHint();Check(first && viewer.isFullScreen());
        forwardEscape(recipient);Check(exitHint()==first && viewer.isFullScreen());
        if(recipient==video){
            Wait([&]{return !exitHint();}); // Let the transient hint expire naturally.
            forwardEscape(surface);Check(!exitHint() && viewer.isFullScreen());
        }
        QKeyEvent exitGameFull(QEvent::KeyPress,Qt::Key_F,Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier,0x21,0x46,0);
        QApplication::sendEvent(surface,&exitGameFull);Check(!viewer.isFullScreen() && !exitHint());
        QKeyEvent releaseFull(QEvent::KeyRelease,Qt::Key_F,Qt::NoModifier,0x21,0x46,0);QApplication::sendEvent(surface,&releaseFull);
    }
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        auto* mode=viewer.findChild<QCheckBox*>("gameMouseMode");Check(mode);mode->setChecked(true);
        QCoreApplication::processEvents();Check(viewer.grab().save(QDir(output).filePath("viewer-game-mouse.png")));
        mode->setChecked(false);
    }
    QKeyEvent releaseControlKey(QEvent::KeyPress,Qt::Key_Q,Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier,0x10,0x51,0);
    QApplication::sendEvent(surface,&releaseControlKey);
    Wait([&]{return !viewer.session().input()->Read().front().granted && !host.session().input()->Read().front().granted;});
    Wait([&]{return !video->capturesKeyboard();});
    full->click();Check(viewer.isFullScreen());
    escape(surface,QEvent::KeyPress);escape(surface,QEvent::KeyRelease);
    Check(!viewer.isFullScreen() && !exitHint());
}
void FullscreenMouseButtonScenario(RoomSessionWindow& host, RoomSessionWindow& viewer,
    VideoFrameWidget& video, const DesktopInputEvidence& evidence) {
    const auto peer = viewer.session().status().peerId;
    Check(host.session().input()->Grant(peer, screenshare::input::Mouse));
    Wait([&]{return viewer.session().input()->Read().front().granted == screenshare::input::Mouse;});
    const auto permission = viewer.session().input()->Read().front().permission;
    viewer.inputControls()->setGameMouse(true);
    auto* surface = video.findChild<QWidget*>("D3DVideoSurface");
    Check(surface);
    auto mouse = [&](Qt::MouseButton button, QEvent::Type type) {
        const QPointF point(surface->rect().center());
        QMouseEvent event(type, point, point, button, type == QEvent::MouseButtonPress ? button : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &event);
    };
    for (bool entering : {true, false}) {
        Wait([&]{return video.hasFreshFrame() && video.presentedInputMapping().Valid();});
        mouse(Qt::LeftButton, QEvent::MouseButtonPress);
        mouse(Qt::LeftButton, QEvent::MouseButtonRelease);
        Check(video.gameMouseCaptured());
        const auto downs = evidence.relativeButtonDowns.load(), ups = evidence.buttonUps.load();
        mouse(Qt::RightButton, QEvent::MouseButtonPress);
        Wait([&]{return evidence.relativeButtonDowns == downs + 1;});
        QKeyEvent toggle(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier);
        QApplication::sendEvent(surface, &toggle);
        QKeyEvent keyUp(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier);
        QApplication::sendEvent(surface, &keyUp);
        Check(viewer.isFullScreen() == entering && !video.gameMouseCaptured());
        Wait([&]{return evidence.buttonUps == ups + 1;});
        mouse(Qt::RightButton, QEvent::MouseButtonRelease);
        const auto state = viewer.session().input()->Read().front();
        Check(state.permission == permission && state.granted == screenshare::input::Mouse);
    }
}
void DesktopInputScenario(const std::string& origin,bool fullscreenOnly=false) {
    auto target=std::make_shared<screenshare::input::DesktopTargetState>();
    auto evidence=std::make_shared<DesktopInputEvidence>();
    RoomSessionConfig config;config.room.origin=origin;config.room.host=true;config.room.name="Mapped input";config.room.nickname="Input host";
    config.media.inputTarget=target;
    config.media.inputSink=std::make_shared<screenshare::input::DesktopSink>(target,nullptr,
        [evidence](auto,uint8_t){return std::make_unique<RecordingDesktopDevice>(evidence);});
    config.media.preferences.resolution=ResolutionMode::Fixed;config.media.preferences.width=640;config.media.preferences.height=480;
    RoomSessionWindow host(config,Factory(std::make_shared<proof::AudioEvidence>()),true);host.setAttribute(Qt::WA_ShowWithoutActivating);host.show();
    Wait([&]{return host.session().status().phase==RoomPhase::Active;});
    config.room.host=false;config.room.roomId=host.session().status().roomId;config.room.nickname="Input viewer";
    config.media.inputSink.reset();
    auto presentation=InputProofPresentation();
    RoomSessionWindow viewer(config,Factory(std::make_shared<proof::AudioEvidence>()),true,nullptr,
        [] {return std::vector<screenshare::ViewerGamepadDevice>{};},[](auto)->std::optional<screenshare::RemoteGamepadState>{return {};},presentation);
    viewer.setAttribute(Qt::WA_ShowWithoutActivating);viewer.show();
    auto* video=dynamic_cast<VideoFrameWidget*>(viewer.findChild<QWidget*>("roomVideo"));Check(video!=nullptr);
    Wait([&]{return video->presentedInputMapping().Valid();});
    if(fullscreenOnly){
        FullscreenEscapeScenario(host,viewer,video,evidence);
        if(QApplication::platformName()=="windows")FullscreenMouseButtonScenario(host,viewer,*video,*evidence);
        return;
    }
    const auto original=video->presentedInputMapping();Check(original.width==640 && original.height==480);
    auto* viewerCaps=viewer.findChild<QComboBox*>("inputCapabilities");auto* hostCaps=host.findChild<QComboBox*>("inputCapabilities");
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    constexpr uint8_t caps=screenshare::input::Mouse;
#else
    constexpr uint8_t caps=screenshare::input::Mouse|screenshare::input::Keyboard;
    Check(original.top>0); // Encoded padding, in addition to widget letterboxing.
#endif
    Check(!viewer.findChild<QPushButton*>("controllerAction"));
    hostCaps->setCurrentIndex(hostCaps->findData(caps));
    auto authorize=[&] {
        Wait([&]{return viewer.findChild<QComboBox*>("controllerPeer")->count()==1 && host.findChild<QComboBox*>("controllerPeer")->count()==1;});
        // Clicking the sidebar after watching video must not queue a revoke
        // for the fresh request when no desktop control was active.
        QFocusEvent videoBlur(QEvent::FocusOut,Qt::MouseFocusReason);QApplication::sendEvent(video,&videoBlur);
        for(const auto& entry:{std::pair{screenshare::input::Mouse,"selectMouseInput"},std::pair{screenshare::input::Keyboard,"selectKeyboardInput"}})if(caps&entry.first) {
            auto* request=viewer.findChild<QToolButton*>(entry.second);Wait([&]{return request->isEnabled();});
            if(entry.first==screenshare::input::Mouse) {
                viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
                request->setFocus(Qt::MouseFocusReason);
            }
            request->click();
            Check(request->text().isEmpty() && request->toolButtonStyle()==Qt::ToolButtonIconOnly);
            Check(request->property("controlState").toString()=="requested");
            if(entry.first==screenshare::input::Mouse) {
                Check(QApplication::focusWidget()==request);
                Check(!viewer.findChild<QToolButton*>("selectKeyboardInput")->isChecked());
                request->click(); // The same indicator cancels this request.
                Wait([&]{for(const auto& state:viewer.session().input()->Read())if(!state.releasePending && !(state.requested&screenshare::input::Mouse))return true;return false;});
                Check(!request->isChecked() && QApplication::focusWidget()==request);
                request->click();
                Wait([&]{return request->isChecked();});
                Check(!request->property("keyboardFocus").toBool());
            }
        }
        QCoreApplication::processEvents();
        Wait([&]{for(const auto& state:host.session().input()->Read())if(state.requested==caps)return true;return false;});
        Wait([&]{return host.findChild<QLabel*>("PeerControlState")->text().contains("mouse");});
        RespondToInputRequest(host,screenshare::input::Mouse);
        Wait([&]{return viewer.session().input()->Read().front().granted==screenshare::input::Mouse;});
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
        Check(host.session().input()->Read().front().requested==screenshare::input::Keyboard);
        Check(viewer.session().input()->Read().front().requested==screenshare::input::Keyboard);
        RespondToInputRequest(host,screenshare::input::Keyboard);
#endif
        Wait([&]{for(const auto& state:viewer.session().input()->Read())if(state.granted==caps)return true;return false;});
        viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
        // Drive the real preview event route after the panel's grant observation.
        Wait([&]{return video->hasMouseTracking();});
        Wait([&]{return viewer.findChild<QToolButton*>("selectMouseInput")->property("granted").toBool();});
        Check(!viewer.findChild<QLabel*>("controllerStatus")->isVisible());
    };
    auto move=[&](QPointF point) {QMouseEvent event(QEvent::MouseMove,point,point,Qt::NoButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(video,&event);};
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    // Adding and denying mouse requests must preserve the active keyboard grant.
    auto* requestKeyboard=viewer.findChild<QToolButton*>("selectKeyboardInput");
    auto* requestMouse=viewer.findChild<QToolButton*>("selectMouseInput");
    auto* requestController=viewer.findChild<QToolButton*>("selectControllerInput");
    Wait([&]{return requestKeyboard->isEnabled();});requestKeyboard->click();
    Wait([&]{return host.session().input()->Read().front().requested==screenshare::input::Keyboard;});
    RespondToInputRequest(host,screenshare::input::Keyboard);
    Wait([&]{return requestKeyboard->property("granted").toBool();});
    const auto keyboardPermission=viewer.session().input()->Read().front().permission;
    Wait([&]{return requestMouse->isEnabled();});requestMouse->click();
    Wait([&]{return host.session().input()->Read().front().requested==screenshare::input::Mouse;});
    Check(host.session().input()->Read().front().granted==screenshare::input::Keyboard);
    Check(viewer.session().input()->Read().front().granted==screenshare::input::Keyboard);
    Check(viewer.session().input()->Read().front().permission==keyboardPermission);
    Check(requestKeyboard->property("granted").toBool());
    Wait([&]{return requestMouse->property("controlState").toString()=="requested";});
    Check(requestKeyboard->property("controlState").toString()=="granted");
    requestController->click();
    Wait([&]{return host.session().input()->Read().front().requested==(screenshare::input::Mouse|screenshare::input::Gamepad);});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);Check(viewer.grab().save(QDir(output).filePath("viewer-input-mixed.png")));
    }
    RespondToInputRequest(host,screenshare::input::Mouse,false);
    Wait([&]{return viewer.session().input()->Read().front().requested==screenshare::input::Gamepad;});
    Wait([&]{return requestMouse->property("controlState").toString()=="off" && requestController->property("controlState").toString()=="requested";});
    Check(viewer.session().input()->Read().front().granted==screenshare::input::Keyboard);
    Check(viewer.session().input()->Read().front().permission==keyboardPermission);
    RespondToInputRequest(host,screenshare::input::Gamepad,false);
    Wait([&]{return !viewer.session().input()->Read().front().requested;});
    requestMouse->click();
    Wait([&]{return host.session().input()->Read().front().requested==screenshare::input::Mouse;});
    RespondToInputRequest(host,screenshare::input::Mouse);
    Wait([&]{return viewer.session().input()->Read().front().granted==caps;});
    viewer.activateWindow();Wait([&]{return QApplication::activeWindow()==&viewer;});
    Check(!viewer.findChild<QPushButton*>("revokeController"));
    Wait([&]{return video->hasMouseTracking();});
    const auto selectiveReleases=evidence->released.load(), selectiveApplied=evidence->applied.load();
    const QPointF heldPoint(video->width()/2.0,video->height()/2.0);
    QMouseEvent selectiveHold(QEvent::MouseButtonPress,heldPoint,heldPoint,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(video,&selectiveHold);
    Wait([&]{return evidence->applied>selectiveApplied;});
    requestMouse->setFocus(Qt::MouseFocusReason);requestMouse->click();
    QEvent selectiveFocusLoss(QEvent::WindowDeactivate);QApplication::sendEvent(&viewer,&selectiveFocusLoss);
    Wait([&]{return viewer.session().input()->Read().front().granted==screenshare::input::Keyboard && !viewer.session().input()->Read().front().releasePending;});
    Check(host.session().input()->Read().front().granted==screenshare::input::Keyboard);
    Wait([&]{return evidence->released>selectiveReleases;});
    Check(requestKeyboard->property("granted").toBool());
    requestKeyboard->click();
    Wait([&]{return !viewer.session().input()->Read().front().granted && !viewer.session().input()->Read().front().revokePending;});
    Wait([&]{return requestMouse->property("controlState").toString()=="off" && requestKeyboard->property("controlState").toString()=="off";});
    Check(!requestMouse->isChecked() && !requestKeyboard->isChecked() && !requestMouse->property("keyboardFocus").toBool());
#endif
    authorize();move(QPointF(video->width()/2.0,video->height()/2.0));
    Wait([&]{return evidence->applied>0;});Check(std::abs(evidence->x-.5f)<.02f && std::abs(evidence->y-.5f)<.02f);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    // Mode change pauses input. FocusIn clears that pause before MousePress;
    // the press must synchronously enable capture rather than need a second click.
    auto* gameMode=viewer.findChild<QCheckBox*>("gameMouseMode");Check(gameMode);
    gameMode->setChecked(true);Check(!video->hasMouseTracking());
    Wait([&]{return viewer.findChild<QLabel*>("gameMouseHint")->text().startsWith("Remote control paused. Click the video");});
    QFocusEvent gameFocus(QEvent::FocusIn,Qt::MouseFocusReason);QApplication::sendEvent(video,&gameFocus);
    const auto captureBefore=evidence->applied.load();const QPointF gameCenter(video->width()/2.0,video->height()/2.0);
    QMouseEvent captureClick(QEvent::MouseButtonPress,gameCenter,gameCenter,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(video,&captureClick);Check(video->hasMouseTracking());
    Check(!viewer.findChild<QLabel*>("gameMouseHint")->text().contains("Remote control paused"));
    Check(evidence->applied==captureBefore); // The capture click never fires in the game.
    gameMode->setChecked(false);
    QEvent gameResume(QEvent::WindowActivate);QApplication::sendEvent(&viewer,&gameResume);
    Wait([&]{return video->hasMouseTracking();});
#endif
    const auto before=evidence->applied.load();move({0,0});
    const auto until=std::chrono::steady_clock::now()+80ms;Wait([&]{return std::chrono::steady_clock::now()>until;});Check(evidence->applied==before);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    QKeyEvent key(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier,0x1e,0x41,0);QApplication::sendEvent(video,&key);
    Wait([&]{return evidence->keys==1;});
    QPushButton* keyboardToggle=nullptr;
    for(auto* button:host.findChildren<QPushButton*>("PeerCapability"))if(button->property("capability").toUInt()==screenshare::input::Keyboard)keyboardToggle=button;
    Check(keyboardToggle);Wait([&]{return keyboardToggle->isEnabled();});keyboardToggle->click();
    Wait([&]{for(const auto& state:viewer.session().input()->Read())if(state.granted==screenshare::input::Mouse)return true;return false;});
    Check(viewer.findChild<QCheckBox*>("controllerConsent")->isChecked());
    QEvent hostFocused(QEvent::WindowDeactivate);QApplication::sendEvent(&viewer,&hostFocused);
    auto* controlHint=viewer.findChild<QLabel*>("gameMouseHint");Check(controlHint && controlHint->isVisible());
    Wait([&]{return controlHint->text().startsWith("Remote control paused. Click the video");});
    auto* releaseShortcut=viewer.findChild<QLabel*>("releaseControlShortcut");
    Check(releaseShortcut && releaseShortcut->isVisible() && releaseShortcut->text()=="Ctrl+Alt+Shift+Q");
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);Check(viewer.grab().save(QDir(output).filePath("viewer-control-focus-paused.png")));
    }
    // Leave mouse access idle while the host is focused, then add keyboard.
    const auto idleUntil=std::chrono::steady_clock::now()+2s;
    Wait([&]{return std::chrono::steady_clock::now()>=idleUntil;});
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==screenshare::input::Mouse);
    Wait([&]{return keyboardToggle->isEnabled();});keyboardToggle->click();
    Wait([&]{for(const auto& state:viewer.session().input()->Read())if(state.granted==caps)return true;return false;});
    Check(!video->hasMouseTracking());
    auto* clickedControl=viewer.findChild<QPushButton*>("sessionMute");
    if(!clickedControl)clickedControl=viewer.findChild<QPushButton*>("openSessionSettings");
    clickedControl->setFocus();
    QEvent viewerFocused(QEvent::WindowActivate);QApplication::sendEvent(&viewer,&viewerFocused);
    Wait([&]{return video->hasMouseTracking() && !controlHint->text().contains("Remote control paused");});
    Check(QApplication::focusWidget()==clickedControl);
    const auto combinedUntil=std::chrono::steady_clock::now()+2s;
    Wait([&]{move(QPointF(video->width()/2.0,video->height()/2.0));return std::chrono::steady_clock::now()>=combinedUntil;});
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==caps);

#endif
    // Releasing outside the image must release the button, not the grant.
    const auto outsideUps=evidence->buttonUps.load();
    const QPointF inside(video->width()/2.0,video->height()/2.0);
    QMouseEvent insideDown(QEvent::MouseButtonPress,inside,inside,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(video,&insideDown);
    QMouseEvent outsideUp(QEvent::MouseButtonRelease,QPointF(-10,-10),QPointF(-10,-10),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(video,&outsideUp);
    Wait([&]{return evidence->buttonUps>outsideUps;});
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==caps);
    // A host video pause releases held controls before clearing their mapping,
    // without revoking the host's grant. Resume waits for fresh video.
    const auto pauseButtonUps=evidence->buttonUps.load();
    const auto pausePermission=viewer.session().input()->Read().front().permission;
    QMouseEvent pauseHeld(QEvent::MouseButtonPress,inside,inside,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(video,&pauseHeld);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    const auto pauseKeyUps=evidence->keyUps.load();
    QKeyEvent pauseHeldKey(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier,0x1e,0x41,0);QApplication::sendEvent(video,&pauseHeldKey);
#endif
    auto videoPreferences=host.session().status().stream.preferences;videoPreferences.videoPaused=true;host.session().apply(videoPreferences);
    Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::VideoPaused && !video->hasMouseTracking() && evidence->buttonUps>pauseButtonUps;});
    auto* videoPauseHint=viewer.findChild<QLabel*>("gameMouseHint");
    Wait([&]{return videoPauseHint->isVisible() && videoPauseHint->text().startsWith("Remote control paused until video resumes.");});
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);const auto previousSize=viewer.size();
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            viewer.resize(size);QCoreApplication::processEvents();
            Check(viewer.grab().save(QDir(output).filePath(QString("viewer-control-video-paused-%1.png").arg(size.width()))));
        }
        viewer.resize(previousSize);QCoreApplication::processEvents();
    }
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    Wait([&]{return evidence->keyUps>pauseKeyUps;});
#endif
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==caps && state.permission==pausePermission);
    videoPreferences.videoPaused=false;host.session().apply(videoPreferences);
    Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::Live && video->accessibleDescription().isEmpty();});
    QEvent afterVideoResume(QEvent::WindowActivate);QApplication::sendEvent(&viewer,&afterVideoResume);
    Wait([&]{return video->hasMouseTracking() && !videoPauseHint->text().contains("Remote control paused");});
    // Freeze only the UI consumer while transport/decoding remain healthy.
    // A live room must not permit blind input over the stale displayed frame.
    const auto stalledButtonUps=evidence->buttonUps.load();
    QMouseEvent staleHeld(QEvent::MouseButtonPress,inside,inside,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(video,&staleHeld);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    const auto stalledKeyUps=evidence->keyUps.load();
    QKeyEvent staleKey(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier,0x1e,0x41,0);QApplication::sendEvent(video,&staleKey);
#endif
    auto consumeAfterStall=viewer.session().frameReady;
    viewer.session().frameReady=[](auto) {};
    Wait([&]{return video->accessibleDescription().contains("Video interrupted") && !video->hasMouseTracking() && evidence->buttonUps>stalledButtonUps;});
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    Wait([&]{return evidence->keyUps>stalledKeyUps;});
#endif
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==caps && state.permission==pausePermission);
    Check(viewer.session().status().phase==RoomPhase::Active && host.session().status().activePeers==1);
    const auto inputWhileStalled=evidence->applied.load();move(inside);
    QMouseEvent staleClick(QEvent::MouseButtonPress,inside,inside,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(video,&staleClick);
    const auto stalledUntil=std::chrono::steady_clock::now()+150ms;Wait([&]{return std::chrono::steady_clock::now()>stalledUntil;});
    Check(evidence->applied==inputWhileStalled && !video->hasMouseTracking());
    if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
        QDir().mkpath(output);const auto previousSize=viewer.size();
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            viewer.resize(size);QCoreApplication::processEvents();
            Check(viewer.grab().save(QDir(output).filePath(QString("viewer-video-interrupted-%1.png").arg(size.width()))));
            Check(!video->hasMouseTracking());
        }
        viewer.resize(previousSize);QCoreApplication::processEvents();
    }
    viewer.session().frameReady=std::move(consumeAfterStall);
    Wait([&]{return video->accessibleDescription().isEmpty() && video->hasMouseTracking();});
    for(const auto& state:viewer.session().input()->Read())Check(state.granted==caps && state.permission==pausePermission);
    const auto buttonUps=evidence->buttonUps.load();
    const QPointF center(video->width()/2.0,video->height()/2.0);
    QMouseEvent hold(QEvent::MouseButtonPress,center,center,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(video,&hold);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    const auto keyUps=evidence->keyUps.load();
    QKeyEvent holdKey(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier,0x1e,0x41,0);QApplication::sendEvent(video,&holdKey);
#endif
    QEvent inactive(QEvent::WindowDeactivate);QApplication::sendEvent(&viewer,&inactive);
    Wait([&]{return !video->hasMouseTracking() && evidence->buttonUps>buttonUps &&
        videoPauseHint->text().startsWith("Remote control paused. Click the video");});
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    Wait([&]{return evidence->keyUps>keyUps;});
#endif
    const auto pausedEvents=evidence->applied.load();
    move(center);
    const auto pausedUntil=std::chrono::steady_clock::now()+150ms;Wait([&]{return std::chrono::steady_clock::now()>pausedUntil;});
    Check(evidence->applied==pausedEvents);

    Check(viewer.findChild<QCheckBox*>("controllerConsent")->isChecked());
    QEvent resume(QEvent::WindowActivate);QApplication::sendEvent(&viewer,&resume);
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    FullscreenEscapeScenario(host,viewer,video,evidence);
#endif
    host.revokeControl();Wait([&]{return !viewer.findChild<QCheckBox*>("controllerConsent")->isChecked();});
    // Backend rejection arrives after a locally accepted host click. Keep its
    // explanation visible beside the affected viewer, then allow a fresh retry.
    evidence->healthy = false;
    QPushButton* keyboardGrant = nullptr;
    for (auto* button : host.findChildren<QPushButton*>("PeerCapability"))
        if (button->property("capability").toUInt() == screenshare::input::Keyboard) keyboardGrant = button;
    Check(keyboardGrant != nullptr);
    Wait([&]{return keyboardGrant->isEnabled();}); keyboardGrant->click();
    Wait([&]{return host.findChild<QLabel*>("PeerControlState")->text().contains("Input unavailable");});
    Check(!keyboardGrant->isChecked());
    evidence->healthy = true;
    keyboardGrant->click();
    Wait([&]{return keyboardGrant->isChecked() && host.findChild<QLabel*>("PeerControlState")->text()=="Control granted";});
    host.revokeControl();Wait([&]{return !viewer.findChild<QCheckBox*>("controllerConsent")->isChecked();});
    authorize();
    CaptureSelection selection;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    selection.kind=CaptureKind::Window;selection.window=reinterpret_cast<uint64_t>(captureWindow);
#else
    selection.display=1;
#endif
    host.session().switchCapture(selection);
    Wait([&]{return !host.session().capturePending() && video->presentedInputMapping().generation!=original.generation && video->presentedInputMapping().Valid();});
    Wait([&]{return !viewer.findChild<QCheckBox*>("controllerConsent")->isChecked();});authorize();
    const auto applied=evidence->applied.load();screenshare::input::Event stale;stale.kind=screenshare::input::Kind::Pointer;stale.sourceGeneration=original.generation;
    const auto peer=viewer.session().input()->Read().front().peer;Check(viewer.session().input()->Submit(peer,stale));
    Wait([&]{return !viewer.session().input()->Read().front().granted;});Check(evidence->applied==applied);
    viewer.session().stop();host.session().stop();Wait([&]{return !viewer.session().running() && !host.session().running();});
}
void NativeResolutionScenario(const std::string& origin) {
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    SetWindowPos(captureWindow,nullptr,0,0,2560,1440,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
#endif
    auto factory=Factory(std::make_shared<proof::AudioEvidence>(),QSize(2560,1440));
    RoomSessionConfig config;config.room.origin=origin;config.room.host=true;config.room.name="Resolution changes";config.room.nickname="Host";
    config.media.preferences.resolution=ResolutionMode::Auto;config.media.preferences.width=1280;config.media.preferences.height=720;config.media.preferences.fps=30;
    RoomSessionWindow host(config,factory,true);host.show();Wait([&]{return host.session().status().phase==RoomPhase::Active;});
    config.room.host=false;config.room.roomId=host.session().status().roomId;config.room.nickname="Viewer";
    RoomSessionWindow viewer(config,factory,true);viewer.show();
    QSize received;unsigned frames=0;auto present=viewer.session().frameReady;
    viewer.session().frameReady=[&](auto frame){received=QSize(frame.width,frame.height);++frames;present(std::move(frame));};
    Wait([&]{return frames>=5 && received.width()<=1280;});
    auto* choice=host.findChild<QComboBox*>("sessionResolutionPreset");
    for(const int index:{1,0,1}) {
        const auto before=frames;choice->setCurrentIndex(index);QMetaObject::invokeMethod(choice,"activated",Q_ARG(int,index));
        Wait([&]{return frames>before+5 && (index==1?received.width()>1920 && received.height()>1080:received.width()<=1280);});
    }
    auto* limit=viewer.findChild<QComboBox*>("viewerQuality");
    Check(limit);
    auto choices=[&](const QStringList& expected, const QString& selected) {
        Wait([&]{
            QStringList rows;
            for(int i=0;i<limit->count();++i)rows.append(limit->itemText(i));
            return rows==expected && limit->currentText()==selected && limit->isEnabled()==(rows.size()>1);
        });
    };
    const QStringList hd{"Auto","1080p","720p","480p"};
    const QStringList qhd{"Auto","1440p","1080p","720p","480p"};
    const QStringList uhd{"Auto","2160p (4K)","1440p","1080p","720p","480p"};
    choices(qhd,"Auto");
    auto select=[&](const QString& text, QSize size) {
        const int index=limit->findText(text);
        Check(index>=0);
        const auto before=frames;
        limit->setCurrentIndex(index);
        QMetaObject::invokeMethod(limit,"activated",Q_ARG(int,index));
        Wait([&]{return frames>before+2 && received==size;});
    };
    select("720p",{1280,720});
    choices(qhd,"720p"); // A viewer cap cannot hide a higher host tier.
    auto shareSize=[&](QSize size){
        const int index=choice->findData(size);
        Check(index>=0);
        choice->setCurrentIndex(index);
        QMetaObject::invokeMethod(choice,"activated",Q_ARG(int,index));
    };
    shareSize({3840,2160});
    choices(uhd,"720p");
    select("2160p (4K)",{3840,2160});
    select("1440p",{2560,1440});
    select("2160p (4K)",{3840,2160});
    shareSize({2560,1440});
    choices(qhd,"Auto");
    Wait([&]{return received==QSize(2560,1440);});
    shareSize({3840,2160});
    choices(uhd,"2160p (4K)");
    Wait([&]{return received==QSize(3840,2160);});
    select("1080p",{1920,1080});
    viewer.findChild<QPushButton*>("openSessionSettings")->click();
    auto* overlay=viewer.findChild<QWidget*>("SessionSettingsOverlay");
    Wait([&]{return limit->isVisible() && overlay->findChild<QWidget*>("SessionSettings")->x()==overlay->width()-qMin(520,overlay->width());});
    limit->showPopup();
    auto checkPopup=[&]{
        Wait([&]{return limit->view()->isVisible() && !limit->view()->verticalScrollBar()->isVisible() &&
                         limit->view()->viewport()->rect().contains(limit->view()->visualRect(limit->model()->index(limit->count()-1,0)));});
    };
    checkPopup();
    auto settings=host.session().status().stream.preferences;
    settings.resolution=ResolutionMode::Fixed;settings.width=960;settings.height=540;
    host.session().apply(settings);
    Wait([&]{return received==QSize(960,540);});
    choices({"Auto","480p"},"Auto");
    checkPopup();
    settings.width=1920;settings.height=1080;host.session().apply(settings);
    choices(hd,"1080p");
    checkPopup();
    Wait([&]{return received==QSize(1920,1080);});
    settings.width=640;settings.height=360;host.session().apply(settings);
    Wait([&]{return received==QSize(640,360);});
    choices({"Auto"},"Auto");
    Check(!limit->view()->isVisible() && overlay->isVisible());
    settings.width=960;settings.height=540;host.session().apply(settings);
    choices({"Auto","480p"},"Auto");
    config.room.nickname="Second viewer";
    RoomSessionWindow other(config,factory,true);other.show();
    QSize otherSize;unsigned otherFrames=0;
    auto otherPresent=other.session().frameReady;
    other.session().frameReady=[&](auto frame){
        otherSize=QSize(frame.width,frame.height);++otherFrames;otherPresent(std::move(frame));
    };
    Wait([&]{return otherFrames>=3 && otherSize==QSize(960,540);});
    select("480p",{852,480});
    const auto before=otherFrames;
    Wait([&]{return otherFrames>before+5;});
    Check(otherSize==QSize(960,540) && received==QSize(852,480));
    settings.width=1280;settings.height=720;host.session().apply(settings);
    choices({"Auto","720p","480p"},"480p");
    Wait([&]{return otherSize==QSize(1280,720) && received==QSize(852,480);});
    // Give both peers a higher host budget, then change only one viewer.
    settings.bitrateLimitBps=8000000;
    host.session().apply(settings);
    const auto firstId=viewer.session().status().peerId;
    const auto otherId=other.session().status().peerId;
    auto budgets=[&](int first,int second){
        Wait([&]{
            const auto stream=host.session().status().stream;
            if(stream.peers.size()!=2 || stream.preferences.bitrateLimitBps!=8000000)return false;
            for(const auto& peer:stream.peers){
                const auto expected=peer.peerId==firstId?first:peer.peerId==otherId?second:-1;
                if(peer.appliedVideoBitrateBps!=expected || peer.allocatedVideoBitrateBps!=expected ||
                   peer.appliedRevision!=stream.requestedRevision || peer.rejected)return false;
            }
            return true;
        });
    };
    budgets(1500000,8000000);
    const auto hostRevision=host.session().status().stream.requestedRevision;
    select("720p",{1280,720});
    budgets(3000000,8000000);
    select("Auto",{1280,720});
    budgets(8000000,8000000);
    Check(host.session().status().stream.requestedRevision==hostRevision);
    other.close();Wait([&]{return !other.session().running();});
    viewer.close();host.close();Wait([&]{return !viewer.session().running()&&!host.session().running();});
}
static void RoomStillPrivacy() {
    RoomStillPublisher publisher;
    QPromise<QImage> job;
    int captures=0;
    QHash<qint64,QRgb> delivered;
    auto capture=[&](CaptureSelection){
        ++captures;
        job=QPromise<QImage>{};
        job.start();
        return job.future();
    };
    auto send=[&](const QImage& image,const QList<qint64>& recipients){
        for(auto seat:recipients){
            if(image.isNull())delivered.remove(seat);
            else delivered.insert(seat,image.pixel(0,0));
        }
    };
    auto complete=[&](QRgb color){
        QImage image(1,1,QImage::Format_RGB32);
        image.fill(color);
        job.addResult(image);
        job.finish();
    };
    const QRgb before=qRgb(255,0,0),after=qRgb(0,255,0);
    auto now=std::chrono::steady_clock::now();
    auto update=[&](const QSet<qint64>& seats,uint64_t revision=1){
        publisher.update(true,revision,{},1,10,seats,send,capture,now);
    };
    update({1,2});
    Check(captures==1);
    complete(before);
    // Seat 3 arrived after the pixels were captured, before the UI polled the result.
    update({1,2,3});
    Check(delivered.value(1)==before && delivered.value(2)==before);
    Check(!delivered.contains(3));
    // Coalesce a burst of arrivals. If a seat is replaced while capturing,
    // neither the old connection nor its replacement should receive this image.
    now+=1s;
    update({1,2,3,4});
    Check(captures==1);
    now+=1s;
    update({1,2,3,4});
    Check(captures==2);
    update({1,2,3,5});
    complete(after);
    update({1,2,3,5});
    Check(delivered.value(3)==after && !delivered.contains(4) && !delivered.contains(5));
    Check(delivered.value(1)==before && delivered.value(2)==before);

    now+=2s;
    update({1,2,3,5});
    Check(captures==3);
    job.addResult(QImage{});
    job.finish();
    now+=9s;
    update({1,2,3,5});
    Check(captures==3 && !delivered.contains(5));
    now+=1s;
    update({1,2,3,5});
    Check(captures==4);
    complete(after);
    update({1,2,3,5});
    Check(delivered.value(5)==after);
    now+=1h;
    update({1,2,3,5});
    Check(captures==4); // No periodic refresh for a stable room.
    update({1,2,3,5,6});
    Check(captures==5 && !delivered.contains(6));
    complete(before);
    update({1,2,3,5,6},2); // Source switched before the result was consumed.
    Check(delivered.isEmpty() && captures==6);
    complete(after);
    update({1,2,3,5,6},2);
    Check(delivered.size()==5 && delivered.value(6)==after);
}
static void PlayerWindowScenario(bool multipleScreens) {
    QTemporaryDir temp;
    Check(temp.isValid());
    const auto path=temp.filePath("profile.ini");
    RoomProfile profile(path);
    Check(profile.savePlayerGeometry(multipleScreens?QRect(250,200,410,231):QRect(70000,50000,410,231)));
    QWidget shell;
    auto* stage=new QVBoxLayout(&shell);
    auto* video=new VideoFrameWidget;
    stage->addWidget(video);
    auto* dock=new QHBoxLayout;
    stage->addLayout(dock);
    auto* mute=new QPushButton;
    mute->setObjectName("sessionMute");mute->setIcon(uiIcon("volume"));
    auto* volume=new QSlider(Qt::Horizontal);
    volume->setObjectName("sessionVolume");volume->setValue(70);
    dock->addWidget(mute);dock->addWidget(volume);
    RoomGamepadControl input(false,[]{return std::shared_ptr<screenshare::input::Port>{};},
        []{return RoomStatus{};},&shell,[]{return std::vector<screenshare::ViewerGamepadDevice>{};});
    input.hide();
    input.SetVideo(video);
    shell.resize(640,400);shell.show();
    PictureInPicture player(&profile,video,&input,stage,dock,mute,volume);
    int stops=0;
    player.stopWatching=[&]{++stops;};
    player.open(&shell,"Alice");
    auto* back=player.findChild<QPushButton*>("playerBack");
    auto* pass=player.findChild<QPushButton*>("playerClickThrough");
    auto* surface=video->findChild<QWidget*>("D3DVideoSurface");
    Wait([&]{return player.isVisible() && shell.isMinimized() && back->isVisible();});
    const auto work=player.screen()->availableGeometry();
    Check(work.contains(player.geometry()) && !player.mask().isEmpty());
    Check(player.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    Check(!surface->mask().contains(back->geometry().center()));
    Check(player.rect().contains(back->geometry()) && back->width()>85);
    if(const auto dir=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!dir.isEmpty())
        Check(player.grab().save(QDir(dir).filePath("player.png")));
    auto mouse=[&](QEvent::Type type,QPoint point,Qt::MouseButton button,Qt::MouseButtons buttons){
        QMouseEvent event(type,QPointF(surface->mapFromGlobal(point)),QPointF(point),button,buttons,Qt::NoModifier);
        QApplication::sendEvent(surface,&event);
    };
    auto drag=[&](QPoint point,QPoint delta){
        mouse(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton);
        mouse(QEvent::MouseMove,point+delta,Qt::NoButton,Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease,point+delta,Qt::LeftButton,Qt::NoButton);
    };
    drag(player.geometry().center(),work.center()-player.geometry().center());
    Check((player.geometry().center()-work.center()).manhattanLength()<=2);
    const auto original=player.geometry();
    drag(original.bottomRight()-QPoint(5,5),{-60,-30});
    const auto resized=player.geometry();
    Check(resized.width()==original.width()-60 && resized.height()==qRound(resized.width()*9./16));
    if(multipleScreens) {
        Check(QGuiApplication::screens().size()==2);
        auto* left=QGuiApplication::screenAt(QPoint(-1000,350));
        Check(left);
        const auto other=left->availableGeometry();
        Check(other.right()<work.left() && left->devicePixelRatio()!=player.screen()->devicePixelRatio());
        // Drop with the centre in the logical gap beside the scaled screen.
        auto gap=QPoint(other.right()+20,other.center().y());
        Check(!QGuiApplication::screenAt(gap));
        drag(resized.center(),gap-resized.center());
        Check(other.contains(player.geometry()));
        drag(player.geometry().center(),other.center()-player.geometry().center());
        QApplication::processEvents();
        Check(other.contains(player.geometry()) && QGuiApplication::screenAt(player.geometry().center())==left);
    }
    // Windows can relocate the player without sending any of our drag events.
    player.move(player.pos()+QPoint(35,-14));
    QApplication::processEvents();
    const auto relocated=player.geometry();
    Check(relocated!=resized);
    mouse(QEvent::MouseButtonDblClick,relocated.center(),Qt::LeftButton,Qt::LeftButton);
    Wait([&]{return player.isFullScreen();});
    QKeyEvent esc(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
    QApplication::sendEvent(&player,&esc);
    Wait([&]{return !player.isFullScreen();});
    Check(player.geometry()==relocated);
    back->click();
    Check(!player.isVisible() && !shell.isMinimized() && video->window()==&shell && !stops);
    Check(RoomProfile(path).playerGeometry()==relocated);
    QApplication::processEvents();
    player.open(&shell,"Another very long nickname · 12345");
    Check(player.geometry()==relocated && player.findChild<QLabel*>("playerName")->geometry().right()<pass->x());
    Wait([&]{return !back->isVisible();});
    Check(player.isVisible() && shell.isMinimized());
    Check(surface->mask().isEmpty());
    mouse(QEvent::MouseMove,relocated.center(),Qt::NoButton,Qt::NoButton);
    Check(back->isVisible());
    auto fullscreenKey=[&](bool repeat=false){
        const auto mods=Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier;
        QKeyEvent key(QEvent::KeyPress,Qt::Key_F,mods,QString(),repeat);
        QApplication::sendEvent(volume,&key);
    };
    fullscreenKey();
    QApplication::processEvents();
    Check(player.isFullScreen() && !pass->isVisible() && player.mask().isEmpty());
    fullscreenKey(true);
    Check(player.isFullScreen());
    fullscreenKey();
    QApplication::processEvents();
    Check(!player.isFullScreen() && player.geometry()==relocated && pass->isVisible() && !player.mask().isEmpty());
    fullscreenKey();
    back->click();
    QApplication::processEvents();
    Check(!player.isVisible() && !shell.isMinimized() && RoomProfile(path).playerGeometry()==relocated);
    player.open(&shell,"Alice");
    Wait([&]{return player.isVisible() && shell.isMinimized() && back->isVisible();});
    Check(!player.isFullScreen() && player.geometry()==relocated && pass->isVisible());
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    // Only the private desktop gets a native window or test shortcut.
    Check(qEnvironmentVariableIsSet("SCREENSHARE_PRIVATE_TEST_DESKTOP"));
    video->showVideoSurface();
    auto hwnd=reinterpret_cast<HWND>(player.winId());
    auto transparent=[&]{return (GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TRANSPARENT)!=0;};
    auto hitsPlayer=[&]{
        RECT r{};GetWindowRect(hwnd,&r);
        return GetAncestor(WindowFromPoint({(r.left+r.right)/2,(r.top+r.bottom)/2}),GA_ROOT)==hwnd;
    };
    Check(hitsPlayer());
    pass->click();Check(transparent() && !back->isVisible());
    Check(!hitsPlayer());
    fullscreenKey();
    Check(!player.isFullScreen() && transparent());
    SendMessageW(hwnd,WM_HOTKEY,0x5241,MAKELPARAM(MOD_CONTROL|MOD_ALT|MOD_SHIFT,'P'));
    Check(!transparent() && back->isVisible() && hitsPlayer());
    pass->click();Check(transparent());
#endif
    shell.showNormal();
    Wait([&]{return !player.isVisible() && video->window()==&shell;});
    Wait([&]{return !shell.isMinimized() && shell.isVisible();});
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    Check(!transparent());
    // A different window must be able to claim the shortcut as soon as
    // restoring the room cancels click-through.
    const auto other=reinterpret_cast<HWND>(shell.winId());
    Check(RegisterHotKey(other,42,MOD_CONTROL|MOD_ALT|MOD_SHIFT|MOD_NOREPEAT,'P'));
#endif
    QApplication::processEvents();
    player.open(&shell,"Alice");
    Wait([&]{return player.isVisible() && shell.isMinimized() && back->isVisible();});
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    // A conflict must never leave the player locked without an unlock key.
    pass->click();
    Check(!transparent() && back->isVisible() && hitsPlayer());
    Check(UnregisterHotKey(other,42));
    pass->click();
    Check(transparent() && !hitsPlayer());
    SendMessageW(hwnd,WM_HOTKEY,0x5241,MAKELPARAM(MOD_CONTROL|MOD_ALT|MOD_SHIFT,'P'));
    Check(!transparent() && back->isVisible() && hitsPlayer());
#endif
    player.findChild<QPushButton*>("playerStop")->click();
    Wait([&]{return stops==1;});
    Check(!player.isVisible());
    Wait([&]{return !shell.isMinimized();});
}
static void CheckFrameWakeup(QtRoomSession& viewer) {
    // Hold the UI thread across several decoded frames. Only one queued
    // callback should deliver the newest one, without running any Qt timers.
    struct Calls final : QObject {
        int count = 0;
        bool eventFilter(QObject*,QEvent* event) override {
            if(event->type()==QEvent::MetaCall)++count;
            return false;
        }
    } calls;
    viewer.installEventFilter(&calls);
    for(int burst=0;burst<2;++burst) {
        const auto before=viewer.frameStatistics();
        const auto deadline=std::chrono::steady_clock::now()+2s;
        while(viewer.frameStatistics().received<before.received+3) {
            Check(std::chrono::steady_clock::now()<deadline);
            std::this_thread::sleep_for(2ms);
        }
        const auto queued=viewer.frameStatistics();
        Check(queued.pending==1 && queued.replaced>=before.replaced+2 && queued.delivered==before.delivered);
        QCoreApplication::sendPostedEvents(&viewer,QEvent::MetaCall);
        Check(calls.count==burst+1 && viewer.frameStatistics().delivered==before.delivered+1);
    }
}
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
#include "RoomPerformance.h"
#endif
static QJsonObject MeasureFrameHandoff(QtRoomSession& viewer) {
    std::vector<uint64_t> waits;
    auto present=viewer.frameReady;
    viewer.frameReady=[&](auto frame){
        waits.push_back(viewer.frameStatistics().lastWaitUs.value());
        present(std::move(frame));
    };
    // Run the normal Qt dispatcher instead of the test's 1 ms polling loop.
    QEventLoop loop;
    const auto before=viewer.frameStatistics();
    QTimer::singleShot(3000,&loop,&QEventLoop::quit);
    loop.exec();
    viewer.frameReady=present;
    const auto after=viewer.frameStatistics();
    Check(!waits.empty() && after.delivered-before.delivered==waits.size());
    std::sort(waits.begin(),waits.end());
    return {{"delivered",int(waits.size())},{"replaced",int(after.replaced-before.replaced)},
            {"medianUs",qint64(waits[waits.size()/2])},{"p95Us",qint64(waits[(95*waits.size()-1)/100])}};
}
static void CheckRoomNotifications() {
    using Event = RoomNotifications::Event;
    RoomNotifications sounds;
    bool enabled = false;
    QList<Event> events;
    sounds.enabled = [&]{ return enabled; };
    sounds.play = [&](Event event){ events.append(event); };
    const auto at = RoomNotifications::Clock::now();
    sounds.roster({"a"}, true, at);
    sounds.roster({"a","b"}, false, at+1s);
    sounds.audience({"a"}, at+1s);
    enabled = true;
    sounds.roster({"b","a"}, false, at+2s);
    sounds.audience({"a"}, at+2s);
    sounds.roster({"b","c"}, true, at+3s); // reconnect snapshot
    Check(events.isEmpty());
    sounds.roster({"b","c","d"}, false, at+4s);
    sounds.audience({"a","d"}, at+4100ms); // join + auto-watch
    sounds.roster({"b","c"}, false, at+5s);
    sounds.audience({}, at+5s);
    sounds.audience({"b"}, at+6s);
    sounds.request("b",1,at+6100ms); // control takes priority
    sounds.request("b",1,at+8s); // same prompt on a later poll
    sounds.request({},0,at+9s);
    sounds.request("b",1,at+10s);
    enabled = false;
    sounds.roster({}, false, at+11s);
    const QList<Event> expected{Event::Joined,Event::Left,Event::Watching,Event::Control,Event::Control};
    Check(events==expected);
}

static void SharedRoomsScenario(const QUrl& origin,bool verifyPresentation,bool hostHandoff,QJsonObject& metrics) {
    CheckRoomNotifications();
    RoomStillPrivacy();
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    {
        auto gpu=std::make_shared<D3dVideoDevice>();
        std::vector<uint8_t> pixels(320*180*3/2,128);
        for(int y=0;y<180;++y)std::fill_n(pixels.begin()+y*320,160,64);
        RetainedRoomGpuFrame frame(gpu->UploadNv12(320,180,pixels));
        const auto poster=frame.thumbnail(112,62);
        Check(poster && poster->width()==112 && poster->height()==62 &&
            std::abs(int(poster->DataY()[10])-64)<=1 && std::abs(int(poster->DataY()[100])-128)<=1 &&
            gpu->scalingCount()==1 && gpu->readbackCount()==1);
    }
#endif
    QTemporaryDir profiles;
    Check(profiles.isValid());
    auto blairPad=std::make_shared<RecordingGamepadSink>();
    auto blairDesktop=std::make_shared<DesktopInputEvidence>();
    auto blairTarget=std::make_shared<screenshare::input::DesktopTargetState>();
    blairTarget->Publish({1,0,0,0,0,320,180}); // Initial display for the recording input sink.
    auto app = [&](const QString& name) {
        const auto path = profiles.filePath(name + ".ini");
        RoomProfile profile(path); Check(profile.saveNickname(name));
        const auto art=qEnvironmentVariable(name=="Alice"?"SCREENSHARE_ROOM_DEMO_GAME":"SCREENSHARE_ROOM_DEMO_EDITOR");
        auto sample=art.isEmpty()?nullptr:roomPreview::source(art);
        Check(art.isEmpty() || sample);
        auto createRuntime = [name,blairPad,blairTarget,blairDesktop,factory=Factory(std::make_shared<proof::AudioEvidence>(),QSize(320,180),{},{},{},sample)](WindowsRoomRuntimeOptions options) {
            if(name=="Blair")options.inputSink=std::make_shared<screenshare::input::DesktopSink>(blairTarget,blairPad,
                [blairDesktop](auto,uint8_t){return std::make_unique<RecordingDesktopDevice>(blairDesktop);});
            else if(name!="Casey")options.inputSink=std::make_shared<RecordingGamepadSink>();
            options.useDefaultStun=false;
            return factory(std::move(options));
        };
        bool enumerate=false;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        enumerate=name=="Blair" || name=="Alice"; // Exercise the Windows source picker against a separate, owned test window.
#endif
        auto window = std::make_unique<RoomApplication>(origin,createRuntime,true,path,enumerate);
        window->show(); return window;
    };
    if (!hostHandoff) {
        RoomApplication sample(origin, Factory(std::make_shared<proof::AudioEvidence>()), true,
                               profiles.filePath("create-layout.ini"), false, true);
        sample.show();
        auto& shell = sample.window();
        auto* browser = sample.browser();
        auto* open = sample.home()->findChild<QPushButton*>("HomePrimary");
        open->click();
        auto dialog = [&] { return sample.home()->findChild<QDialog*>("CreateRoomDialog"); };
        Check(dialog() && dialog()->isVisible() && !dialog()->isWindow());
        Wait([&]{ return browser->supportsSharedRooms() && dialog()->isVisible(); });
        Wait([&]{ return browser->directory().status().phase==screenshare::room::qt::RoomDirectory::Phase::Ready; });
        Check(sample.home()->isVisible() && !browser->isVisible());
        auto* panel = dialog()->findChild<QWidget*>("SessionPopupPanel");
        auto* name = panel->findChild<QLineEdit*>("roomName");
        auto* password = panel->findChild<QLineEdit*>("roomPassword");
        auto* capacity = panel->findChild<QSpinBox*>("createPeopleLimit");
        auto* viewers = browser->findChild<QSpinBox*>("createViewerLimit");
        auto* create = panel->findChild<QPushButton*>("createV2Room");
        auto* visibility = panel->findChild<QWidget*>("RoomVisibility");
        auto* choices = visibility->findChild<QButtonGroup*>();
        auto* close = panel->findChild<QPushButton*>("closeCreateRoom");
        auto* more = panel->findChild<QPushButton*>("increasePeople");
        auto* less = panel->findChild<QPushButton*>("decreasePeople");
        Check(create && create->isEnabled() && name->isVisible() && password->isVisible());
        Check(capacity && capacity->value()==5 && viewers->value()==4);
        more->click(); Check(capacity->value()==6 && viewers->value()==5);
        capacity->setValue(64); Check(!more->isEnabled() && viewers->value()==63);
        capacity->setValue(2); Check(!less->isEnabled() && viewers->value()==1);
        capacity->setValue(5);
        name->setText("Friday games");
        const auto output = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");
        for (auto size : {QSize(1486,966), QSize(740,600), QSize(1000,820)}) {
            shell.resize(size);
            QApplication::processEvents();
            const auto position = [&](QWidget* w){ return QRect(w->mapTo(&shell,QPoint()),w->size()); };
            const auto card = position(panel);
            if (!output.isEmpty()) {
                QDir().mkpath(output);
                Check(shell.grab().save(QDir(output).filePath(QString("create-shared-%1.png").arg(size.width()))));
            }
            Check(dialog()->geometry()==sample.home()->rect());
            Check(card.width()==520 && std::abs(card.center().x()-shell.width()/2)<=2);
            Check(std::abs(card.center().y()-position(sample.home()).center().y())<=2);
            Check(card.contains(position(close)) && card.contains(position(create)));
            Check(position(name).left()==position(password).left() && position(create).right()==position(password).right());
            Check(position(create).top()>position(password).bottom() && position(create).top()-position(password).bottom()<=32);
            Check(position(name).top()==position(capacity).top() && capacity->width()<=140);
            Check(name->text()=="Friday games" && capacity->value()==5);
        }
        choices->button(1)->click();
        Check(!browser->findChild<QCheckBox*>("publicRoom")->isChecked());
        Check(panel->findChild<QLabel*>("FormHint")->text()=="Invite only");
        name->clear(); create->click();
        Check(dialog() && !panel->findChild<QLabel*>("browserError")->text().isEmpty() && !browser->inRoom());
        name->setText("Friday games");
        password->setText("sample");
        password->findChild<QAction*>("togglePasswordVisibility")->trigger();
        close->click();
        Check(!dialog() && sample.home()->isVisible() && password->text().isEmpty());
        sample.home()->findChild<QPushButton*>("HomeSecondary")->click();
        QApplication::processEvents();
        auto* invite = sample.home()->findChild<QDialog*>("JoinRoomDialog");
        Check(invite && invite->isVisible() && !browser->isVisible() && !create->isVisible());
        auto* reference = invite->findChild<QLineEdit*>("roomInvite");
        auto* paste = reference->findChild<QPushButton*>("pasteInvite");
        Check(paste && paste->isVisible() && reference->rect().contains(paste->geometry()));
        Check(reference->width()-reference->textMargins().right() <= paste->x()+2);
        Check(shell.focusWidget()==reference);
        QKeyEvent tabToPaste(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);
        QApplication::sendEvent(reference,&tabToPaste);
        Check(shell.focusWidget()==paste);
        reference->setFocus();
        reference->setText("https://invalid.example/");
        invite->findChild<QPushButton*>("joinWithPassword")->click();
        Check(!browser->inRoom() && !invite->findChild<QLabel*>("browserError")->text().isEmpty());
        QKeyEvent dismiss(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
        QApplication::sendEvent(reference,&dismiss);
        Check(!invite->isVisible());
        open->click(); QApplication::processEvents();
        Check(dialog() && password->echoMode()==QLineEdit::Password && name->text()=="Friday games");
        Check(choices->button(1)->isChecked() && create->isVisible());
        password->setFocus();
        QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
        QApplication::sendEvent(password,&escape);
        Check(!dialog() && sample.home()->isVisible());
        open->click(); QApplication::processEvents();
        auto press = [&](QPoint point) {
            QMouseEvent event(QEvent::MouseButtonPress,point,dialog()->mapToGlobal(point),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(dialog(),&event);
        };
        press(dialog()->findChild<QWidget*>("SessionPopupPanel")->pos()+QPoint(16,16));
        Check(dialog() && dialog()->isVisible());
        press(QPoint(8,8));
        Check(!dialog() && sample.home()->isVisible());
        open->click(); QApplication::processEvents();
        create->click();
        Check(browser->inRoom() && !create->isEnabled());
        dialog()->reject();
        Wait([&]{return !browser->inRoom();});
        Check(!dialog() && sample.home()->isVisible());
        open->click(); QApplication::processEvents();
        password->setText("sample");
        password->setFocus();
        QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
        QApplication::sendEvent(password,&enter);
        Check(browser->inRoom());
        Check(dialog() && !create->isEnabled());
        Wait([&]{ auto* share=shell.findChild<QPushButton*>("shareRoomScreen"); return share && share->isEnabled() && share->isVisible(); });
        Check(!dialog() && !sample.home()->isVisible() && password->text().isEmpty());
        Wait([&]{ return !browser->directory().running(); });
        RoomApplication guest(origin, Factory(std::make_shared<proof::AudioEvidence>()), true,
                              profiles.filePath("invite-guest.ini"), false, true);
        guest.show();
        Wait([&]{return guest.browser()->supportsSharedRooms();});
        shell.findChild<QPushButton*>("copySharedRoomInvite")->click();
        auto* joinCard=guest.home()->findChild<QPushButton*>("HomeSecondary");
        auto* search=guest.home()->findChild<QLineEdit*>("roomSearch");
        search->setText("Friday");
        joinCard->click();
        auto* popup=guest.home()->findChild<QDialog*>("JoinRoomDialog");
        auto* join=popup->findChild<QPushButton*>("joinWithPassword");
        auto* link=popup->findChild<QLineEdit*>("roomInvite");
        auto* pasteLink=link->findChild<QPushButton*>("pasteInvite");
        pasteLink->click();
        Check(link->text().startsWith("screenshare://room/v3/") && link->selectedText()==link->text());
        Check(guest.window().focusWidget()==link);
        QApplication::sendEvent(link,&enter);
        auto* secret=popup->findChild<QLineEdit*>("joinPassword");
        Wait([&]{return secret->isVisible() && join->isEnabled();});
        Check(guest.home()->isVisible() && !guest.browser()->isVisible() && !link->isVisible() && !pasteLink->isVisible());
        secret->setText("wrong");
        join->click();
        Wait([&]{return join->isEnabled() && popup->findChild<QLabel*>("browserError")->text().contains("Incorrect");});
        Check(secret->text().isEmpty());
        secret->setText("sample");
        QApplication::sendEvent(secret,&enter);
        Wait([&]{auto* leave=guest.window().findChild<QPushButton*>("leaveSharedRoom");return leave && leave->isVisible();});
        Check(!guest.home()->findChild<QDialog*>("JoinRoomDialog"));
        guest.window().findChild<QPushButton*>("leaveSharedRoom")->click();
        Wait([&]{return !guest.browser()->inRoom() && guest.home()->isVisible();});
        Check(search->text()=="Friday");
        guest.window().close(); Wait([&]{return guest.finished();});
        shell.findChild<QPushButton*>("leaveSharedRoom")->click();
        Wait([&]{return !browser->inRoom() && sample.home()->isVisible();});
        open->setFocus(); open->click(); QApplication::processEvents();
        Check(shell.focusWidget()==name);
        for (int i=0;i<12;++i) {
            QKeyEvent next(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);
            QApplication::sendEvent(shell.focusWidget(), &next);
            Check(dialog()->isAncestorOf(shell.focusWidget()));
        }
        dialog()->reject();
        Check(shell.focusWidget()==open);
        if (const auto path=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !path.isEmpty()) {
            Wait([&]{return browser->directory().status().phase==screenshare::room::qt::RoomDirectory::Phase::Ready;});
            shell.resize(1000,670);
            sample.home()->setPushedRooms({
                {"demo-1","Friday games",2,false,0,true,"Alice",4},
                {"demo-2","Watch party",3,true,0,true,"Blair",7},
                {"demo-3","Co-op night",1,false,0,true,"Casey",5},
                {"demo-4","Study room",2,false,0,false,"Sam",2,HomeActiveRoom::Availability::Full},
                {"demo-5","Design review",0,false,0,true,"",3}
            },{},true);
            QApplication::processEvents();
            Check(shell.grab().save(QDir(path).filePath("quick-actions.png")));
        }
        shell.close(); Wait([&]{return sample.finished();});
    }
    auto alice = app("Alice"), blair = app("Blair"), casey = app("Casey");
    auto button = [](RoomApplication& app,const char* name){ return app.window().findChild<QPushButton*>(name); };
    auto create = button(*alice,"createV2Room");
    Wait([&]{return create->text()=="Create room";}); create->click();
    Wait([&]{return button(*alice,"shareRoomScreen") && button(*alice,"shareRoomScreen")->isEnabled();});
    Wait([&]{return !blair->browser()->directory().status().rooms.empty();});
    const auto id = blair->browser()->directory().status().rooms.front().id;
    Check(IsSharedRoomId(id));
    if (!hostHandoff) {
        RoomApplication guest(origin, Factory(std::make_shared<proof::AudioEvidence>()),true,
                              profiles.filePath("list-guest.ini"),false,true);
        guest.show();
        Wait([&]{return guest.home()->findChild<QFrame*>("HomeRoomRow")!=nullptr;});
        auto* home = guest.home();
        auto* row = home->findChild<QFrame*>("HomeRoomRow");
        Check(row->findChild<QLabel*>("HomeViewerCount")->text()=="1 / 5");
        if (const auto path=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !path.isEmpty()) {
            Check(guest.window().grab().save(QDir(path).filePath("shared-home.png")));
        }
        row->findChild<QPushButton*>("HomeTinyButton")->click();
        Wait([&]{return button(guest,"leaveSharedRoom") && button(guest,"leaveSharedRoom")->isVisible();});
        button(guest,"leaveSharedRoom")->click();
        Wait([&]{return !guest.browser()->inRoom() && home->isVisible();});
        Check(!home->findChild<QDialog*>("JoinRoomDialog"));
        home->findChild<QPushButton*>("HomeSecondary")->click();
        auto* popup=home->findChild<QDialog*>("JoinRoomDialog");
        popup->findChild<QLineEdit*>("roomInvite")->setText(id);
        popup->findChild<QPushButton*>("joinWithPassword")->click();
        Check(guest.browser()->inRoom());
        popup->reject();
        Wait([&]{return !guest.browser()->inRoom();});
        Check(home->isVisible() && !guest.browser()->isVisible());
        guest.window().close(); Wait([&]{return guest.finished();});
    }
    for (auto* participant : {blair.get(),casey.get()}) {
        participant->browser()->OpenJoin(participant==casey.get()?MakeRoomLink(id):id);
        button(*participant,"joinV2Room")->click();
        Wait([&]{return button(*participant,"shareRoomScreen") && button(*participant,"shareRoomScreen")->isVisible();});
    }
    auto media = [](RoomApplication& app,bool publishing) -> RoomSessionWindow* {
        for (auto* widget : app.window().findChildren<QWidget*>("RoomSession")) {
            auto* session = dynamic_cast<RoomSessionWindow*>(widget);
            if (session && session->session().status().host == publishing) return session;
        }
        return nullptr;
    };
    Check(!media(*alice,true) && !media(*casey,false));
    auto showPeople=[&](RoomApplication& app) {
        auto* toggle=button(app,"toggleSharedRoomPeople");
        if (toggle->isVisible() && !toggle->isChecked()) toggle->click();
    };
    auto tabsFor=[](RoomApplication& app){return app.window().findChild<QTabWidget*>("SessionSettingsTabs");};
    auto sections=[](QTabWidget* tabs){
        QStringList names;for(int i=0;i<tabs->count();++i)names.append(tabs->tabText(i));return names;
    };
    auto openSettings=[&](RoomApplication& app,QStringList expected,const QString& selected){
        const auto gears=app.window().findChildren<QPushButton*>("openSessionSettings");
        Check(gears.size()==1 && gears.first()->isVisible() && gears.first()->isEnabled());gears.first()->click();
        auto* tabs=tabsFor(app);auto* overlay=app.window().findChild<QWidget*>("SessionSettingsOverlay");
        Wait([&]{return tabs->isVisible() && overlay->findChild<QWidget*>("SessionSettings")->x()==overlay->width()-qMin(520,overlay->width());});
        Check(sections(tabs)==expected && tabs->tabText(tabs->currentIndex())==selected && tabs->tabBar()->isVisible()==(expected.size()>1));
        return tabs;
    };
    auto closeSettings=[&](RoomApplication& app){
        button(app,"sessionSettingsBack")->click();
        Wait([&]{return !tabsFor(app)->isVisible();});
    };
    auto checkHost=[&](RoomApplication& app,const QString& name,bool moderator,int others) {
        showPeople(app);
        Wait([&]{
            int badges=0, menus=0;
            for (auto* badge:app.window().findChildren<QLabel*>("roomHostBadge")) if (badge->isVisible()) {
                if (!badge->parentWidget()->findChild<QLabel*>("memberName")->toolTip().startsWith(name)) return false;
                ++badges;
            }
            for (auto* menu:app.window().findChildren<QPushButton*>("memberOptions")) menus+=menu->isVisible();
            return badges==1 && menus==(moderator?others:0) && sections(tabsFor(app)).contains("Room")==moderator;
        });
    };
    checkHost(*alice,"Alice",true,2); checkHost(*casey,"Alice",false,2);
    for(auto* activity:casey->window().findChildren<QLabel*>("memberActivity"))
        Check(activity->text()=="In room" && activity->accessibleName()=="In room");
    Check(!button(*casey,"openSessionSettings")->isVisible());
    auto* idleSettings=openSettings(*alice,{"Room"},"Room");
    auto* nameField=idleSettings->findChild<QLineEdit*>("sharedRoomName");auto* savePolicy=button(*alice,"saveSharedRoomSettings");
    const auto originalName=nameField->text();nameField->setText("Friday screens");Check(savePolicy->isEnabled());
    // Global preferences remain a separate top-bar destination. Returning keeps this local draft.
    button(*alice,"TitleSettings")->click();
    auto* prefs=alice->window().findChild<QWidget*>("ProfilePreferences");Check(prefs && prefs->isVisible() && !idleSettings->isVisible());
    button(*alice,"preferencesBack")->click();Check(idleSettings->isVisible() && nameField->text()=="Friday screens");
    savePolicy->click();Wait([&]{return !idleSettings->isVisible() && casey->window().findChild<QLabel*>("SessionTitle")->text()=="Friday screens";});
    openSettings(*alice,{"Room"},"Room");nameField->setText(originalName);savePolicy->click();
    Wait([&]{return !idleSettings->isVisible() && casey->window().findChild<QLabel*>("SessionTitle")->text()==originalName;});
    const auto previews=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");
    if(!previews.isEmpty())QDir().mkpath(previews);
    auto checkRoundedMenu=[](QMenu* menu){
        Check(menu->mask().isEmpty());
        const auto shot=menu->grab();const auto image=shot.toImage();
        const int radius=qCeil(8*shot.devicePixelRatio());
        for(bool right:{false,true})for(bool bottom:{false,true}){
            auto pixel=[&](int x,int y){return image.pixelColor(right?image.width()-1-x:x,bottom?image.height()-1-y:y);};
            Check(pixel(0,0).alpha()==0);
            bool softened=false,stroke=false;
            for(int y=0;y<radius;++y)for(int x=0;x<radius;++x){
                const auto color=pixel(x,y);
                softened|=color.alpha()>0 && color.alpha()<255;
                stroke|=color.alpha()>=180 && color.green()>55;
            }
            Check(softened && stroke);
        }
    };
    auto checkMenuPadding=[](QMenu* menu){
        auto* body=menu->findChild<QWidget*>("roomInputMenuBody");Check(body);
        for(auto* target:{body,static_cast<QWidget*>(menu)}){
            const QPoint at=target==body?QPoint(3,3):QPoint(1,1);
            for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
                QMouseEvent e(type,QPointF(at),QPointF(target->mapToGlobal(at)),Qt::LeftButton,
                    type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(target,&e);
                Check(menu->isVisible());
            }
        }
    };
    auto openRemoval=[&](RoomApplication& app,const QString& name) {
        QPushButton* options=nullptr;
        for (auto* opt:app.window().findChildren<QPushButton*>("memberOptions"))
            if (opt->isVisible() && opt->accessibleName().endsWith(name)) options=opt;
        Check(options && options->menu());
        auto* menu=options->menu(); menu->popup(options->mapToGlobal(QPoint(0,options->height())));
        Check(menu->isVisible()); auto* remove=menu->findChild<QAction*>("removeMember"); Check(remove && remove->isEnabled());
        Check(menu->actionGeometry(remove).left()>=10);
        checkRoundedMenu(menu);
        if(!previews.isEmpty())Check(menu->grab().save(QDir(previews).filePath("shared-room-remove-menu.png")));
        menu->hide(); remove->trigger();
        for(auto* dialog:app.window().findChildren<QDialog*>("roomRemoveConfirmation"))if(dialog->isVisible())return dialog;
        throw std::runtime_error("Missing member removal confirmation");
    };
    auto confirmRemoval=[&](RoomApplication& app,const QString& name,bool confirm) {
        auto* dialog=openRemoval(app,name);
        if (confirm) dialog->findChild<QPushButton*>("confirmViewerRemoval")->click(); else dialog->reject();
    };
    confirmRemoval(*alice,"Casey",false); Check(casey->browser()->inRoom());
    if (!previews.isEmpty()) {
        Wait([&]{return alice->window().findChildren<QPushButton*>("memberOptions").size()==3;});
        alice->window().resize(1024,720); QApplication::processEvents(); QDir().mkpath(previews);
        Check(alice->window().grab().save(QDir(previews).filePath("shared-room-lobby.png")));
    }
    auto clickWithMouse=[](QPushButton* target){
        target->setFocus(Qt::MouseFocusReason);
        const QPointF at(target->rect().center()),global(target->mapToGlobal(at.toPoint()));
        QMouseEvent down(QEvent::MouseButtonPress,at,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QMouseEvent up(QEvent::MouseButtonRelease,at,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(target,&down);QApplication::sendEvent(target,&up);
    };
    auto publish = [&](RoomApplication& app) {
        auto* opener=button(app,"shareRoomScreen");clickWithMouse(opener);
        QPushButton* choose=nullptr;
        for(auto* candidate:app.window().findChildren<QPushButton*>("confirmSourceSelection"))
            if(candidate->isVisible())choose=candidate;
        Check(choose && choose->isEnabled());clickWithMouse(choose);
        Wait([&]{auto* panel=media(app,true); return panel && panel->session().status().phase==RoomPhase::Active;});
        Check(!opener->property("showKeyboardFocus").toBool());
        return QString::fromStdString(media(app,true)->session().status().peerId);
    };
    auto watch = [&](RoomApplication& app,const QString& id) {
        QPushButton* button=nullptr; auto* compact=app.window().findChild<QPushButton*>("roomScreenPicker");
        Wait([&]{
            for (auto* option:app.window().findChildren<QPushButton*>("watchMember"))
                if (option->property("peer")==id && (option->isVisible() || compact->isVisible()) && option->isEnabled()) button=option;
            return button!=nullptr;
        });
        for (auto* label:button->findChildren<QLabel*>()) if (label->isVisible()) {
            const QRect child(label->mapTo(button,QPoint()),label->size());
            Check(button->rect().contains(child));
        }
        if(!button->isChecked() && button->isVisible())button->click();
        else if(!button->isChecked()) {
            auto* menu=compact->menu();menu->popup(compact->mapToGlobal(QPoint()));
            QAction* choice=nullptr;for(auto* action:menu->actions())if(action->data()==id)choice=action;
            Check(choice && choice->isEnabled());menu->hide();choice->trigger();
        }
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        // An occluded DXGI swap chain is allowed to skip presentation. Put
        // the viewer being observed in front of the other two test windows.
        app.window().raise(); app.window().activateWindow();
#endif
        try { Wait([&]{
            auto* panel=media(app,false);
            if (!panel || panel->session().frameStatistics().received<3) return false;
            if (verifyPresentation) {
                auto* video=dynamic_cast<VideoFrameWidget*>(panel->findChild<QWidget*>("roomVideo"));
                if (!video || video->presentedFrameCount()<3) return false;
            }
            const auto status=panel->session().status();
            return std::any_of(status.members.begin(),status.members.end(),[&](const auto& m){return m.host && QString::fromStdString(m.peerId)==id;});
        }); } catch (...) {
            for (auto* participant:{alice.get(),blair.get(),casey.get()}) for (const bool publishing:{true,false}) {
                auto* panel=media(*participant,publishing); if (!panel) continue;
                auto s=panel->session().status();
                std::cerr<<(publishing?"publisher":"viewer")<<" phase="<<int(s.phase)<<" peers="<<s.activePeers
                    <<" capture="<<int(s.stream.capture.state)<<"/"<<int(s.stream.capture.failure)
                    <<" received="<<panel->session().frameStatistics().received;
                if (auto* video=dynamic_cast<VideoFrameWidget*>(panel->findChild<QWidget*>("roomVideo"))) {
                    auto p=video->presentationStats();
                    std::cerr<<" visible="<<video->isVisible()<<" enqueued="<<p.enqueuedFrames
                        <<" presented="<<p.presentedFrames<<" outcome="<<int(p.renderer.outcome)<<" errors="<<p.presentErrors;
                }
                std::cerr<<'\n';
            }
            throw;
        }
    };
    auto snapshot=[&](RoomApplication& app,const QString& filename) {
        auto* panel=media(app,false); Check(panel);
        auto original=panel->session().frameReady;
        std::optional<screenshare::Nv12VideoFrame> frame;
        panel->session().frameReady=[&](auto decoded){
            if (!frame) frame=decoded;
            if (original) original(std::move(decoded));
        };
        try { Wait([&]{return frame.has_value();}); }
        catch (...) { panel->session().frameReady=original; throw; }
        panel->session().frameReady=original;
        auto* video=panel->findChild<QWidget*>("roomVideo"); Check(video && video->isVisible());
        Check(roomPreview::save(app.window(),*video,*frame,QDir(previews).filePath(filename)));
    };
    auto roomPage=[](RoomApplication& app){
        auto* stack=app.window().findChild<QStackedWidget*>("AppPageStack");
        auto* page=dynamic_cast<SharedRoomPage*>(stack->currentWidget());
        Check(page);
        return page;
    };
    auto* shortcuts=roomPage(*casey);
    shortcuts->shortcut(GlobalShortcuts::Share,true);
    auto* draftSource=casey->window().findChild<QDialog*>("SourcePickerDialog");Check(draftSource && draftSource->isVisible());
    const auto a=publish(*alice);
    {
        alice->window().activateWindow();Wait([&]{return QApplication::activeWindow()==&alice->window();});
        auto* share=button(*alice,"shareRoomScreen");auto* viewers=button(*alice,"roomAudience");
        share->setFocus(Qt::MouseFocusReason);Check(share->hasFocus());
        auto background=[](QPushButton* b){
            const auto shot=b->grab();const int inset=qRound(5*shot.devicePixelRatio());
            return shot.toImage().pixelColor(inset,inset);
        };
        const auto shareIdle=background(share),viewersIdle=background(viewers);
        auto tab=[](QWidget* from,bool back){
            QKeyEvent key(QEvent::KeyPress,back?Qt::Key_Backtab:Qt::Key_Tab,back?Qt::ShiftModifier:Qt::NoModifier);
            QApplication::sendEvent(from,&key);
        };
        tab(share,false);
        Check(viewers->hasFocus() && background(viewers)!=viewersIdle);
        tab(viewers,true);
        Check(share->hasFocus() && background(share)!=shareIdle && background(viewers)==viewersIdle);
        // Click the keyboard-focused opener, then dismiss the chooser. Restoring
        // focus must not leave the keyboard tint on the opener.
        clickWithMouse(share);
        auto* picker=alice->window().findChild<QDialog*>("SourcePickerDialog");
        Check(picker && picker->isVisible());picker->reject();
        Wait([&]{return share->hasFocus();});Check(background(share)==shareIdle);
    }
    auto* ownScreen=media(*alice,true);
    Check(ownScreen->findChild<QLabel*>("HostSourcePreview")->isVisible() && !ownScreen->inputControls()->isVisible());
    Wait([&]{return casey->window().findChildren<QPushButton*>("watchMember").size()==1;});
    Check(draftSource->isVisible() && !media(*casey,false));draftSource->reject();
    for(auto* participant:{blair.get(),casey.get()})Wait([&]{auto* v=media(*participant,false);return v && v->session().frameStatistics().received>=3;});
    // Measure the visible artwork and glyphs, not just the button rectangles.
    auto alignedPair=[](QPushButton* button,int minGap){
        auto shot=button->grab();const qreal scale=shot.devicePixelRatio();const auto image=shot.toImage();
        QRect icon,label;bool gap=false;
        for(int x=qRound(4*scale);x<image.width()-qRound(4*scale);++x) {
            QRect column;
            for(int y=qRound(5*scale);y<image.height()-qRound(5*scale);++y) {
                const auto color=image.pixelColor(x,y);
                if(color.red()>90 && color.green()>120 && color.blue()>100)column|=QRect(x,y,1,1);
            }
            if(column.isEmpty()){if(!icon.isEmpty())gap=true;continue;}
            (gap?label:icon)|=column;
        }
        Check(!icon.isEmpty() && !label.isEmpty() && label.left()-icon.right()-1>=minGap*scale &&
            std::abs(QRectF(icon).center().y()-QRectF(label).center().y())<=2*scale);
    };
    alignedPair(button(*alice,"shareRoomScreen"),7);alignedPair(button(*casey,"shareRoomScreen"),7);
    auto audience=[&](RoomApplication& app,const QStringList& names){
        auto* count=button(app,"roomAudience"); Check(count && count->isVisible());
        auto* list=count->findChild<QMenu*>()->findChild<QListWidget*>("roomAudienceNames");Check(list);
        Wait([&]{
            if(count->text()!=QString::number(names.size())) return false;
            QStringList actual;for(int i=0;i<list->count();++i)actual.append(list->item(i)->text());
            return actual==(names.isEmpty()?QStringList{"No viewers yet"}:names);
        });
    };
    auto tileCount=[&](RoomApplication& app,const QString& peer,int count){
        Wait([&]{for(auto* tile:app.window().findChildren<QPushButton*>("watchMember"))if(tile->property("peer")==peer)
            return tile->accessibleDescription().endsWith(QString("%1 %2").arg(count).arg(count==1?"viewer":"viewers"));return false;});
    };
    audience(*alice,{"Blair","Casey"});tileCount(*casey,a,2);
    // A decoded poster fills the icon; the outlined monitor fallback has
    // transparent corners. Check the actual artwork exposed by the switcher.
    auto* artworkMenu=button(*casey,"roomScreenPicker")->menu();
    auto hasArtwork=[](QMenu* artworkMenu,const QString& id){
        QMetaObject::invokeMethod(artworkMenu,"aboutToShow",Qt::DirectConnection);
        for(auto* option:artworkMenu->actions())if(option->data()==id){
            const auto icon=option->icon().pixmap(64,64).toImage();
            return !icon.isNull() && icon.pixelColor(0,0).alpha()==255;
        }
        return false;
    };
    Wait([&]{return hasArtwork(artworkMenu,a);});
    auto* audienceButton=button(*alice,"roomAudience");auto* audienceMenu=audienceButton->findChild<QMenu*>();
    alignedPair(audienceButton,4);
    audienceButton->click();
    auto* audienceList=audienceMenu->findChild<QListWidget*>("roomAudienceNames");
    Check(audienceList->isVisible() && audienceList->item(1)->text()=="Casey");audienceList->setCurrentRow(1);
    auto verifyAudienceLayout=[&](QMenu* menu,QListWidget* names){
        auto* access=menu->findChild<QToolButton*>("audienceCapability");Check(access && access->isVisible());
        auto box=[&](QWidget* w){return QRect(w->mapTo(menu,QPoint()),w->size());};
        Check(box(names).bottom()<box(access).top() && menu->rect().contains(box(access)));
        checkRoundedMenu(menu);
    };
    verifyAudienceLayout(audienceMenu,audienceList);
    checkMenuPadding(audienceMenu);Check(audienceList->currentRow()==1);
    // A deliberate stop must survive the server's updated roster and media teardown.
    for(auto* tile:casey->window().findChildren<QPushButton*>("watchMember"))if(tile->isChecked())tile->click();
    Wait([&]{return !media(*casey,false);});
    audience(*alice,{"Blair"});tileCount(*casey,a,1);
    for(auto* choice:audienceMenu->findChildren<QToolButton*>("audienceCapability"))Check(!choice->isVisible());
    audienceMenu->hide();audienceButton->click();
    verifyAudienceLayout(audienceMenu,audienceList);
    if(!previews.isEmpty())Check(audienceMenu->grab().save(QDir(previews).filePath("shared-room-one-viewer.png")));
    audienceMenu->hide();
    const auto b=publish(*blair);
    Wait([&]{return casey->window().findChildren<QPushButton*>("watchMember").size()==2;});
    Check(!media(*casey,false)); // Multiple remote sources require a choice.
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    // Casey has never watched Blair, who is watching Alice. Neither pane
    // displays Blair's local preview. Both cards must still have artwork.
    Wait([&]{return hasArtwork(artworkMenu,b);});
    auto roomStill=[&]{
        QMetaObject::invokeMethod(artworkMenu,"aboutToShow",Qt::DirectConnection);
        for(auto* action:artworkMenu->actions())if(action->data()==b){
            const auto sizes=action->icon().availableSizes();
            if(!sizes.isEmpty() && sizes.front().width()<=96 && sizes.front().height()<=64)
                return action->icon().pixmap(sizes.front()).toImage();
        }
        return QImage{};
    };
    const auto originalStill=roomStill();Check(!originalStill.isNull());
    Check(!media(*casey,false));
    {
        auto late=app("Late viewer");
        Wait([&]{return late->browser()->supportsSharedRooms();});
        late->browser()->OpenJoin(id);button(*late,"joinV2Room")->click();
        Wait([&]{return button(*late,"roomScreenPicker") && late->window().findChildren<QPushButton*>("watchMember").size()==2;});
        auto* menu=button(*late,"roomScreenPicker")->menu();
        Wait([&]{return hasArtwork(menu,a) && hasArtwork(menu,b);});
        Check(!media(*late,false));
        button(*late,"leaveSharedRoom")->click();Wait([&]{return !late->browser()->inRoom();});
    }
#endif
    auto selectOwn=[&](RoomApplication& app){
        auto* compact=button(app,"roomScreenPicker");
        QPushButton* own=nullptr;
        for(auto* tile:app.window().findChildren<QPushButton*>("watchMember"))if(tile->property("localShare").toBool())own=tile;
        Check(own && own->accessibleName()=="Preview your screen");
        if(compact->isVisible()){
            auto* menu=compact->menu();menu->popup(compact->mapToGlobal(QPoint()));
            auto* selected=static_cast<QAction*>(nullptr);
            for(auto* action:menu->actions())if(action->data()==own->property("peer"))selected=action;
            Check(selected);menu->hide();selected->trigger();
        }else{Check(own->isVisible());own->click();}
        Wait([&]{return !media(app,false) && media(app,true)->isVisible() && own->isChecked();});
        Check(!button(app,"screenInputChevron")->isVisible());
    };
    selectOwn(*blair);audience(*alice,{});
    watch(*blair,a); watch(*casey,a); watch(*alice,b);
    if(qEnvironmentVariableIsSet("SCREENSHARE_MEASURE_FRAME_HANDOFF"))
        metrics["frameHandoff"]=MeasureFrameHandoff(media(*casey,false)->session());
    CheckFrameWakeup(media(*casey,false)->session());
    {
        // The same participant is sharing and watching. Moving their native
        // video out must not open a second subscription or stop their share.
        auto* panel=media(*blair,false);
        auto* own=media(*blair,true);
        auto* video=panel->findChild<QWidget*>("roomVideo");
        auto* pop=button(*blair,"sessionPictureInPicture");
        Check(pop && pop->isVisible() && video && own);
        const auto peer=panel->session().status().peerId;
        const auto frames=panel->session().frameStatistics().delivered;
        pop->click();
        auto* player=video->window();
        Check(player->objectName()=="pictureInPicture" && player->isVisible() && blair->window().isMinimized());
        Check(player->findChild<QLabel*>("playerName")->text()=="Alice");
        auto* slider=player->findChild<QSlider*>("sessionVolume");
        auto* mute=player->findChild<QPushButton*>("sessionMute");
        Check(slider && mute && slider->isVisible() && mute->isVisible());
        const auto level=slider->value();const auto muted=mute->isChecked();
        slider->setValue(39);mute->click();
        Wait([&]{const auto current=panel->session().status().playback.selected;
            return current.volume==39 && current.muted!=muted && panel->session().frameStatistics().delivered>=frames+5;});
        Check(media(*blair,true)==own && panel->session().status().peerId==peer);
        audience(*alice,{"Blair","Casey"});
        player->findChild<QPushButton*>("playerBack")->click();
        Check(video->window()==&blair->window() && !blair->window().isMinimized() && !player->isVisible());
        Check(slider->isVisible() && slider->value()==39 && mute->isChecked()!=muted);
        slider->setValue(level);mute->click();
        Wait([&]{const auto current=panel->session().status().playback.selected;
            return current.volume==level && current.muted==muted;});
        pop->click();
        player->findChild<QPushButton*>("playerStop")->click();
        Wait([&]{return !media(*blair,false);});
        Check(media(*blair,true)==own && blair->browser()->inRoom());
        audience(*alice,{"Casey"});
        watch(*blair,a);
        audience(*alice,{"Blair","Casey"});
    }
    {
        // Playback changes in the floating player also belong to the next stream.
        auto* panel=media(*casey,false);
        auto* video=panel->findChild<QWidget*>("roomVideo");
        casey->window().showMinimized();
        shortcuts->shortcut(GlobalShortcuts::Player,true);
        auto* player=video->window();
        auto* gain=player->findChild<QSlider*>("sessionVolume");
        auto* mute=player->findChild<QPushButton*>("sessionMute");
        Check(gain && mute);
        const auto initial=panel->session().status().playback.selected;
        gain->setValue(32);shortcuts->shortcut(GlobalShortcuts::Playback,true);
        Wait([&]{const auto applied=panel->session().status().playback.selected;
            return applied.volume==32 && applied.muted!=initial.muted;});
        shortcuts->shortcut(GlobalShortcuts::Player,true);
        Check(video->window()==&casey->window() && !casey->window().isMinimized());
        watch(*casey,b);
        const auto switched=media(*casey,false)->session().status().playback.selected;
        Check(switched.volume==32 && switched.muted!=initial.muted);
        button(*casey,"sessionMute")->click();
        casey->window().findChild<QSlider*>("sessionVolume")->setValue(int(initial.volume));
        // Switch back immediately, before the slider submits its update.
        watch(*casey,a);
        const auto restored=media(*casey,false)->session().status().playback.selected;
        Check(restored.volume==initial.volume && restored.muted==initial.muted);
        audience(*alice,{"Blair","Casey"});
    }
    auto* watcherSettings=openSettings(*casey,{"Playback"},"Playback")->currentWidget();
    auto* watcherDetails=watcherSettings->findChild<QPushButton*>("sessionDetails");
    watcherDetails->click();Check(watcherSettings->findChild<QWidget*>("SharedStreamDetails")->isVisible());
    closeSettings(*casey);openSettings(*casey,{"Playback"},"Playback");Check(watcherDetails->isVisible());closeSettings(*casey);
    auto* combined=openSettings(*alice,{"Playback","Sharing","Room"},"Playback");
    {
        auto* panel=alice->window().findChild<QWidget*>("SessionSettings");
        auto press=[](QWidget* target,QPoint global){
            for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
                QMouseEvent e(type,QPointF(target->mapFromGlobal(global)),QPointF(global),Qt::LeftButton,
                    type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(target,&e);
            }
        };
        const auto margin=panel->mapToGlobal(QPoint(5,5));
        auto* video=media(*alice,false)->findChild<QWidget*>("roomVideo");Check(video && video->isVisible());
        for(int i=0;i<combined->count();++i){
            combined->setCurrentIndex(i);press(panel,margin);
            press(video,margin); // A native video surface receiving a click under the panel.
            const auto settled=std::chrono::steady_clock::now()+220ms;
            Wait([&]{return std::chrono::steady_clock::now()>=settled;});
            Check(panel->isVisible() && combined->currentIndex()==i);
        }
        auto* overlay=panel->parentWidget();
        press(overlay,overlay->mapToGlobal(QPoint(3,overlay->height()/2)));
        Wait([&]{return !overlay->isVisible();});
        openSettings(*alice,{"Playback","Sharing","Room"},"Playback");
    }
    for(int i=0;i<3;++i){
        combined->setCurrentIndex(i);auto* page=combined->currentWidget();
        auto* more=page->findChild<QPushButton*>("sessionStreamAdvanced");if(more)more->click();
        auto* budget=page->findChild<QCheckBox*>("uploadBudgetEnabled");const bool limited=budget && budget->isChecked();
        if(budget)budget->setChecked(true);
        auto* output=page->findChild<QComboBox*>("playbackDevice");const int device=output?output->currentIndex():-1;
        if(output){output->addItem("Headphones (High Definition Audio Device on USB Audio Interface)");output->setCurrentIndex(output->count()-1);}
        for(int width:{480,360}){
            page->setMaximumWidth(width);QApplication::processEvents();
            Check(page->width()<=width);
            for(auto* area:page->findChildren<QScrollArea*>())if(area->isVisible())
                Check(area->horizontalScrollBar()->maximum()==0 && area->widget()->width()<=area->viewport()->width());
            for(auto* w:page->findChildren<QWidget*>())if(w->isVisible() && w->window()==page->window() &&
                (qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractSpinBox*>(w)))
                Check(w->mapTo(page,QPoint()).x()>=0 && w->mapTo(page,QPoint(w->width(),0)).x()<=page->width());
            if(!previews.isEmpty())Check(page->grab().save(QDir(previews).filePath(QString("settings-%1-%2.png").arg(i).arg(width))));
        }
        if(output){output->setCurrentIndex(device);output->removeItem(output->count()-1);}
        if(budget)budget->setChecked(limited);
        page->setMaximumWidth(QWIDGETSIZE_MAX);if(more)more->click();
    }
    // Inspect both streams while the remote one stays on stage. The settings
    // drawer and its current tab stay in place through reporting and Back/Esc.
    for(const bool publishing:{true,false}){
        combined->setCurrentIndex(publishing?1:0);
        auto* page=combined->currentWidget();
        auto* details=page->findChild<QPushButton*>("sessionDetails");Check(details && details->isVisible());details->click();
        auto* drilldown=page->findChild<QWidget*>("SharedStreamDetails");Check(drilldown && drilldown->isVisible());
        auto* back=drilldown->findChild<QPushButton*>("backFromStreamDetails");
        auto* log=drilldown->findChild<QPushButton*>("showRoomReport");
        auto* save=drilldown->findChild<QPushButton*>("saveRoomReport");
        Check(combined->isVisible() && combined->currentWidget()==page && back->isVisible() && log->isVisible() && save->isVisible());
        Check(media(*alice,false)->isVisible() && !media(*alice,true)->isVisible());
        if(!previews.isEmpty())Check(combined->grab().save(QDir(previews).filePath(publishing?"settings-sharing-details.png":"settings-playback-details.png")));
        auto* sections=drilldown->findChild<QTabWidget*>("SessionDetailsTabs");
        sections->setCurrentIndex(1);
        auto* advanced=qobject_cast<QScrollArea*>(sections->currentWidget());Check(advanced);
        QApplication::processEvents();
        for(auto width:{advanced->width(),360}){
            advanced->setMaximumWidth(width);
            Wait([&]{return advanced->width()<=width && advanced->widget()->width()==advanced->viewport()->width() && advanced->horizontalScrollBar()->maximum()==0;});
            if(publishing){
                auto* picker=advanced->findChild<QComboBox*>("advancedDetailsViewer");
                auto* table=advanced->findChild<QTableWidget*>("peerDiagnostics");
                auto* detail=advanced->findChild<QLabel*>("peerDiagnosticsDetails");
                Check(picker && picker->isVisible() && picker->count()==2 && table && !table->isVisible() && detail && detail->isVisible());
                const int next=(picker->currentIndex()+1)%picker->count();picker->setCurrentIndex(next);
                QMetaObject::invokeMethod(picker,"activated",Q_ARG(int,next));
                Check(table->currentRow()==next && detail->text().contains(table->item(next,0)->data(Qt::UserRole).toString()));
                Wait([&]{return detail->height()>=detail->heightForWidth(detail->width());});
                if(!previews.isEmpty() && width!=360){
                    advanced->ensureWidgetVisible(picker);
                    Check(combined->grab().save(QDir(previews).filePath("settings-advanced-viewer.png")));
                }
            }
        }
        advanced->setMaximumWidth(QWIDGETSIZE_MAX);
        sections->setCurrentIndex(0);
        if(publishing){
            save->click();auto* file=drilldown->findChild<QFileDialog*>("saveRoomReportDialog");Check(file && file->isVisible());
            auto* buttons=file->findChild<QDialogButtonBox*>();Check(buttons && buttons->button(QDialogButtonBox::Cancel));
            clickWithMouse(buttons->button(QDialogButtonBox::Cancel));
            Wait([&]{return save->isEnabled();});
            Check(drilldown->isVisible());QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        }
        save->click();
        auto* dialog=drilldown->findChild<QFileDialog*>("saveRoomReportDialog");Check(dialog && dialog->isVisible());
        const auto output=profiles.filePath(publishing?"sharing-report.json":"playback-report.json");
        dialog->selectFile(output);Check(QMetaObject::invokeMethod(dialog,"accept"));
        Wait([&]{return QFileInfo::exists(output) && save->isEnabled();});
        if(publishing)back->click();
        else{QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(back,&escape);}
        Check(combined->isVisible() && details->isVisible() && !drilldown->isVisible() && combined->currentWidget()==page);
    }
    auto* playback=combined->currentWidget()->findChild<QCheckBox*>("playbackMuted");Check(playback && playback->isVisible());
    {
        auto* page=combined->currentWidget();
        auto* spin=page->findChild<QSpinBox*>("playbackVolume");
        auto* slider=media(*alice,false)->sharedActions()->findChild<QSlider*>("sessionVolume");
        auto* message=page->findChild<QLabel*>("playbackState");
        auto* health=page->findChild<QLabel*>("playbackHealth");
        Check(spin && slider && message && health && !message->isVisible());
        alice->window().activateWindow();spin->setFocus(Qt::MouseFocusReason);Wait([&]{return spin->hasFocus();});
        struct Changes final:QObject{
            bool flashed=false;
            bool eventFilter(QObject*,QEvent* e)override{
                if(e->type()==QEvent::Show || e->type()==QEvent::EnabledChange)flashed=true;
                return false;
            }
        } changes;
        message->installEventFilter(&changes);spin->installEventFilter(&changes);playback->installEventFilter(&changes);
        const auto top=health->y();
        for(bool toolbar:{false,true}){
            for(int value:{41,76,toolbar?55:62}){if(toolbar)slider->setValue(value);else spin->setValue(value);}
            Wait([&]{return media(*alice,false)->session().status().playback.selected.volume==unsigned(toolbar?55:62)
                && !media(*alice,false)->session().playbackPending();});
            Check(!changes.flashed && message->text().isEmpty() && health->y()==top && spin->value()==slider->value());
            Check(RoomProfile(profiles.filePath("Alice.ini")).playback().volume==spin->value());
        }
    }
    const auto muted=playback->isChecked();playback->click();
    Wait([&]{return media(*alice,false)->session().status().playback.selected.muted!=muted;});
    playback->click();Wait([&]{return media(*alice,false)->session().status().playback.selected.muted==muted;});
    combined->setCurrentIndex(2);nameField->setText("Unsubmitted room edit");combined->setCurrentIndex(1);
    auto* frameRate=combined->currentWidget()->findChild<QComboBox*>("sessionFrameRate");
    Check(frameRate && frameRate->isVisible() && media(*alice,false)->isVisible() && !media(*alice,true)->isVisible());
    struct ShareEditEvents final:QObject{
        bool flashed=false;
        bool eventFilter(QObject*,QEvent* e) override {
            if(e->type()==QEvent::Show || e->type()==QEvent::EnabledChange)flashed=true;
            return false;
        }
    } shareEvents;
    auto* sharing=combined->currentWidget();
    auto* audioKind=sharing->findChild<QComboBox*>("liveAudioKind");
    for(auto id:{"audioState","streamSettingsState"}){
        auto* notice=sharing->findChild<QLabel*>(id);Check(notice && !notice->isVisible());notice->installEventFilter(&shareEvents);
    }
    Check(audioKind && audioKind->isEnabled());audioKind->installEventFilter(&shareEvents);
    auto& publisher=media(*alice,true)->session();
    const int initialKind=int(publisher.status().audio.selected.kind);
    for(auto kind:{initialKind==int(AudioKind::None)?int(AudioKind::System):int(AudioKind::None),initialKind}){
        audioKind->setCurrentIndex(kind);QMetaObject::invokeMethod(audioKind,"activated",Q_ARG(int,kind));
        Wait([&]{return !publisher.audioPending() && int(publisher.status().audio.selected.kind)==kind;});
    }
    const int oldChoice=frameRate->currentIndex(),fps=frameRate->currentData().toInt()==30?60:30;
    auto chooseFps=[&](int index){frameRate->setCurrentIndex(index);QMetaObject::invokeMethod(frameRate,"activated",Q_ARG(int,index));};
    chooseFps(frameRate->findData(fps));Wait([&]{return media(*alice,true)->session().status().stream.preferences.fps==fps &&
        media(*alice,true)->session().status().stream.preferences.fpsMode==SettingMode::Manual;});
    chooseFps(oldChoice);
    Check(!shareEvents.flashed);
    combined->setCurrentIndex(2);Check(nameField->text()=="Unsubmitted room edit");
    closeSettings(*alice);openSettings(*alice,{"Playback","Sharing","Room"},"Playback");Check(nameField->text()==originalName);
    if(!previews.isEmpty()){
        combined->setCurrentIndex(2);
        Check(alice->window().findChild<QWidget*>("SessionSettings")->grab().save(QDir(previews).filePath("shared-room-settings.png")));
    }
    closeSettings(*alice);
    audience(*alice,{"Blair","Casey"});audience(*blair,{"Alice"});
    tileCount(*casey,a,2);tileCount(*casey,b,1);
    auto* disclosure=button(*casey,"toggleSharedRoomPeople");
    auto* memberStatus=casey->window().findChild<QLabel*>("memberActivity");
    auto* roomHeader=casey->window().findChild<QWidget*>("sharedRoomHeader");
    Check(memberStatus && roomHeader->isAncestorOf(disclosure) && disclosure->text()=="3 online");
    if(!hostHandoff) {
        auto* watched=media(*casey,false);
        auto* joined=button(*casey,"voiceMic");
        auto* enter=button(*casey,"joinVoice");
        Check(enter && enter->isVisible() && joined && !joined->isVisible());
        shortcuts->shortcut(GlobalShortcuts::Microphone,true);
        shortcuts->shortcut(GlobalShortcuts::Talk,true);
        Check(enter->isVisible() && !joined->isVisible());
        auto* aliceVoice=dynamic_cast<RoomVoiceBar*>(alice->window().findChild<QWidget*>("roomVoice"));
        Check(aliceVoice);
        aliceVoice->setLoopbackAudio(proof::SyntheticAudio(std::make_shared<proof::AudioEvidence>()));
        for(auto* app:{alice.get(),blair.get()}) {
            // The synthetic publisher starts on System, which could include
            // other callers. Check the guard before switching to shared source.
            auto& session=media(*app,true)->session();
            if(session.status().audio.selected.kind==AudioKind::System){
                button(*app,"joinVoice")->click();
                Check(button(*app,"joinVoice")->isEnabled());
                session.switchAudio({AudioKind::SharedSource});
                Wait([&]{return !session.audioPending() && session.status().audio.selected.kind==AudioKind::SharedSource;});
            }
            button(*app,"joinVoice")->click();
        }
        Wait([&]{return enter->accessibleName().contains("2 in voice");});
        casey->window().resize(1024,720);showPeople(*casey);QApplication::processEvents();
        if(!previews.isEmpty())snapshot(*casey,"voice-join.png");
        auto* localVoice=dynamic_cast<RoomVoiceBar*>(casey->window().findChild<QWidget*>("roomVoice"));
        Check(localVoice);
        auto callEvidence=std::make_shared<proof::AudioEvidence>();
        localVoice->setLoopbackAudio(proof::SyntheticAudio(callEvidence));
        QLabel* ownAvatar=nullptr;
        for(auto* avatar:casey->window().findChildren<QLabel*>("SharedAvatar"))
            if(avatar->isVisible() && avatar->text()=="C")ownAvatar=avatar;
        Check(ownAvatar);
        auto ring=[&]{return ownAvatar->property("speaking").toBool();};
        enter->click();
        auto indicators=[&](const QString& name){
            int count=0;
            for(auto* label:casey->window().findChildren<QLabel*>("memberVoice"))
                if(label->isVisible() && label->accessibleName()==name)++count;
            return count;
        };
        Wait([&]{return joined->isVisible() && indicators("Muted")==3;});
        Check(!ring());
        Check(joined->text()=="Muted" && !joined->icon().isNull());
        shortcuts->shortcut(GlobalShortcuts::Talk,false);
        Check(joined->text()=="Muted");
        shortcuts->shortcut(GlobalShortcuts::Microphone,true);
        Check(joined->text()=="Mic on");
        auto* ownMic=ownAvatar->parentWidget()->findChild<QLabel*>("memberVoice");
        Check(ownMic && ownMic->accessibleName()=="Mic on" && !ownMic->pixmap().isNull());
        const auto micIcon=ownMic->pixmap().cacheKey();
        Wait([&]{return ring() && indicators("Speaking")==1;});
        Check(ownMic->accessibleName()=="Speaking" && ownMic->pixmap().cacheKey()==micIcon);
        if(!previews.isEmpty())snapshot(*casey,"voice-speaking.png");
        shortcuts->shortcut(GlobalShortcuts::Talk,true);
        shortcuts->shortcut(GlobalShortcuts::Talk,false);
        Check(joined->text()=="Mic on");
        shortcuts->shortcut(GlobalShortcuts::Microphone,true);
        Check(joined->text()=="Muted" && !ring());
        Check(ownMic->accessibleName()=="Muted" && ownMic->pixmap().cacheKey()!=micIcon);
        auto* hangup=button(*casey,"leaveVoice");
        Check(hangup->accessibleName()=="Leave voice" && !hangup->icon().pixmap(hangup->iconSize()).isNull());
        if(!previews.isEmpty())Check(hangup->grab().save(QDir(previews).filePath("leave-voice.png")));
        button(*alice,"voiceMic")->click();
        Wait([&]{return indicators("Mic on")+indicators("Speaking")==1 && callEvidence->audibleBlocks>0;});
        if(!previews.isEmpty())snapshot(*casey,"voice-connected.png");
        auto* mixer=casey->window().findChild<QMenu*>("voiceMixer");
        button(*casey,"voiceLevels")->click();Wait([&]{return mixer->isVisible();});
        auto gains=mixer->findChildren<QSlider*>("voiceVolume");
        Check(gains.size()==2 && gains.front()->minimum()==0 && gains.front()->maximum()==200);
        Check(gains.front()->value()==100 && gains.back()->value()==100);
        gains.front()->setValue(200);
        Check(gains.front()->value()==200);
        bool fullGain=false;
        for(auto* label:gains.front()->parentWidget()->findChildren<QLabel*>())
            if(label->isVisible() && label->text()=="200%" && label->fontMetrics().horizontalAdvance(label->text())<=label->width())fullGain=true;
        Check(fullGain);
        Check(gains.back()->value()==100 && mixer->isVisible());
        auto* push=mixer->findChild<QCheckBox*>("voicePushToTalk");push->click();
        if(!previews.isEmpty())Check(mixer->grab().save(QDir(previews).filePath("voice-mixer.png")));
        checkRoundedMenu(mixer);checkMenuPadding(mixer);
        mixer->hide();
        Check(joined->text()=="Hold to talk");
        shortcuts->shortcut(GlobalShortcuts::Microphone,true);
        Check(joined->text()=="Hold to talk");
        shortcuts->shortcut(GlobalShortcuts::Talk,true);
        Check(joined->text()=="Mic on" && !ring());
        Wait(ring);
        shortcuts->shortcut(GlobalShortcuts::Talk,false);
        Check(joined->text()=="Hold to talk" && !ring());
        const QPointF center=joined->rect().center();
        QMouseEvent hold(QEvent::MouseButtonPress,center,joined->mapToGlobal(center),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(joined,&hold);Check(joined->text()=="Mic on");
        QMouseEvent releaseMic(QEvent::MouseButtonRelease,center,joined->mapToGlobal(center),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(joined,&releaseMic);Check(joined->text()=="Hold to talk");
        joined->setFocus();
        QKeyEvent down(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),up(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
        QApplication::sendEvent(joined,&down);Check(joined->text()=="Mic on");
        QApplication::sendEvent(joined,&up);Check(joined->text()=="Hold to talk");
        push->click();joined->click();Check(joined->text()=="Mic on");
        casey->browser()->listDevices = TestAudioDevices;
        button(*casey,"TitleSettings")->click();
        button(*casey,"preferencesAudio")->click();
        Check(joined->text()=="Mic on");
        auto* prefs = static_cast<AppPreferences*>(casey->window().findChild<QWidget*>("ProfilePreferences"));
        auto testEvidence = std::make_shared<proof::AudioEvidence>();
        prefs->micTestDevices = [testEvidence](auto,auto){ return proof::SyntheticAudio(testEvidence); };
        auto* micTest = prefs->findChild<QPushButton*>("testMicrophone");
        Wait([&]{return callEvidence->liveCaptures==1;});
        micTest->click();
        Wait([&]{return !callEvidence->liveCaptures && callEvidence->quietStreak>=15 && testEvidence->audibleBlocks>0;});
        Check(joined->text()=="Muted" && testEvidence->liveCaptures && testEvidence->liveOutputs);
        SelectAudioDevice(prefs,"profileNoiseSuppression",4);
        localVoice->toggleMic();
        Check(joined->text()=="Muted");
        const auto heardBefore = callEvidence->audibleBlocks.load();
        micTest->click();
        Wait([&]{return callEvidence->liveCaptures && callEvidence->audibleBlocks>=heardBefore+4;});
        Check(!testEvidence->liveCaptures && !testEvidence->liveOutputs && joined->text()=="Mic on");
        Check(gains.front()->value()==200 && gains.back()->value()==100);
        SelectAudioDevice(&casey->window(),"profileOutput",1);
        Wait([&]{return watched->session().status().playback.selected.deviceId==L"headset-id";});
        SelectAudioDevice(&casey->window(),"profileVoiceOutput",2);
        Check(watched->session().status().playback.selected.deviceId==L"headset-id");
        Check(joined->text()=="Mic on");
        micTest->click();
        Wait([&]{return testEvidence->liveCaptures==1;});
        SelectAudioDevice(&casey->window(),"profileMicrophone",1);
        Check(joined->text()=="Muted" && !testEvidence->liveCaptures);
        micTest->click();
        Wait([&]{return testEvidence->liveCaptures>0;});
        localVoice->toggleMic();
        localVoice->holdToTalk(true);
        Check(joined->text()=="Muted");
        SelectAudioDevice(&casey->window(),"profileOutput",0);
        Wait([&]{return watched->session().status().playback.selected.deviceId.empty();});
        Check(casey->window().findChild<QComboBox*>("profileVoiceOutput")->currentIndex()==2);
        Check(testEvidence->liveCaptures==1);
        SelectAudioDevice(&casey->window(),"profileVoiceOutput",0);
        Check(!testEvidence->liveCaptures && !testEvidence->liveOutputs && joined->text()=="Muted");
        button(*casey,"preferencesBack")->click();
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        Check(media(*casey,false)==watched && joined->text()=="Muted");
        joined->click();Check(joined->text()=="Mic on");
        button(*casey,"leaveVoice")->click();
        Wait([&]{return enter->isVisible() && enter->isEnabled() && enter->accessibleName().contains("2 in voice");});
        Check(indicators("Mic on")==0 && media(*casey,false)==watched);
        enter->click();Wait([&]{return joined->isVisible() && joined->text()=="Muted" && indicators("Mic on")+indicators("Speaking")==1;});
        button(*casey,"TitleSettings")->click();
        button(*casey,"preferencesAudio")->click();
        auto* sounds=casey->window().findChild<QCheckBox*>("profileRoomSounds");
        Check(sounds && !sounds->isChecked());
        sounds->click();
        Check(RoomProfile(profiles.filePath("Casey.ini")).roomSounds());
        auto* show=casey->window().findChild<QCheckBox*>("profileShowVoice");
        Check(show && show->isChecked());show->click();
        Check(!RoomProfile(profiles.filePath("Casey.ini")).showVoice());
        button(*casey,"preferencesBack")->click();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        Check(!enter->isVisible() && !joined->isVisible());
        button(*casey,"TitleSettings")->click();
        button(*casey,"preferencesAudio")->click();
        sounds=casey->window().findChild<QCheckBox*>("profileRoomSounds");
        Check(sounds && sounds->isChecked());
        sounds->click();
        Check(!RoomProfile(profiles.filePath("Casey.ini")).roomSounds());
        casey->window().findChild<QCheckBox*>("profileShowVoice")->click();
        button(*casey,"preferencesBack")->click();
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        Wait([&]{return enter->isVisible() && enter->accessibleName().contains("2 in voice");});
        button(*alice,"leaveVoice")->click();button(*blair,"leaveVoice")->click();
        Wait([&]{return enter->accessibleName().contains("0 in voice");});
        Check(media(*casey,false)==watched);tileCount(*casey,a,2);tileCount(*casey,b,1);
        metrics["voice"]=true;
    }
    casey->window().resize(1320,850);showPeople(*casey);QApplication::processEvents();
    Check(disclosure->isChecked() && memberStatus->isVisible());disclosure->click();
    Check(!memberStatus->isVisible() && disclosure->accessibleName().startsWith("Show people"));
    casey->window().resize(740,600);QApplication::processEvents();Check(!memberStatus->isVisible());
    QKeyEvent pressSpace(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),releaseSpace(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
    QApplication::sendEvent(disclosure,&pressSpace);QApplication::sendEvent(disclosure,&releaseSpace);
    Check(memberStatus->isVisible() && disclosure->isChecked());
    casey->window().resize(1320,850);QApplication::processEvents();Check(memberStatus->isVisible());
    alice->window().resize(740,600); QApplication::processEvents();
    auto* hostDock=alice->window().findChild<QWidget*>("roomActionBar");
    for (auto* action:hostDock->findChildren<QPushButton*>()) if (action->isVisible()) {
        Check(hostDock->rect().contains(QRect(action->mapTo(hostDock,QPoint()),action->size())));
    }
    checkHost(*alice,"Alice",true,2);
    for(auto* badge:alice->window().findChildren<QLabel*>("roomHostBadge"))if(badge->isVisible()){
        auto* activity=badge->parentWidget()->findChild<QLabel*>("memberActivity");
        Check(activity && activity->isVisible() && activity->text()==QStringLiteral("●\u00a0Live") &&
            activity->accessibleName()=="Sharing screen" && !activity->wordWrap() &&
            activity->fontMetrics().horizontalAdvance(activity->text())<=activity->contentsRect().width());
    }
    if (!previews.isEmpty()) {
        alice->window().resize(1320,850); QApplication::processEvents();
        snapshot(*alice,"shared-room-host.png");
    }
    for (auto* participant:{alice.get(),blair.get(),casey.get()}) {
        auto visible=[&](const char* name){
            const auto matches=participant->window().findChildren<QPushButton*>(name);
            return std::count_if(matches.begin(),matches.end(),[](auto* item){return item->isVisible();});
        };
        Check(visible("shareRoomScreen")==1 && visible("copySharedRoomInvite")==1 && visible("leaveSharedRoom")==1);
        Check(visible("stopRoom")==0 && visible("copyRoomLink")==0);
        auto* bar=participant->window().findChild<QWidget*>("roomActionBar");
        for (auto name:{"shareRoomScreen","copySharedRoomInvite","leaveSharedRoom"})
            Check(bar->isAncestorOf(button(*participant,name)));
    }
    const auto c=media(*casey,false)->session().status().peerId;
    auto input=media(*alice,true)->session().input();
    auto stateFor = [](auto port,const std::string& peer) -> std::optional<screenshare::input::Status> {
        if (port) for (const auto& state:port->Read()) if (state.peer==peer) return state;
        return {};
    };
    Wait([&]{auto state=stateFor(input,c);return state && state->ready;});
    Check(input->Grant(c,screenshare::input::Gamepad));
    Wait([&]{auto state=stateFor(input,c);return state && state->granted==screenshare::input::Gamepad;});
    auto drop=[&](const std::string& peer,const QString& mode){
        QUrl url=origin;url.setPath("/test/shared-drop/"+id+"/"+QString::fromStdString(peer)+"/"+mode);
        QNetworkAccessManager network;
        auto* reply=network.post(QNetworkRequest(url),QByteArray{});
        Wait([&]{return reply->isFinished();});Check(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()==204);
    };
    auto grantCasey=[&]{
        Wait([&]{auto state=stateFor(input,c);return state && state->ready && !state->granted;});
        Check(input->Grant(c,screenshare::input::Gamepad));
        Wait([&]{auto state=stateFor(media(*casey,false)->session().input(),a.toStdString());
            return state && state->granted==screenshare::input::Gamepad;});
    };
    auto* caseyVideo=media(*casey,false);auto* aliceVideo=media(*alice,false);
    auto* surface=dynamic_cast<VideoFrameWidget*>(caseyVideo->findChild<QWidget*>("roomVideo"));Check(surface);
    auto gainFor=[&](RoomApplication& app, const QString& member) -> QSlider* {
        // A disconnected participant can still have a hidden mixer from the
        // previous call. Wait for this participant's new voice session too.
        if(!button(app,"voiceMic")->isVisible())return nullptr;
        for(auto* gain:app.window().findChildren<QSlider*>("voiceVolume"))
            if(gain->accessibleName()==member+" voice volume")return gain;
        return nullptr;
    };
    if(!hostHandoff){
        button(*alice,"joinVoice")->click();
        button(*casey,"joinVoice")->click();
        Wait([&]{return gainFor(*alice,"Casey") && gainFor(*casey,"Alice");});
        gainFor(*alice,"Casey")->setValue(0);
        gainFor(*casey,"Alice")->setValue(175);
        button(*casey,"voiceMic")->click();
        Check(button(*casey,"voiceMic")->text()=="Mic on");
    }
    const auto beforeRosterDrop=caseyVideo->session().frameStatistics().received;
    drop(c,"room"); // The room roster reconnects independently of healthy video and input.
    auto* online=button(*alice,"toggleSharedRoomPeople");
    Wait([&]{return online->text()=="2 online";});Wait([&]{return online->text()=="3 online";});
    Wait([&]{return caseyVideo->session().frameStatistics().received>=beforeRosterDrop+5;});
    if(!hostHandoff){
        Wait([&]{return button(*casey,"joinVoice")->isVisible() && button(*casey,"joinVoice")->isEnabled();});
        Check(!button(*casey,"voiceMic")->isVisible());
        Wait([&]{return !gainFor(*alice,"Casey");});
        drop(c,"voice");
        QElapsedTimer retry; retry.start();
        button(*casey,"joinVoice")->click();
        Wait([&]{return gainFor(*alice,"Casey") && gainFor(*casey,"Alice");});
        Check(button(*casey,"voiceMic")->text()=="Muted");
        Check(gainFor(*alice,"Casey")->value()==0);
        Check(gainFor(*casey,"Alice")->value()==175);
        auto hasVoiceStatus=[](RoomApplication& app,const QString& status) {
            for (auto* label:app.window().findChildren<QLabel*>("memberVoice"))
                if(label->accessibleName()==status)return true;
            return false;
        };
        // The lost setup message must time out and recover without leaving
        // voice, unmuting the mic or losing a locally muted caller.
        const auto beforeRetry=caseyVideo->session().frameStatistics().received;
        while(!hasVoiceStatus(*alice,"Muted for you") || hasVoiceStatus(*casey,"Connecting")){
            Check(retry.elapsed()<35000 && button(*casey,"voiceMic")->text()=="Muted");
            QCoreApplication::processEvents();std::this_thread::sleep_for(5ms);
        }
        Check(retry.elapsed()>=19000 && caseyVideo->session().frameStatistics().received>beforeRetry+5);
        button(*alice,"voiceMic")->click();
        // Alice's synthetic mic can already be transmitting speech by the
        // first status refresh after reconnection. Casey must stay muted.
        Wait([&]{return hasVoiceStatus(*casey,"Mic on") || hasVoiceStatus(*casey,"Speaking");});
        Check(button(*casey,"voiceMic")->text()=="Muted");
        Check(gainFor(*alice,"Casey")->value()==0 && gainFor(*casey,"Alice")->value()==175);
        metrics["voiceRetry"]=true;
        button(*casey,"leaveVoice")->click();
        button(*alice,"leaveVoice")->click();
    }
    audience(*alice,{"Blair","Casey"});tileCount(*casey,a,2);
    Check(stateFor(input,c).value().granted==screenshare::input::Gamepad);
    auto checkOutage=[&]{
        Wait([&]{return surface->accessibleDescription()=="Reconnecting to stream…";});
        Check(!surface->hasFreshFrame() && !surface->gameMouseCaptured());
    };
    button(*casey,"sessionPictureInPicture")->click();
    auto* reconnectPlayer=surface->window();
    Check(reconnectPlayer->objectName()=="pictureInPicture");
    drop(c,"watch");
    checkOutage();
    audience(*alice,{"Blair"});tileCount(*blair,a,1);
    audience(*alice,{"Blair","Casey"});tileCount(*blair,a,2);
    auto frames=caseyVideo->session().frameStatistics().received;
    Wait([&]{return caseyVideo->session().frameStatistics().received>=frames+5;});
    Check(surface->window()==reconnectPlayer && reconnectPlayer->isVisible());
    reconnectPlayer->findChild<QPushButton*>("playerBack")->click();
    Check(surface->window()==&casey->window());
    grantCasey();
    drop(a.toStdString(),"publish");
    checkOutage(); // Casey's own subscription socket stays connected.
    audience(*alice,{"Blair","Casey"});tileCount(*casey,a,2);
    watch(*casey,a);
    frames=caseyVideo->session().frameStatistics().received;
    Wait([&]{return caseyVideo->session().frameStatistics().received>=frames+5 && surface->accessibleDescription()!="Reconnecting to stream…";});
    if(verifyPresentation)Wait([&]{return surface->hasFreshFrame() && surface->accessibleDescription().isEmpty();});
    grantCasey();
    drop(a.toStdString(),"all"); // Alice is both sharing and watching. Delay her old publication's close callback.
    audience(*blair,{});tileCount(*casey,b,0);
    audience(*blair,{"Alice"});tileCount(*casey,b,1);
    audience(*alice,{"Blair","Casey"});tileCount(*casey,a,2);
    frames=caseyVideo->session().frameStatistics().received;
    const auto watched=aliceVideo->session().frameStatistics().received;
    Wait([&]{return caseyVideo->session().frameStatistics().received>=frames+5 && aliceVideo->session().frameStatistics().received>=watched+5;});
    grantCasey();
    {
        auto* originalViewer=media(*casey,false);QPointer<RoomSessionWindow> retiring=originalViewer;
        auto* stage=qobject_cast<QStackedWidget*>(originalViewer->parentWidget());Check(stage);
        auto* empty=casey->window().findChild<QLabel*>("roomEmptyTitle")->parentWidget();
        bool showedEmpty=false;QObject monitor;
        QObject::connect(stage,&QStackedWidget::currentChanged,&monitor,[&]{if(stage->currentWidget()==empty)showedEmpty=true;});
        auto tile=[&](const QString& id)->QPushButton*{
            for(auto* t:casey->window().findChildren<QPushButton*>("watchMember"))if(t->property("peer")==id)return t;
            return nullptr;
        };
        auto* first=tile(a);auto* second=tile(b);Check(first && second && first->isChecked());
        second->click();
        Check(second->isChecked() && !first->isChecked() && !button(*casey,"screenInputChevron")->isVisible());
        first->click(); // Both choices arrive before the old viewer finishes closing.
        Check(first->isChecked() && !second->isChecked());
        Wait([&]{auto* v=media(*casey,false);return retiring.isNull() && v && first->isChecked() &&
            v->session().status().roomId==media(*alice,true)->session().status().roomId && v->session().frameStatistics().received>=3;});
        Check(!showedEmpty);
        Wait([&]{auto state=stateFor(input,c);return state && state->ready && !state->granted;});
        Check(input->Grant(c,screenshare::input::Gamepad));
        Wait([&]{auto state=stateFor(input,c);return state && state->granted==screenshare::input::Gamepad;});
    }
    watch(*casey,b);
    audience(*alice,{"Blair"});audience(*blair,{"Alice","Casey"});tileCount(*casey,a,1);tileCount(*casey,b,2);
    Wait([&]{auto state=stateFor(input,c);return !state || !state->granted;});
    Wait([&]{auto state=stateFor(media(*blair,true)->session().input(),c);return state && state->ready && !state->granted;});
    {
        // Only Blair watches Alice. A different member's rename changes the
        // room-wide identity shown for Blair without changing Alice's audience.
        const auto viewer=media(*blair,false)->session().input();
        const auto host=a.toStdString(),peer=b.toStdString();
        Wait([&]{auto s=stateFor(viewer,host);return s && s->ready && !s->granted;});
        Check(viewer->Request(host,screenshare::input::Gamepad));
        auto* allow=button(*alice,"allowRoomInput");
        Wait([&]{return allow->isVisible() && allow->isEnabled() && allow->accessibleName().contains("Blair requested controller");});
        button(*casey,"TitleProfile")->click();
        auto* name=casey->window().findChild<QLineEdit*>("profileNickname");Check(name && name->isVisible());
        name->setText("Blair");
        const auto tagged="Blair · "+b.left(5);
        Wait([&]{for(auto* label:alice->window().findChildren<QLabel*>("memberName"))
            if(label->toolTip()==tagged)return true;return false;});
        Check(audienceList->count()==1 && audienceList->item(0)->data(Qt::UserRole)==b);
        Check(audienceList->item(0)->text()==tagged);
        Wait([&]{return allow->accessibleName().contains(tagged+" requested controller");});
        // The name changes between pressing Allow and releasing it. The
        // original click must not grant access under the new label.
        QKeyEvent down(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier);
        QKeyEvent up(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
        QApplication::sendEvent(allow,&down);Check(allow->isDown());
        name->setText("Casey");
        audience(*alice,{"Blair"});
        Check(allow->isDown());
        QApplication::sendEvent(allow,&up);
        Wait([&]{return allow->accessibleName().contains("Blair requested controller");});
        auto request=stateFor(input,peer);
        Check(request && request->requested==screenshare::input::Gamepad && !request->granted && !request->grantPending);
        audienceButton->click();
        QToolButton* controller=nullptr;
        for(auto* choice:audienceMenu->findChildren<QToolButton*>("audienceCapability"))
            if(choice->property("capability").toUInt()==screenshare::input::Gamepad)controller=choice;
        Wait([&]{return controller && controller->isVisible() && controller->isEnabled() && controller->accessibleName().contains("Allow");});
        QApplication::sendEvent(controller,&down);Check(controller->isDown());
        name->setText("bLAIR");
        audience(*alice,{tagged});
        Wait([&]{return allow->accessibleName().contains(tagged+" requested controller");});
        Check(controller->isDown() && controller->accessibleName().contains(tagged));
        QApplication::sendEvent(controller,&up);
        request=stateFor(input,peer);
        Check(request && request->requested==screenshare::input::Gamepad && !request->granted && !request->grantPending);
        controller->click();
        Wait([&]{return controller->isEnabled() && controller->accessibleName().contains("Revoke");});
        // The same member must still lose access if their label changes during Revoke.
        QApplication::sendEvent(controller,&down);Check(controller->isDown());
        name->setText("Casey");
        audience(*alice,{"Blair"});
        Check(controller->isDown());QApplication::sendEvent(controller,&up);
        Wait([&]{auto s=stateFor(viewer,host);return s && !s->granted && !s->revokePending && !s->requested;});
        audienceMenu->hide();
        Check(viewer->Request(host,screenshare::input::Gamepad));
        // A long duplicate nickname must leave its distinguishing tag and the
        // actual permission visible, even at the smallest app window size.
        auto* prompt=alice->window().findChild<QLabel*>("roomInputRequest");Check(prompt);
        const auto originalSize=alice->window().size();
        if(!hostHandoff){
            button(*alice,"joinVoice")->click();
            Wait([&]{return button(*alice,"voiceMic")->isVisible();});
        }
        alice->window().resize(740,600);
        const QString longName(32,'W');
        name->setText(longName);
        button(*blair,"TitleProfile")->click();
        auto* viewerName=blair->window().findChild<QLineEdit*>("profileNickname");Check(viewerName && viewerName->isVisible());
        viewerName->setText(longName);
        audience(*alice,{longName+" · "+b.left(5)});
        // Qt posts the header layout update after changing the label's minimum width.
        Wait([&]{return prompt->isVisible() && prompt->text().startsWith("W") &&
            prompt->text().endsWith(" · "+b.left(5)+" requested controller access") &&
            prompt->fontMetrics().horizontalAdvance(prompt->text())<=prompt->contentsRect().width();});
        if(!hostHandoff){
            Check(button(*alice,"voiceMic")->width()==40 && button(*alice,"leaveVoice")->isVisible());
            if(!previews.isEmpty())snapshot(*alice,"voice-request.png");
            button(*alice,"leaveVoice")->click();
        }
        alice->window().resize(originalSize);
        viewerName->setText("Blair");button(*blair,"preferencesBack")->click();
        auto* editor=casey->window().findChild<QWidget*>("ProfilePreferences");Check(editor);
        name->setText("Casey");button(*casey,"preferencesBack")->click();
        // The manual event pump does not process deleteLater between profile visits.
        QCoreApplication::sendPostedEvents(editor,QEvent::DeferredDelete);
        audience(*alice,{"Blair"});
        button(*alice,"denyRoomInput")->click();
        Wait([&]{auto s=stateFor(input,peer);return s && !s->requested && !s->granted;});
    }
    // The selected stream has its own disclosure; the video keeps its whole viewport.
    auto* controls=button(*casey,"screenInputChevron");Check(controls && controls->isVisible() && controls->text().isEmpty());
    Check(!button(*casey,"toggleSessionControls"));
    auto* viewerMenu=casey->window().findChild<QMenu*>("sharedViewerInputMenu");
    auto* canvas=media(*casey,false)->findChild<QWidget*>("roomVideo");const auto originalSize=canvas->size();
    controls->click();Check(viewerMenu->isVisible() && canvas->size()==originalSize);
    Check(QApplication::focusWidget()==viewerMenu);
    QKeyEvent firstTab(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);QApplication::sendEvent(viewerMenu,&firstTab);
    auto* firstChoice=viewerMenu->findChild<QToolButton*>("selectMouseInput");
    Check(firstChoice && firstChoice->hasFocus() && firstChoice->property("popupTabFocus").toBool());
    viewerMenu->hide();controls->click();Check(QApplication::focusWidget()==viewerMenu);
    auto* gameMouse=viewerMenu->findChild<QCheckBox*>("gameMouseMode");Check(gameMouse && gameMouse->isVisible() && gameMouse->isEnabled());
    // The exit chord must be readable before a first-time viewer enables Game mouse or has any input grant.
    Check(!gameMouse->isChecked());
    for(const auto& [widget,keys]:{std::pair{"popupUnlockShortcut","Shift+F1"},std::pair{"popupReleaseShortcut","Ctrl+Alt+Shift+Q"},std::pair{"popupFullscreenShortcut","Ctrl+Alt+Shift+F"}}){
        auto* hint=viewerMenu->findChild<QLabel*>(widget);
        Check(hint && hint->isVisible() && hint->text()==keys && hint->accessibleName().contains(keys));
        Check(viewerMenu->rect().contains(QRect(hint->mapTo(viewerMenu,QPoint()),hint->size())) &&
            hint->contentsRect().width()>=hint->fontMetrics().horizontalAdvance(hint->text()));
    }
    const auto menuSize=viewerMenu->size();
    checkMenuPadding(viewerMenu);
    {
        const auto roomSize=casey->window().size();
        const int initialY=controls->mapToGlobal(QPoint()).y();
        casey->window().resize(roomSize.width(),roomSize.height()-80);
        Wait([&]{return controls->mapToGlobal(QPoint()).y()!=initialY;});
        auto aligned=[&]{
            const int above=controls->mapToGlobal(QPoint()).y()-viewerMenu->height()-4;
            const int below=controls->mapToGlobal(QPoint(0,controls->height()+4)).y();
            const auto area=controls->screen()->availableGeometry();
            return viewerMenu->isVisible() && viewerMenu->y()==qBound(area.top(),above<area.top()?below:above,qMax(area.top(),area.bottom()-viewerMenu->height()+1));
        };
        Wait(aligned);casey->window().resize(roomSize);Wait([&]{return controls->mapToGlobal(QPoint()).y()==initialY && aligned();});
    }
    gameMouse->setChecked(true);
    Check(viewerMenu->size()==menuSize && canvas->size()==originalSize);
    if(!previews.isEmpty())Check(viewerMenu->grab().save(QDir(previews).filePath("shared-room-input-controls.png")));
    auto* requestPad=media(*casey,false)->findChild<QToolButton*>("selectControllerInput");
    Wait([&]{return requestPad && requestPad->isVisible() && requestPad->isEnabled();});
    Check(gameMouse->mapToGlobal(QPoint()).x()>=requestPad->mapToGlobal(QPoint(requestPad->width(),0)).x());
    requestPad->setFocus(Qt::TabFocusReason);QKeyEvent tabInput(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);
    QApplication::sendEvent(requestPad,&tabInput);Check(QApplication::focusWidget()==gameMouse);
    auto blairInput=media(*blair,true)->session().input();
    {auto state=stateFor(blairInput,c);Check(state && !state->requested && !state->granted);}
    requestPad->click();
    Wait([&]{auto state=stateFor(blairInput,c);return state && state->requested==screenshare::input::Gamepad && !state->granted;});
    QKeyEvent closePopup(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(requestPad,&closePopup);
    Check(!viewerMenu->isVisible());
    auto* allowRoom=button(*blair,"allowRoomInput");auto* denyRoom=button(*blair,"denyRoomInput");
    Wait([&]{return denyRoom->isVisible() && denyRoom->accessibleName().contains("Casey");});denyRoom->click();
    Wait([&]{return requestPad->property("controlState").toString()=="off";});
    controls->click();requestPad->click();viewerMenu->hide();
    Wait([&]{return allowRoom->isVisible() && allowRoom->isEnabled();});allowRoom->click();
    Wait([&]{return requestPad->property("controlState").toString()=="granted";});
    controls->click();requestPad->click();viewerMenu->hide();Wait([&]{auto state=stateFor(blairInput,c);return state && !state->granted;});
    auto* eye=button(*blair,"roomAudience");auto* audiencePopup=eye->findChild<QMenu*>();
    auto* viewerList=audiencePopup->findChild<QListWidget*>("roomAudienceNames");
    eye->click();
    Check(viewerList->isVisible() && media(*blair,false)->isVisible());
    auto rowFor=[&](const QString& id){for(int i=0;i<viewerList->count();++i)if(viewerList->item(i)->data(Qt::UserRole)==id)return i;return -1;};
    const int caseyRow=rowFor(QString::fromStdString(c));Check(caseyRow>=0);viewerList->setCurrentRow(caseyRow);
    QToolButton* pad=nullptr;for(auto* choice:audiencePopup->findChildren<QToolButton*>("audienceCapability"))
        if(choice->property("capability").toUInt()==screenshare::input::Gamepad)pad=choice;
    Wait([&]{return pad && pad->isEnabled() && pad->accessibleName().contains("Give") && pad->accessibleName().contains("Casey");});
    auto* decline=audiencePopup->findChild<QPushButton*>("denyViewerInput");Check(decline && !decline->isVisible());
    const auto actionPos=pad->mapToGlobal(QPoint()),popupPos=audiencePopup->pos();const auto popupSize=audiencePopup->size();
    // The publisher can observe release before the viewer receives its acknowledgement.
    Wait([&]{const auto state=stateFor(media(*casey,false)->session().input(),b.toStdString());
        return state && state->ready && !state->releasePending && !state->revokePending && !state->granted &&
            requestPad->isEnabled() && requestPad->property("controlState").toString()=="off";});
    requestPad->click();
    Wait([&]{return decline->isVisible() && pad->accessibleName().contains("Allow");});
    Check(audiencePopup->size()==popupSize && audiencePopup->pos()==popupPos && pad->mapToGlobal(QPoint())==actionPos);
    decline->click();Wait([&]{return !decline->isVisible() && pad->accessibleName().contains("Give");});
    Check(audiencePopup->isVisible() && pad->mapToGlobal(QPoint())==actionPos && viewerList->currentRow()==caseyRow);
    pad->click();Wait([&]{return requestPad->property("controlState").toString()=="granted";});
    viewerList->setCurrentRow(1-caseyRow);Wait([&]{return pad->accessibleName().contains("Give") && pad->accessibleName().contains("Alice");});
    viewerList->setCurrentRow(caseyRow);Wait([&]{return pad->accessibleName().contains("Revoke");});
    if(!previews.isEmpty())Check(audiencePopup->grab().save(QDir(previews).filePath("shared-room-viewer-access.png")));
    // An outside press dismisses the menu without activating the underlying control.
    auto* under=button(*blair,"TitleSettings");const QPoint at=under->rect().center();
    QMouseEvent outside(QEvent::MouseButtonPress,QPointF(at),QPointF(under->mapToGlobal(at)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(under,&outside);Check(!audiencePopup->isVisible() && media(*blair,false)->isVisible());
    {auto state=stateFor(blairInput,c);Check(state && state->granted==screenshare::input::Gamepad);}
    eye->click();pad->click();audiencePopup->hide();
    Wait([&]{return requestPad->property("controlState").toString()=="off";});
    Check(gameMouse->isChecked());
    auto* sharingTabs = openSettings(*blair,{"Playback","Sharing"},"Playback");
    sharingTabs->setCurrentIndex(1);
    auto* pauseShare = sharingTabs->currentWidget()->findChild<QPushButton*>("pauseSharedVideo");
    Check(!pauseShare || !pauseShare->isVisible());
    closeSettings(*blair);
    auto* dock=casey->window().findChild<QWidget*>("roomActionBar");
    auto* full=button(*casey,"sessionFullscreen"); Check(dock->isAncestorOf(full));
    full->click(); Wait([&]{return !dock->isVisible();});
    auto* video=media(*casey,false)->findChild<QWidget*>("roomVideo");
    QKeyEvent exit(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier); QApplication::sendEvent(video,&exit);
    Wait([&]{return dock->isVisible() && full->isVisible();});
    for (int width:{740,899,900,1039,1040,1320}) {
        casey->window().resize(width,720); QApplication::processEvents();
        for (auto* btn:dock->findChildren<QPushButton*>()) if (btn->isVisible()) {
            const QRect bounds(btn->mapTo(dock,QPoint()),btn->size()); Check(dock->rect().contains(bounds));
        }
        for (auto name:{"sessionMute","sessionPictureInPicture","sessionFullscreen","openSessionSettings","leaveSharedRoom"}) {
            auto* action=button(*casey,name);
            Check(action && action->isVisible() && action->text().isEmpty() && !action->icon().isNull() &&
                  action->size()==QSize(42,42) && !action->accessibleName().isEmpty() && !action->toolTip().isEmpty());
        }
        auto* slider=dock->findChild<QSlider*>("sessionVolume");Check(slider && slider->isVisible() && slider->width()>=60);
        int target=slider->value()==42?63:42;slider->setValue(target);
        Wait([&]{return media(*casey,false)->session().status().playback.selected.volume==target;});
        const bool compact=button(*casey,"roomScreenPicker")->isVisible();
        auto* anchor=button(*casey,"roomScreenPicker");
        if(!compact)for(auto* tile:dock->findChildren<QPushButton*>("watchMember"))if(tile->isChecked())anchor=tile;
        Check(controls->isVisible() && std::abs(controls->mapToGlobal(QPoint()).x()-anchor->mapToGlobal(QPoint(anchor->width(),0)).x())<=1);
        for(auto* tile:dock->findChildren<QPushButton*>("watchMember")) {
            Check(tile->isVisible()!=compact && tile->isChecked()==(tile->property("peer")==b));
            if(tile->isVisible())Check(tile->mapTo(dock,QPoint()).x()<button(*casey,"copySharedRoomInvite")->mapTo(dock,QPoint()).x());
        }
        Check(dock->height()<=60 && full->isVisible() && button(*casey,"shareRoomScreen")->isVisible());
        Check(!casey->window().findChild<QWidget*>("stageCaption") && button(*casey,"copySharedRoomInvite")->text().isEmpty());
    }
    // Crowded bars use a single picker. It still switches streams and resizing restores the selected tile.
    auto* switcher=button(*casey,"roomScreenPicker");auto* tileArea=switcher->parentWidget();
    tileArea->setMaximumWidth(100);Wait([&]{return switcher->isVisible();});
    for(bool stop:{false,true}){
        using namespace screenshare::input;
        const auto old=media(*casey,false)->session().input();
        const DesktopTarget geometry{1,0,0,0,0,320,180};
        const auto generation=blairTarget->Publish(geometry);
        Check(blairInput->Grant(c,Mouse|Keyboard|Gamepad));
        Wait([&]{auto s=stateFor(old,b.toStdString());return s && s->granted==7;});
        const auto epoch=stateFor(old,b.toStdString())->permission;
        Event key;key.kind=Kind::Key;key.key='W';key.scan=0x11;key.down=true;key.sourceGeneration=generation;
        Event mouse;mouse.kind=Kind::Button;mouse.down=true;mouse.sourceGeneration=generation;
        Event pad;pad.kind=Kind::Pad;pad.buttons=0x1000;
        Check(old->SubmitIfCurrent(b.toStdString(),epoch,key) && old->SubmitIfCurrent(b.toStdString(),epoch,mouse));
        Wait([&]{blairTarget->Touch(geometry);Check(old->SubmitIfCurrent(b.toStdString(),epoch,pad));
            return blairDesktop->keyHeld && blairDesktop->buttonHeld && blairPad->buttons==pad.buttons;});
        auto* staying=media(*alice,false);const auto frames=staying->session().frameStatistics().received;
        const auto releases=blairDesktop->released.load();
        if(stop){
            auto* choices=switcher->menu();choices->popup(switcher->mapToGlobal(QPoint()));
            QAction* current=nullptr;for(auto* choice:choices->actions())if(choice->isChecked())current=choice;
            Check(current && current->data()==b);choices->hide();current->trigger();
            Wait([&]{return !media(*casey,false);});
        }else{
            watch(*casey,a);Check(switcher->accessibleName().contains("Alice"));
            Wait([&]{auto s=stateFor(input,c);return s && s->ready && !s->granted && !s->requested;});
            Check(!media(*casey,false)->session().input()->Submit(a.toStdString(),key));
        }
        audience(*blair,{"Alice"});tileCount(*alice,b,1);
        Wait([&]{return !stateFor(blairInput,c) && blairDesktop->released>releases && !blairDesktop->keyHeld &&
            !blairDesktop->buttonHeld && !blairPad->buttons;});
        Check(!old->SubmitIfCurrent(b.toStdString(),epoch,key) && media(*alice,false)==staying);
        Wait([&]{return staying->session().frameStatistics().received>=frames+3;});
        watch(*casey,b);audience(*blair,{"Alice","Casey"});
        Wait([&]{auto s=stateFor(blairInput,c);return s && s->ready && !s->granted && !s->requested;});
    }
    auto* choices=switcher->menu();
    auto choiceFor=[&](const QString& peer)->QAction*{for(auto* choice:choices->actions())if(choice->data()==peer)return choice;return nullptr;};
    alice->window().resize(1320,850);QApplication::processEvents();
    choices->popup(switcher->mapToGlobal(QPoint()));auto* blairChoice=choiceFor(b);Check(blairChoice);
    Wait([&]{return blairChoice->text().endsWith("2 viewers");});
    choices->setActiveAction(blairChoice);selectOwn(*alice);
    Wait([&]{return choices->isVisible() && blairChoice->text().endsWith("1 viewer");});
    Check(choices->activeAction()==blairChoice && choiceFor(b)==blairChoice);
    tileArea->setMaximumWidth(QWIDGETSIZE_MAX);QApplication::processEvents();Check(switcher->isVisible() && choices->isVisible());
    choices->hide();Wait([&]{return !switcher->isVisible();});watch(*alice,b);
    if (!previews.isEmpty()) for (const auto size : {QSize(740,600),QSize(1024,720),QSize(1320,850)}) {
        casey->window().resize(size); QApplication::processEvents(); QDir().mkpath(previews);
        snapshot(*casey,QString("shared-room-%1.png").arg(size.width()));
    }
    if (!previews.isEmpty()) {
        watch(*casey,a); snapshot(*casey,"shared-room-two-live.png"); watch(*casey,b);
    }
    // Blair changes their outgoing source while watching Alice. Casey stays on Blair's original subscription.
    auto* outgoing=media(*blair,true);auto* incoming=media(*blair,false);auto* observer=media(*casey,false);
    auto holdPublishedInput=[&](uint64_t source) {
        using namespace screenshare::input;
        const DesktopTarget geometry{source,0,0,0,0,320,180};
        const auto generation=blairTarget->Publish(geometry);
        auto port=observer->session().input();const auto peer=b.toStdString();
        Check(blairInput->Grant(c,Mouse|Keyboard|Gamepad));
        Wait([&]{blairTarget->Touch(geometry);auto s=stateFor(port,peer);return s && s->granted==7;});
        // Injected keyboard input can generate a Windows shortcut too.
        roomPage(*blair)->shortcut(GlobalShortcuts::Share,true);
        Check(outgoing->isEnabled() && outgoing->session().running());
        const auto epoch=stateFor(port,peer)->permission;
        Event key;key.kind=Kind::Key;key.key='W';key.scan=0x11;key.down=true;key.sourceGeneration=generation;
        Event mouse;mouse.kind=Kind::Button;mouse.down=true;mouse.sourceGeneration=generation;
        Event pad;pad.kind=Kind::Pad;pad.buttons=0x1000;
        Check(port->SubmitIfCurrent(peer,epoch,key) && port->SubmitIfCurrent(peer,epoch,mouse));
        Wait([&]{blairTarget->Touch(geometry);Check(port->SubmitIfCurrent(peer,epoch,pad));
            return blairDesktop->keyHeld && blairDesktop->buttonHeld && blairPad->buttons==pad.buttons;});
        return [&,port,peer,epoch,key] {
            Wait([&]{auto s=stateFor(port,peer);return !blairDesktop->keyHeld && !blairDesktop->buttonHeld && !blairPad->buttons &&
                (!s || !s->granted || s->permission!=epoch);});
            Check(!port->SubmitIfCurrent(peer,epoch,key));
        };
    };
    Check(incoming->isVisible() && !outgoing->isVisible());
    const auto original=outgoing->session().status();
    auto openReplacement=[&] {
        auto* stop=button(*blair,"stopSharedScreen");Check(stop && stop->isVisible() && !stop->menu());
        Wait([&]{return button(*blair,"shareRoomScreen")->isEnabled();});button(*blair,"shareRoomScreen")->click();
        for(auto* dialog:blair->window().findChildren<QDialog*>("SourcePickerDialog"))
            if(dialog->isVisible()) return static_cast<SourcePickerDialog*>(dialog);
        throw std::runtime_error("Missing room source picker");
    };
    auto liveFrames=[&] {
        const auto before=incoming->session().frameStatistics().received,other=observer->session().frameStatistics().received;
        Wait([&]{return incoming->session().frameStatistics().received>before+2 && observer->session().frameStatistics().received>other+2;});
    };
    Wait([&]{auto state=stateFor(blairInput,c);return state && state->ready;});
    Check(blairInput->Grant(c,screenshare::input::Gamepad));
    Wait([&]{auto state=stateFor(blairInput,c);return state && state->granted==screenshare::input::Gamepad;});
    auto* cancelPicker=openReplacement();liveFrames();
    const bool initiallyOn=original.audio.selected.kind!=AudioKind::None;
    auto toggleAudio=[](SourcePickerDialog* picker){
        auto* audio=picker->findChild<QCheckBox*>("includeShareAudio");Check(audio && audio->isVisible());audio->click();
    };
    Check(cancelPicker->includesAudio()==initiallyOn);
    toggleAudio(cancelPicker);cancelPicker->reject();
    Check(outgoing->session().status().audio.selected==original.audio.selected);
    auto* audioPicker=openReplacement();toggleAudio(audioPicker);
    auto* saveAudio=audioPicker->findChild<QPushButton*>("confirmSourceSelection");Check(saveAudio->isEnabled());saveAudio->click();
    Wait([&]{return !outgoing->session().audioPending() && (outgoing->session().status().audio.selected.kind!=AudioKind::None)!=initiallyOn;});
    liveFrames();
    auto retained=stateFor(blairInput,c);Check(retained && retained->granted==screenshare::input::Gamepad);
    Check(outgoing->session().status().capture.revision==original.capture.revision && incoming->isVisible());
    CaptureSelection replacement=original.capture.selected;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    QProcess replacementWindow;replacementWindow.start(QCoreApplication::applicationFilePath(),{"--room-source-fixture"});
    Check(replacementWindow.waitForStarted() && replacementWindow.waitForReadyRead(5000));
    replacement.kind=CaptureKind::Window;replacement.window=replacementWindow.readLine().trimmed().toULongLong();Check(replacement.window!=0);
#endif
    auto* changePicker=openReplacement();
    toggleAudio(changePicker);
    auto verifySwitchRelease=holdPublishedInput(2);
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    auto* kinds=changePicker->findChild<QButtonGroup*>("SourceKinds");kinds->button(1)->click();
    auto* list=changePicker->findChild<QListWidget*>("SourceCards");
    const auto items=list->findItems(QString("ScreenShare chooser test %1").arg(replacementWindow.processId()),Qt::MatchExactly);
    Check(items.size()==1);list->setCurrentItem(items.front());
    auto* confirm=changePicker->findChild<QPushButton*>("confirmSourceSelection");Check(confirm->isEnabled());confirm->click();
#else
    Check(changePicker->findChild<QPushButton*>("confirmSourceSelection")->isEnabled());
    replacement.kind=CaptureKind::Window;replacement.window=22;
    changePicker->chosen(replacement);changePicker->accept(); // Deterministic media fixture has no OS window list.
#endif
    auto editingSource=stateFor(blairInput,c);
    Check(editingSource && !editingSource->granted && !editingSource->hostInputEnabled && !blairInput->Grant(c,screenshare::input::Gamepad));
    Wait([&]{const auto capture=outgoing->session().status().capture;return !outgoing->session().capturePending() &&
        capture.revision==original.capture.revision+1 && capture.selected.window==replacement.window;});
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    Wait([&]{auto updated=roomStill();return !updated.isNull() && updated!=originalStill;});
#endif
    Wait([&]{return !outgoing->session().audioPending() && (outgoing->session().status().audio.selected.kind!=AudioKind::None)==initiallyOn;});
    Check(media(*blair,true)==outgoing && media(*casey,false)==observer && media(*blair,false)==incoming && incoming->isVisible() &&
        outgoing->session().status().roomId==original.roomId && outgoing->session().status().activePeers==original.activePeers);
    Wait([&]{auto state=stateFor(blairInput,c);return state && state->ready && !state->granted;});
    verifySwitchRelease();
    liveFrames();
    if(verifyPresentation) {
        casey->window().raise();casey->window().activateWindow();
        auto* video=dynamic_cast<VideoFrameWidget*>(observer->findChild<QWidget*>("roomVideo"));Check(video);
        const auto shown=video->presentedFrameCount();Wait([&]{return video->presentedFrameCount()>=shown+3;});
    }
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    auto* failurePicker=openReplacement();auto invalid=replacement;invalid.window=1;
    failurePicker->chosen(invalid);failurePicker->accept();
    Wait([&]{return !outgoing->session().capturePending();});
    Check(outgoing->session().status().capture.selected.window==replacement.window && outgoing->session().status().capture.revision==original.capture.revision+1);
    liveFrames();
#endif
    // Alice watches Blair in fullscreen PiP while still publishing to Blair.
    // A remote stop must retire that window and leave Alice's own share live.
    auto* aliceSurface=media(*alice,false)->findChild<QWidget*>("roomVideo");
    button(*alice,"sessionPictureInPicture")->click();
    QPointer<QWidget> endingPlayer=aliceSurface->window();
    Check(endingPlayer->objectName()=="pictureInPicture");
    QKeyEvent enterFull(QEvent::KeyPress,Qt::Key_F,Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier);
    QApplication::sendEvent(aliceSurface,&enterFull);
    Wait([&]{return endingPlayer->isFullScreen() && alice->window().isMinimized();});
    // When the watched publication ends, return to the only other live share, even if watched before.
    auto verifyStopRelease=holdPublishedInput(3);
    const auto aliceStream=media(*alice,true)->session().status().roomId;
    const auto previousFrames=incoming->session().frameStatistics().received;
    button(*blair,"stopSharedScreen")->click();
    auto ended=stateFor(blairInput,c);
    Check((!ended || (!ended->ready && !ended->granted)) && !blairInput->Grant(c,screenshare::input::Gamepad));
    verifyStopRelease();
    Wait([&]{auto* fallback=media(*casey,false);return !media(*blair,true) && fallback &&
        fallback->session().status().roomId==aliceStream && fallback->session().frameStatistics().received>=3;});
    Check(media(*blair,false)==incoming && incoming->isVisible());
    Wait([&]{return !endingPlayer && !media(*alice,false) && !alice->window().isMinimized();});
    Check(media(*alice,true) && media(*alice,true)->session().status().roomId==aliceStream);
    Wait([&]{return incoming->session().frameStatistics().received>previousFrames;});
    audience(*alice,{"Blair","Casey"});tileCount(*casey,a,2);
    Wait([&]{auto state=stateFor(input,c);return state && state->ready && !state->granted;});
    QPointer<RoomSessionWindow> fallback=media(*casey,false);
    Check(publish(*blair)==b && media(*blair,true)->session().status().roomId!=original.roomId);
    watch(*alice,b);audience(*blair,{"Alice"});
    Check(fallback && fallback==media(*casey,false) && fallback->isVisible());
    watch(*casey,b);
    Wait([&]{auto state=stateFor(media(*blair,true)->session().input(),c);return state && state->ready && !state->granted;});
    auto remainingInput=media(*blair,true)->session().input();
    Check(remainingInput->Grant(c,screenshare::input::Gamepad));
    const auto creator=a.toStdString();
    Wait([&]{auto s=stateFor(remainingInput,creator);return s && s->ready;});
    Check(remainingInput->Grant(creator,screenshare::input::Gamepad));
    const auto peer=b.toStdString();
    Wait([&]{auto s=stateFor(media(*alice,false)->session().input(),peer);return s && s->granted==screenshare::input::Gamepad;});
    auto* watchedBlair=media(*casey,false);
    auto viewerInput=watchedBlair->session().input();
    Wait([&]{auto s=stateFor(viewerInput,peer);return s && s->granted==screenshare::input::Gamepad;});
    const auto permission=stateFor(viewerInput,peer)->permission;
    auto checkPlaybackAndControl=[&]{
        Check(media(*casey,false)==watchedBlair);
        const auto frames=watchedBlair->session().frameStatistics().received;
        screenshare::input::Event pad;pad.kind=screenshare::input::Kind::Pad;
        pad.buttons=blairPad->buttons==0x1000?0x2000:0x1000;
        Wait([&]{Check(viewerInput->SubmitIfCurrent(peer,permission,pad));
            return blairPad->buttons==pad.buttons && watchedBlair->session().frameStatistics().received>=frames+3;});
    };
    checkPlaybackAndControl();
    auto waitForHandoff=[&](auto done,std::chrono::seconds limit){
        const auto until=std::chrono::steady_clock::now()+limit;
        while(!done()){
            Check(std::chrono::steady_clock::now()<until);
            checkPlaybackAndControl();
        }
    };
    if(hostHandoff){
        drop(a.toStdString(),"outage"); // Roster unavailable for 38s. Neither media connection was dropped.
        auto* badge=button(*casey,"toggleSharedRoomPeople");
        Wait([&]{return badge->text()=="2 online";});
        waitForHandoff([&]{return badge->text()=="3 online" || !alice->browser()->inRoom();},55s);
        Check(alice->browser()->inRoom());checkHost(*alice,"Alice",true,2);
        audience(*alice,{"Blair"});audience(*blair,{"Alice","Casey"});
        drop(a.toStdString(),"expire"); // Let the real 90s membership grace and cleanup alarm run.
        waitForHandoff([&]{return sections(tabsFor(*blair)).contains("Room");},135s);
        checkHost(*blair,"Blair",true,1);checkHost(*casey,"Blair",false,1);
        audience(*blair,{"Casey"});tileCount(*casey,b,1);
        Check(!stateFor(remainingInput,creator));
        checkPlaybackAndControl();
        Wait([&]{return !alice->browser()->inRoom();});
        alice->browser()->OpenJoin(id);button(*alice,"joinV2Room")->click();
        Wait([&]{auto* v=media(*alice,false);return v && v->session().frameStatistics().received>=3;});
        const auto returning=media(*alice,false)->session().status().peerId;
        Check(returning!=creator && !media(*alice,true));
        checkHost(*alice,"Blair",false,2);checkHost(*blair,"Blair",true,2);
        audience(*blair,{"Alice","Casey"});tileCount(*casey,b,2);
        Wait([&]{auto s=stateFor(remainingInput,returning);return s && s->ready && !s->granted;});
        checkPlaybackAndControl();
        for(auto* participant:{alice.get(),casey.get(),blair.get()})if(participant->browser()->inRoom()){
            button(*participant,"leaveSharedRoom")->click();Wait([&]{return !participant->browser()->inRoom();});
        }
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        replacementWindow.closeWriteChannel();Check(replacementWindow.waitForFinished(5000));
#endif
        return;
    }
    // Keep a separate Home subscription open during the live moderator handoff.
    RoomApplication directoryGuest(origin, Factory(std::make_shared<proof::AudioEvidence>()),true,
                             profiles.filePath("directory-guest.ini"),false,true);
    directoryGuest.show();
    auto* home=directoryGuest.home();
    Wait([&]{return directoryGuest.browser()->supportsSharedRooms() && home->findChild<QFrame*>("HomeRoomRow");});
    QPointer<QFrame> observedRow=home->findChild<QFrame*>("HomeRoomRow");
    Check(observedRow->property("roomId").toString()==id);
    Check(observedRow->findChild<QLabel*>("HomeHostNickname")->text()=="Hosted by Alice");
    home->findChild<QLineEdit*>("roomSearch")->setText("Blair");
    Check(observedRow->isHidden());
    auto* changing=openSettings(*blair,{"Playback","Sharing"},"Playback");
    tileArea->setMaximumWidth(100);Wait([&]{return switcher->isVisible();});
    choices->popup(switcher->mapToGlobal(QPoint()));auto* departed=choiceFor(a);Check(departed && departed->isEnabled());
    std::optional<bool> aliceLeft;
    alice->window().sessionChanged = [&](bool left) {
        if (!alice->window().hasActiveSession()) aliceLeft = left;
    };
    button(*alice,"leaveSharedRoom")->click();
    Wait([&]{return !alice->browser()->inRoom() && !media(*blair,false);});
    Check(aliceLeft == true);
    alice->window().sessionChanged = {};
    Wait([&]{return changing->isVisible() && sections(changing)==QStringList{"Sharing","Room"};});
    Wait([&]{return choices->isVisible() && !departed->isEnabled() && departed->text().endsWith("(ended)");});
    Check(choiceFor(a)==departed && choiceFor(b)->isEnabled());choices->hide();tileArea->setMaximumWidth(QWIDGETSIZE_MAX);
    closeSettings(*blair);
    Wait([&]{return observedRow && observedRow->isVisible() &&
        observedRow->findChild<QLabel*>("HomeHostNickname")->text()=="Hosted by Blair";});
    Check(observedRow->findChild<QLabel*>("HomeRoomAvatar")->text()=="B");
    directoryGuest.window().close(); Wait([&]{return directoryGuest.finished();});
    audience(*blair,{"Casey"});tileCount(*casey,b,1);
    Wait([&]{return !stateFor(remainingInput,creator);});
    checkPlaybackAndControl();
    auto* surviving=media(*casey,false); Check(surviving);
    const auto before=surviving->session().frameStatistics().received;
    Wait([&]{return surviving->session().frameStatistics().received>=before+5;});
    // Casey is publishing to Blair, watching Blair, and controlling Blair's game when leaving.
    Check(publish(*casey)==QString::fromStdString(c));
    const auto departedStream=media(*casey,true)->session().status().roomId;
    audience(*casey,{"Blair"});watch(*blair,QString::fromStdString(c));
    Wait([&]{auto state=stateFor(remainingInput,c);return state && state->ready;});
    Wait([&]{auto state=stateFor(surviving->session().input(),b.toStdString());return state && state->granted==screenshare::input::Gamepad;});
    QPointer<QDialog> obsolete=openRemoval(*blair,"Casey");
    drop(peer,"room");
    Wait([&]{return !obsolete->findChild<QPushButton*>("confirmViewerRemoval")->isEnabled();});
    Wait([&]{return obsolete->findChild<QPushButton*>("confirmViewerRemoval")->isEnabled();});
    button(*casey,"leaveSharedRoom")->click();Wait([&]{return !casey->browser()->inRoom();});
    Wait([&]{return !obsolete || !obsolete->isVisible();});
    audience(*blair,{});tileCount(*blair,b,0);
    Wait([&]{return !media(*blair,false);});
    casey->browser()->OpenJoin(id);button(*casey,"joinV2Room")->click();
    Wait([&]{auto* v=media(*casey,false);return v && v->session().frameStatistics().received>=3;});
    const auto rejoined=media(*casey,false)->session().status().peerId;
    Check(!media(*casey,true)); // Rejoining with the same nickname must not restart screen capture.
    Check(rejoined!=c);audience(*blair,{"Casey"});tileCount(*casey,b,1);
    Wait([&]{auto state=stateFor(remainingInput,rejoined);return !stateFor(remainingInput,c) && state && state->ready && !state->granted;});
    openSettings(*casey,{"Playback"},"Playback");
    roomPage(*blair)->shortcut(GlobalShortcuts::Share,true);
    Wait([&]{return !media(*casey,false) && !media(*blair,true);});
    Check(!tabsFor(*casey)->isVisible() && !button(*casey,"openSessionSettings")->isVisible());
    openSettings(*blair,{"Room"},"Room");closeSettings(*blair);
    Check(casey->browser()->inRoom() && blair->browser()->inRoom());
    checkHost(*blair,"Blair",true,1); checkHost(*casey,"Blair",false,1);
    Check(publish(*casey)==QString::fromStdString(rejoined));
    Check(media(*casey,true)->session().status().roomId!=departedStream);
    audience(*casey,{"Blair"});tileCount(*blair,QString::fromStdString(rejoined),1);
    auto* previewAudience=button(*casey,"roomAudience");
    previewAudience->click();
    Wait([&]{auto* choice=previewAudience->findChild<QToolButton*>("audienceCapability");
        return choice && choice->isVisible() && !choice->isEnabled() && choice->accessibleName().startsWith("Off");});
    previewAudience->findChild<QMenu*>()->hide();
    // Blair watches Casey while both Casey and Alice watch and control Blair.
    Check(publish(*blair)==b);
    watch(*casey,b);
    alice->browser()->OpenJoin(id);button(*alice,"joinV2Room")->click();watch(*alice,b);
    audience(*blair,{"Alice","Casey"});tileCount(*alice,b,2);
    auto hostInput=media(*blair,true)->session().input();
    auto* otherVideo=media(*alice,false);
    const auto other=otherVideo->session().status().peerId;
    {
        using namespace screenshare::input;
        auto ac=otherVideo->session().input(),cc=media(*casey,false)->session().input();
        Wait([&]{auto x=stateFor(ac,peer),y=stateFor(cc,peer);return x && y && x->ready && y->ready;});
        Check(ac->Request(peer,Mouse) && cc->Request(peer,Mouse|Gamepad));
        Wait([&]{auto x=stateFor(hostInput,other),y=stateFor(hostInput,rejoined);
            return x && y && x->requested==Mouse && y->requested==(Mouse|Gamepad);});
        auto* manager=media(*blair,true)->inputControls();
        const DesktopTarget geometry{1,0,0,0,0,320,180};blairTarget->Publish(geometry);
        Check(manager->changePeerAccess(QString::fromStdString(other),Mouse,RoomGamepadControl::PeerAction::Allow));
        Wait([&]{return stateFor(ac,peer)->granted==Mouse;});
        // Casey's controller can be approved while their mouse request waits for Alice.
        auto* allow=button(*blair,"allowRoomInput");
        Wait([&]{return allow->isVisible() && allow->isEnabled() && allow->accessibleName().contains("Casey requested controller");});
        allow->click();Wait([&]{return stateFor(cc,peer)->granted==Gamepad;});
        Wait([&]{return !allow->isEnabled() && allow->accessibleName().contains("Casey requested mouse");});
        Check(manager->changePeerAccess(QString::fromStdString(other),Mouse,RoomGamepadControl::PeerAction::Revoke));
        Wait([&]{return allow->isEnabled();});blairTarget->Publish(geometry);allow->click();
        Wait([&]{return stateFor(cc,peer)->granted==(Mouse|Gamepad) && !stateFor(ac,peer)->granted;});
        hostInput->Revoke(rejoined);Wait([&]{return !stateFor(cc,peer)->granted;});
    }
    for(const auto& who:{other,rejoined}){
        Wait([&]{auto s=stateFor(hostInput,who);return s && s->ready;});
        Check(hostInput->Grant(who,screenshare::input::Gamepad));
    }
    const auto removedPort=media(*casey,false)->session().input(),otherPort=otherVideo->session().input();
    const auto kickedStream=media(*casey,true)->session().status().roomId;
    auto granted=[&](auto port){auto s=stateFor(port,peer);return s && s->granted==screenshare::input::Gamepad;};
    Wait([&]{return granted(removedPort) && granted(otherPort);});
    const auto removedGrant=stateFor(removedPort,peer)->permission,otherGrant=stateFor(otherPort,peer)->permission;
    const auto releases=blairPad->released.load();
    {
        auto* native=media(*blair,false)->findChild<QWidget*>("D3DVideoSurface");Check(native);
        const auto size=blair->window().size();
        auto* dialog=openRemoval(*blair,"Casey");
        auto* panel=dialog->findChild<QWidget*>("SessionPopupPanel");
        auto overlap=[&]{return native->rect().intersected(QRect(native->mapFromGlobal(panel->mapToGlobal(QPoint())),panel->size()));};
        for(auto delta:{QSize(0,0),QSize(-80,-60),QSize(0,0)}){
            blair->window().resize(size+delta);QApplication::processEvents();
            Check(!overlap().isEmpty() && !native->mask().isEmpty() && !native->mask().intersects(overlap()));
        }
        const auto covered=overlap().center();dialog->reject();
        Wait([&]{return native->mask().isEmpty() || native->mask().contains(covered);});
    }
    auto* confirmation=openRemoval(*blair,"Casey");
    button(*casey,"TitleProfile")->click();
    auto* nickname=casey->window().findChild<QLineEdit*>("profileNickname");Check(nickname && nickname->isVisible());
    nickname->setText("Alice");
    Wait([&]{for(auto* label:confirmation->findChildren<QLabel*>())
        if(label->text().contains("Alice · "+QString::fromStdString(rejoined).left(5)))return true;return false;});
    nickname->setText("Casey");button(*casey,"preferencesBack")->click();
    audience(*blair,{"Alice","Casey"});
    drop(rejoined,"outage"); // Only the room roster is offline. Both media sessions are still active.
    Wait([&]{return button(*blair,"toggleSharedRoomPeople")->text()=="2 online";});
    audience(*blair,{"Alice","Casey"});
    confirmation->findChild<QPushButton*>("confirmViewerRemoval")->click();
    audience(*blair,{"Alice"});tileCount(*alice,b,1);
    Wait([&]{return !media(*blair,false) && !stateFor(hostInput,rejoined) && blairPad->released>releases;});
    for(auto* app:{blair.get(),alice.get()})
        for(auto* tile:app->window().findChildren<QPushButton*>("watchMember"))Check(tile->property("peer")!=QString::fromStdString(rejoined));
    Check(otherVideo==media(*alice,false));
    const auto frameBefore=otherVideo->session().frameStatistics().received;
    screenshare::input::Event press;press.kind=screenshare::input::Kind::Pad;press.buttons=0x2000;
    Wait([&]{Check(otherPort->SubmitIfCurrent(peer,otherGrant,press));return blairPad->buttons==press.buttons &&
        otherVideo->session().frameStatistics().received>=frameBefore+3;});
    Wait([&]{return !casey->browser()->inRoom();});
    Check(!media(*casey,true) && !media(*casey,false) && !removedPort->SubmitIfCurrent(peer,removedGrant,press));
    Wait([&]{for(auto* label:casey->window().findChildren<QLabel*>("ToastText"))
        if(label->isVisible() && label->text()=="You were removed from the room.")return true;return false;});
    // Same invite, same window and nickname. Only the remaining stream is automatically selected.
    casey->browser()->OpenJoin(MakeRoomLink(id));button(*casey,"joinV2Room")->click();
    Wait([&]{return button(*casey,"shareRoomScreen") && button(*casey,"shareRoomScreen")->isVisible();});
    for(auto* label:casey->window().findChildren<QLabel*>("ToastText"))
        Check(!label->isVisible() || label->text()!="You were removed from the room.");
    Wait([&]{auto* v=media(*casey,false);return v && v->session().frameStatistics().received>=3;});
    const auto fresh=media(*casey,false)->session().status().peerId;
    Check(fresh!=rejoined && !media(*casey,true));
    for(auto* app:{casey.get(),blair.get(),alice.get()})
        for(auto* tile:app->window().findChildren<QPushButton*>("watchMember"))Check(tile->property("peer")==b);
    audience(*blair,{"Alice","Casey"});tileCount(*alice,b,2);
    const auto freshPort=media(*casey,false)->session().input();
    Wait([&]{auto s=stateFor(hostInput,fresh),v=stateFor(freshPort,peer);
        return s && v && s->ready && v->ready && !s->granted && !v->granted && !s->requested && !v->requested;});
    Check(!stateFor(hostInput,rejoined) && !removedPort->SubmitIfCurrent(peer,removedGrant,press) && !freshPort->Submit(peer,press));
    Check(freshPort->Request(peer,screenshare::input::Gamepad));
    Wait([&]{auto s=stateFor(hostInput,fresh);return s && s->requested==screenshare::input::Gamepad;});
    Check(hostInput->Grant(fresh,screenshare::input::Gamepad));
    Wait([&]{return granted(freshPort);});
    Check(!removedPort->SubmitIfCurrent(peer,removedGrant,press));
    Check(publish(*casey)==QString::fromStdString(fresh) && media(*casey,true)->session().status().roomId!=kickedStream);
    audience(*casey,{"Blair"});
    Check(otherVideo==media(*alice,false));
    const auto afterRejoin=otherVideo->session().frameStatistics().received;
    press.buttons=0x1000;
    Wait([&]{Check(otherPort->SubmitIfCurrent(peer,otherGrant,press));return blairPad->buttons==press.buttons &&
        otherVideo->session().frameStatistics().received>=afterRejoin+3;});
    button(*casey,"leaveSharedRoom")->click();Wait([&]{return !casey->browser()->inRoom();});
    audience(*blair,{"Alice"});tileCount(*alice,b,1);
    std::optional<bool> removedLeft;
    alice->window().sessionChanged = [&](bool left) {
        if (!alice->window().hasActiveSession()) removedLeft = left;
    };
    confirmRemoval(*blair,"Alice",true);Wait([&]{return !alice->browser()->inRoom();});
    Check(removedLeft == false);
    alice->window().sessionChanged = {};
    audience(*blair,{});tileCount(*blair,b,0);
    button(*blair,"leaveSharedRoom")->click(); Wait([&]{return !blair->browser()->inRoom();});
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    replacementWindow.closeWriteChannel();Check(replacementWindow.waitForFinished(5000));
#endif
}
int main(int argc, char** argv) {
    if(auto result=quiet_test::RunOnPrivateDesktop())return *result;
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))qputenv("QT_QPA_PLATFORM","offscreen");
#endif
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
    if(argc>=2 && std::string_view(argv[1]).starts_with("http") && qEnvironmentVariableIsSet("SCREENSHARE_PRIVATE_TEST_DESKTOP")) {
        std::cerr<<"Native capture requires a composited display. For quiet coverage, use RoomUiTests.exe with the same scenario and media mode. "
            <<"For native pixels, run on a dedicated desktop with SCREENSHARE_VISIBLE_TESTS=1. No test windows were opened.\n";
        return 2;
    }
    if(argc==2 && std::string(argv[1])=="--room-source-fixture") {
        proof::TestWindow window;const auto title=L"ScreenShare chooser test "+std::to_wstring(GetCurrentProcessId());
        SetWindowTextW(window.handle(),title.c_str());window.Resize();
        std::cout<<reinterpret_cast<uint64_t>(window.handle())<<std::endl;std::cin.get();return 0;
    }
#endif
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString&) {});
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs); // Deterministic file-picker interaction in UI proofs.
    QApplication application(argc, argv); application.setQuitOnLastWindowClosed(false);
    QApplication::setStyle("Fusion");
    if(argc==2 && std::string_view(argv[1])=="--shortcuts"){
        try { ShortcutChecks::run(); std::cout<<"Global shortcut registration passed\n";return 0; }
        catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    }
    if(argc==2 && (std::string_view(argv[1])=="--player-window" || std::string_view(argv[1])=="--player-monitors")) {
        try { PlayerWindowScenario(std::string_view(argv[1])=="--player-monitors");std::cout<<"Player window passed\n";return 0; }
        catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    }
    if(argc==2 && std::string(argv[1])=="--game-mouse-unlock") {
        try { GameMouseUnlockScenario();std::cout<<"Game mouse unlock and recapture passed\n";return 0; }
        catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    }
    if(argc==2 && std::string(argv[1])=="--source-picker-wheel") {
        try { SourcePickerWheelScenario();std::cout<<"{\"passed\":true,\"source_picker_wheel\":true}\n";return 0; }
        catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    }
    if(argc==2 && std::string(argv[1])=="--preview-quality") {
        try { HostPreviewQuality();std::cout<<"{\"passed\":true,\"preview_quality\":true}\n";return 0; }
        catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    }
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
    // Qt's offscreen backend does not enumerate the Windows font directory.
    const auto fonts = QDir(qEnvironmentVariable("WINDIR", "C:/Windows")).filePath("Fonts");
    Check(QFontDatabase::addApplicationFont(QDir(fonts).filePath("segoeui.ttf")) >= 0);
    Check(QFontDatabase::addApplicationFont(QDir(fonts).filePath("segoeuib.ttf")) >= 0);
#endif
    webrtc::LoggingConfig logging; logging.set_min_severity(webrtc::LS_NONE); logging.set_debug_severity(webrtc::LS_NONE); logging.set_log_to_stderr(false);
    webrtc::InitializeLogging(std::move(logging)); webrtc::WinsockInitializer winsock;
    if (winsock.error() || !webrtc::InitializeSSL()) return 1;
    int result = 0;
    try {
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
        if((argc==3 || argc==4) && std::string_view(argv[2])=="room-performance") {
            Check(qEnvironmentVariableIsSet("SCREENSHARE_PRIVATE_TEST_DESKTOP"));
            const auto result=room_performance::Run(QUrl(QString::fromUtf8(argv[1])),argc==4);
            std::cout<<QJsonDocument(result).toJson(QJsonDocument::Compact).constData()<<'\n';
            webrtc::CleanupSSL();return 0;
        }
#endif
        if(argc==3 && std::string(argv[2])=="source-switch") {
            CapturePreviewOwnership();
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
            screenshare::WindowsMediaRuntime mediaRuntime; Check(SUCCEEDED(mediaRuntime.result()));
            proof::TestWindow capture;captureWindow=capture.handle();
#endif
            const auto samples=SourceSwitchScenario(argv[1]);
            const QJsonObject metrics{{"passed",true},{"source_close_two_viewers",true},{"preview_ownership",true},{"steadyShare",samples},
                {"privateDesktop",qEnvironmentVariableIsSet("SCREENSHARE_PRIVATE_TEST_DESKTOP")}};
            std::cout<<QJsonDocument(metrics).toJson(QJsonDocument::Compact).constData()<<'\n';
            webrtc::CleanupSSL();return 0;
        }
        const bool hostHandoff=argc==3 && std::string(argv[2])=="shared-host-handoff";
        if (argc == 3 && (hostHandoff || std::string(argv[2]) == "shared-rooms" || std::string(argv[2]) == "shared-rooms-capture")) {
            bool verifyPresentation = false;
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
            screenshare::WindowsMediaRuntime mediaRuntime; Check(SUCCEEDED(mediaRuntime.result()));
            proof::TestWindow capture; captureWindow = capture.handle();
            verifyPresentation = hostHandoff || std::string(argv[2]) == "shared-rooms";
#endif
            QJsonObject metrics{{"passed",true},{"participants",3},{"simultaneousShares",2},{"creatorLeft",true},
                {"verifiedVisibleFrames",verifyPresentation}};
            SharedRoomsScenario(QUrl(QString::fromUtf8(argv[1])),verifyPresentation,hostHandoff,metrics);
            std::cout<<QJsonDocument(metrics).toJson(QJsonDocument::Compact).constData()<<'\n';
            webrtc::CleanupSSL(); return 0;
        }
        CapturePreviewOwnership();
        HostPreviewQuality();
        WindowPlacementChecks();
        RoomEndNoticePolicyChecks();
        Check(argc == 2 || (argc == 3 && (std::string(argv[2]) == "admission-feedback" || std::string(argv[2]) == "viewer-removal" || std::string(argv[2]) == "mutation-ack-delay" || std::string(argv[2]) == "controllers" || std::string(argv[2]) == "controllers-physical" || std::string(argv[2]) == "desktop-input" || std::string(argv[2]) == "fullscreen-escape" || std::string(argv[2]) == "native-resolution" || std::string(argv[2]) == "source-switch")));
        if(argc==2 || (argc==3 && std::string(argv[2])=="admission-feedback")) {
            DirectoryStateScenario();DirectoryAvailabilityScenario();ReportExportScenario();SourcePickerSearchScenario();SourcePickerWheelScenario();AdmissionFeedbackScenario();
        }
        WindowKeyboardControlScenario();
        ControllerLagKeepsPermission();
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        screenshare::WindowsMediaRuntime mediaRuntime; Check(SUCCEEDED(mediaRuntime.result()));
        NativePresentationRecovery();
        proof::TestWindow capture; captureWindow = capture.handle();
#endif
        if(argc==3 && std::string(argv[2])=="admission-feedback") {std::cout<<"{\"passed\":true,\"admission_feedback\":true}\n";}
        else if(argc==3 && std::string(argv[2])=="viewer-removal") {ViewerRemovalScenario(argv[1]);MutationLifecycle(argv[1]);std::cout<<"{\"passed\":true,\"viewer_removal\":true,\"input_retired\":true,\"other_viewer_continues\":true}\n";}
        else if(argc==3 && std::string(argv[2])=="native-resolution") {NativeResolutionScenario(argv[1]);std::cout<<"{\"passed\":true,\"native_resolution\":true}\n";}
        else if(argc==3 && std::string(argv[2])=="fullscreen-escape") {
            DesktopInputScenario(argv[1],true);std::cout<<"{\"passed\":true,\"fullscreen_escape\":true}\n";
        }
        else if(argc==3 && std::string(argv[2])=="desktop-input") {
            MediaFailureCleanup(argv[1]);
            DesktopInputScenario(argv[1]);std::cout<<"{\"passed\":true,\"mapped_input\":true,\"physical_input\":false}\n";
        }
        else if (argc == 3 && (std::string(argv[2]) == "controllers" || std::string(argv[2]) == "controllers-physical")) {
            const bool physicalReader = std::string(argv[2]) == "controllers-physical";
            ControllerScenario(argv[1], physicalReader);
            std::cout << "{\"passed\":true,\"controllers\":true,\"physical_input\":false,\"physicalControllerRead\":"
                      << (physicalReader ? "true" : "false") << ",\"successfulGrantCycles\":14,\"deniedGrantChecks\":1}\n";
        }
        else if (argc == 3) MutationAcknowledgementScenario(argv[1]);
        else {
        RoomSessionConfig config; config.room.origin = argv[1]; config.room.host = true;
        config.room.nickname = "UiHost"; config.room.name = "UI media";
        QTemporaryDir reports; Check(reports.isValid()); config.reportFile = reports.filePath("room-report.json");
        config.media.preferences.resolution = ResolutionMode::Fixed;
        config.media.preferences.width = 320; config.media.preferences.height = 180; config.media.preferences.fps = 30;
        auto hostAudio = std::make_shared<proof::AudioEvidence>();
        RoomSessionWindow host(config, Factory(hostAudio), true); host.show();
        DetailsSnapshotScenario();
        auto* reveal=host.findChild<QPushButton*>("showRoomReport");
        Check(reveal && reveal->isEnabled() && reveal->text()=="Open log folder");
        Check(reveal->property("logFolder").toString()==reports.path() && !QFileInfo::exists(config.reportFile));
        Wait([&] { return host.session().status().phase == RoomPhase::Active; });
        Check(!host.session().start(config));
        // Audio source changes in the picker apply even while the room is empty.
        host.findChild<QPushButton*>("sessionChangeSource")->click();
        auto* idlePicker = host.findChild<QDialog*>("SourcePickerDialog"); Check(idlePicker && idlePicker->isVisible());
        auto* idleAudioKind = host.findChild<QComboBox*>("liveAudioKind");
        idleAudioKind->setCurrentIndex(int(AudioKind::Process));
        host.findChild<QSpinBox*>("liveAudioProcess")->setValue(42);
        QMetaObject::invokeMethod(idleAudioKind,"activated",Q_ARG(int,int(AudioKind::Process)));
        Wait([&] { const auto audio=host.session().status().audio;
            return !host.session().audioPending() && audio.selected.kind==AudioKind::Process && audio.selected.processId==42; });
        Check(hostAudio->captureStarts==0 && host.session().status().audio.health.state==AudioEndpointState::Inactive);
        // A pending automatic source edit must not undo an explicit Mute click.
        idleAudioKind->setCurrentIndex(int(AudioKind::System));
        QMetaObject::invokeMethod(idleAudioKind,"activated",Q_ARG(int,int(AudioKind::System)));
        idlePicker->reject();
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        // Prepare privacy before admission of the first viewer, while no capture
        // endpoint exists. Muting must not need a viewer to activate recording.
        auto* emptyRoomMute = host.findChild<QPushButton*>("muteSharedAudio");
        Wait([&] { return emptyRoomMute->isEnabled(); }); emptyRoomMute->click();
        Wait([&] { return !host.session().audioPending() && host.session().status().audio.selected.kind == AudioKind::None; });
        Check(hostAudio->captureStarts == 0 && hostAudio->liveCaptures == 0);
        Wait([&] { return emptyRoomMute->text()=="Share audio" && host.findChild<QLabel*>("SessionSourceSummary")->text().contains("Audio muted"); });
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                host.resize(size);QCoreApplication::processEvents();
                Check(host.grab().save(QDir(output).filePath(QString("host-muted-before-join-%1.png").arg(size.width()))));
            }
        }
        AcceptReportExport(host, config.reportFile);
        { QFile saved(config.reportFile); Check(saved.open(QIODevice::ReadOnly)); const auto bytes = saved.readAll();
          Check(!bytes.contains("UiHost") && !bytes.contains("UI media"));
          Check(host.findChild<QLabel*>("roomReportResult")->text().startsWith("Saved diagnostic report:"));
          Check(reveal->isEnabled()&&QFileInfo::exists(reveal->property("reportPath").toString())); }
        Check(QFile::remove(config.reportFile) && reveal->isEnabled());
        // A failed save must not gate access to the log directory.
        Check(QDir().mkpath(config.reportFile));
        auto* failedExport = OpenReportExport(host);
        // The destination can become unusable after a file picker validates it.
        failedExport->fileSelected(config.reportFile); failedExport->reject();
        Check(host.findChild<QLabel*>("roomReportResult")->text().startsWith("Could not save") && reveal->isEnabled());
        Check(QDir().rmdir(config.reportFile));
        AcceptReportExport(host, config.reportFile);
        Check(!host.findChild<QLabel*>("roomReportResult")->property("reportError").toBool() && QFileInfo::exists(config.reportFile));
        config.room.host = false; config.room.roomId = host.session().status().roomId; config.room.nickname = "UiHost";
        auto viewerAudio = std::make_shared<proof::AudioEvidence>();
        RoomSessionWindow viewer(config, Factory(viewerAudio), true,nullptr,
            screenshare::ViewerGamepad::ConnectedDevices,screenshare::ViewerGamepad::ReadState,InputProofPresentation()); viewer.show();
        Check(viewer.findChild<QPushButton*>("showRoomReport")->isEnabled());
        unsigned original = 0, changed = 0;
        auto present = viewer.session().frameReady;
        viewer.session().frameReady = [&](auto frame) {
            Check(frame.pixels().size() == frame.width * frame.height * 3 / 2 && frame.nv12.empty());
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
            Check(bool(frame.native));
#else
            Check(bool(frame.retainedPixels));
#endif
            if (frame.width == 320) ++original; else if (frame.width == 160) ++changed; else Check(false);
            present(std::move(frame));
        };
        Wait([&] { return original >= 20 && viewerAudio->quietStreak >= 20; });
        auto* viewerExport = OpenReportExport(viewer);
        const auto framesDuringExport = original;
        Wait([&] { return original >= framesDuringExport + 10; }); // The picker must not stop media/event processing.
        viewerExport->reject();
        Check(viewerAudio->audibleBlocks == 0 && hostAudio->captureStarts == 0 && hostAudio->liveCaptures == 0);
        Wait([&] { return emptyRoomMute->isEnabled(); }); emptyRoomMute->click();
        Wait([&] { return original >= 20 && viewerAudio->audibleBlocks >= 20; });
        Check(host.session().status().audio.selected.kind==AudioKind::Process && host.session().status().audio.selected.processId==42);
        Wait([&]{return host.findChild<QLabel*>("SessionViewerCount")->text()=="1 viewer"&&host.findChild<QLabel*>("SessionSourceSummary")->text().contains("320 × 180");});
        Check(host.findChild<QLabel*>("SessionElapsed")->text().startsWith("Elapsed"));
        Wait([&] { return host.findChild<QLabel*>("roomMembers")->text().contains(QString::fromStdString(viewer.session().status().peerId)); });
        Check(host.findChild<QLabel*>("roomMembers")->text().contains(QString::fromStdString(host.session().status().peerId)));
        auto* pauseVideo=host.findChild<QPushButton*>("pauseSharedVideo");
        Wait([&]{return pauseVideo->isEnabled();});pauseVideo->click();
        Wait([&]{const auto s=host.session().status();return s.stream.preferences.videoPaused&&s.stream.peers.front().appliedVideoBitrateBps==0;});
        Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::VideoPaused &&
            viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().contains("Host paused video");});
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            for(const auto size:{QSize(740,600),QSize(1000,820)}) {
                viewer.resize(size);QCoreApplication::processEvents();
                Check(viewer.grab().save(QDir(output).filePath(QString("viewer-host-paused-%1.png").arg(size.width()))));
            }
        }
        const auto pauseDrain=std::chrono::steady_clock::now()+400ms;Wait([&]{return std::chrono::steady_clock::now()>pauseDrain;});
        const auto pausedVideoCount=original;const auto audioWhilePaused=viewerAudio->audibleBlocks.load();
        const auto pauseCheck=std::chrono::steady_clock::now()+300ms;Wait([&]{return std::chrono::steady_clock::now()>pauseCheck;});
        Check(original<=pausedVideoCount+1&&viewerAudio->audibleBlocks>audioWhilePaused);
        // A Live notice alone must not redisplay the old picture. Delay only
        // the UI consumer while the real peer continues decoding after resume.
        auto consumeAfterResume=viewer.session().frameReady;
        viewer.session().frameReady=[](auto) {};
        Wait([&]{return pauseVideo->isEnabled();});pauseVideo->click();
        Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::Live &&
            viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().contains("Resuming video");});
        viewer.session().frameReady=std::move(consumeAfterResume);
        Wait([&]{return !host.session().status().stream.preferences.videoPaused&&original>pausedVideoCount+10;});
        Wait([&]{return viewer.session().status().stream.remoteShare.state==HostShareState::Live &&
            viewer.findChild<QWidget*>("roomVideo")->accessibleDescription().isEmpty();});
        host.findChild<QPushButton*>("sessionChangeSource")->click();
        auto* sourcePicker=host.findChild<QDialog*>("SourcePickerDialog");Check(sourcePicker&&sourcePicker->isVisible());
        Check(!sourcePicker->isWindow()&&host.rect().contains(sourcePicker->geometry()));
        Check(host.findChild<QComboBox*>("liveAudioDevice")->isVisible());
        auto* sourceAudio=host.findChild<QComboBox*>("liveAudioKind");
        sourceAudio->setCurrentIndex(3);QMetaObject::invokeMethod(sourceAudio,"activated",Q_ARG(int,3));
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::None;});
        sourceAudio->setCurrentIndex(0);QMetaObject::invokeMethod(sourceAudio,"activated",Q_ARG(int,0));
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::System;});
        sourceAudio->setCurrentIndex(4);QMetaObject::invokeMethod(sourceAudio,"activated",Q_ARG(int,4));
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::SharedSource;});
        Check(!host.findChild<QComboBox*>("liveAudioDevice")->isVisible());
        auto* sharedMute=host.findChild<QPushButton*>("muteSharedAudio");
        Wait([&]{return sharedMute->isEnabled();});sharedMute->click();
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::None;});
        Wait([&]{return sharedMute->isEnabled();});sharedMute->click();
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::SharedSource;});
        sourceAudio->setCurrentIndex(0);QMetaObject::invokeMethod(sourceAudio,"activated",Q_ARG(int,0));
        Wait([&]{return !host.session().audioPending()&&host.session().status().audio.selected.kind==AudioKind::System;});
        Check(sourcePicker->findChild<QListWidget*>("SourceCards")->count()>0);
        const auto previousPickerSize=host.size();
        for(const auto size:{QSize(740,600),QSize(1000,820)}) {
            host.resize(size);QCoreApplication::processEvents();
            auto* panel=sourcePicker->findChild<QWidget*>("SessionPopupPanel");Check(panel);
            for(auto* control:sourcePicker->findChildren<QWidget*>())
                if(control->isVisibleTo(sourcePicker) && (qobject_cast<QPushButton*>(control) || qobject_cast<QLineEdit*>(control) || qobject_cast<QComboBox*>(control)))
                    Check(panel->rect().contains(QRect(control->mapTo(panel,QPoint()),control->size())));
            if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
                QDir().mkpath(output);Check(host.grab().save(QDir(output).filePath(QString("source-picker-%1.png").arg(size.width()))));
            }
        }
        host.resize(previousPickerSize);QCoreApplication::processEvents();
        sourcePicker->findChild<QPushButton*>("confirmSourceSelection")->click();
        Wait([&]{return !host.session().capturePending();});
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty()) {
            QDir().mkpath(output);
            for(const auto size:{QSize(740,600),QSize(860,500),QSize(1000,820),QSize(1200,850)}) {
                host.resize(size);viewer.resize(size);QCoreApplication::processEvents();
                Check(host.grab().save(QDir(output).filePath(QString("host-%1.png").arg(size.width()))));
                Check(viewer.grab().save(QDir(output).filePath(QString("viewer-%1.png").arg(size.width()))));
                host.findChild<QPushButton*>("openSessionSettings")->click();Wait([&]{auto* overlay=host.findChild<QWidget*>("SessionSettingsOverlay");return overlay->findChild<QWidget*>("SessionSettings")->x()==overlay->width()-qMin(520,overlay->width());});
                Check(host.grab().save(QDir(output).filePath(QString("host-settings-%1.png").arg(size.width()))));
                host.findChild<QPushButton*>("sessionSettingsBack")->click();Wait([&]{return !host.findChild<QWidget*>("SessionSettingsOverlay")->isVisible();});
                for(auto* screen:{&host,&viewer}) {
                    screen->activateWindow();Wait([&]{return QApplication::activeWindow()==screen;});
                    auto* open=screen->findChild<QPushButton*>("sessionDetails");open->setFocus(Qt::MouseFocusReason);open->click();
                    auto* popup=screen->findChild<QDialog*>("SessionDetailsPopup");Check(popup && popup->isVisible());
                    Check(screen->rect().contains(popup->geometry()));
                    auto* tabs=popup->findChild<QTabWidget*>("SessionDetailsTabs");Check(tabs && tabs->currentIndex()==0);
                    QCoreApplication::processEvents();
                    auto* overview=popup->findChild<QScrollArea*>("SessionDetailsScroll");
                    Check(overview->horizontalScrollBar()->maximum()==0);
                    const auto role=screen==&host?"host":"viewer";
                    Check(screen->grab().save(QDir(output).filePath(QString("%1-details-%2.png").arg(role).arg(size.width()))));
                    auto* folder=popup->findChild<QPushButton*>("showRoomReport");Check(folder && folder->isVisible() && folder->isEnabled());
                    const auto position=folder->mapTo(popup,QPoint());
                    overview->verticalScrollBar()->setValue(overview->verticalScrollBar()->maximum());QCoreApplication::processEvents();
                    Check(folder->mapTo(popup,QPoint())==position);
                    if(screen==&host)Check(popup->findChild<QComboBox*>("detailsViewer")->isVisible());
                    Check(screen->grab().save(QDir(output).filePath(QString("%1-details-bottom-%2.png").arg(role).arg(size.width()))));
                    overview->verticalScrollBar()->setValue(0);
                    for(int step=0;step<12;++step) {
                        QKeyEvent next(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);QApplication::sendEvent(QApplication::focusWidget(),&next);
                        Check(popup->isAncestorOf(QApplication::focusWidget()));
                    }
                    QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(popup,&escape);
                    Check(!popup->isVisible() && QApplication::focusWidget()==open);
                }
            }
        }
        Check(!viewer.findChild<QCheckBox*>("controllerConsent")->isVisible());
        Check(!viewer.findChild<QComboBox*>("controllerDevice")->isVisible());
        Check(!viewer.findChild<QPushButton*>("refreshPlaybackDevices")->isVisible());
        auto* controlsToggle=viewer.findChild<QPushButton*>("toggleSessionControls");
        controlsToggle->click();Check(!viewer.findChild<QScrollArea*>("SessionControlsScroll")->isVisible());
        controlsToggle->click();Check(viewer.findChild<QScrollArea*>("SessionControlsScroll")->isVisible());
        auto* full=viewer.findChild<QPushButton*>("sessionFullscreen");full->click();Check(viewer.isFullScreen());Check(viewer.findChild<QWidget*>("StreamFullscreen")->isVisible());Check(!viewer.findChild<QScrollArea*>("SessionControlsScroll")->isVisible());
        auto* fullVideo=viewer.findChild<QWidget*>("roomVideo");
        Toast::show(&viewer,"Controller permission granted",8000);
        auto* notice=viewer.findChild<QWidget*>("Toast");Check(notice && notice->isWindow() && notice->testAttribute(Qt::WA_ShowWithoutActivating));
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        auto* rendered=dynamic_cast<VideoFrameWidget*>(fullVideo);const auto beforeFullscreen=rendered->presentedFrameCount();
        Wait([&]{return rendered->presentedFrameCount()>beforeFullscreen+5;});
        Wait([&]{return notice->windowOpacity()>.99;});Check(notice->isVisible());
        const auto noticeHwnd=reinterpret_cast<HWND>(notice->winId());
        Check(IsWindowVisible(noticeHwnd) && (GetWindowLongPtr(noticeHwnd,GWL_EXSTYLE)&WS_EX_TOPMOST));
        Check(GetWindowLongPtr(noticeHwnd,GWL_EXSTYLE)&WS_EX_NOACTIVATE);
        if(const auto capture=qEnvironmentVariable("SCREENSHARE_NATIVE_CAPTURE");!capture.isEmpty())Check(notice->grab().save(capture));
#endif
        QKeyEvent escapeFull(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(fullVideo,&escapeFull);
        Check(!viewer.isFullScreen());Check(viewer.findChild<QScrollArea*>("SessionControlsScroll")->isVisible());
        auto click=[](QWidget* widget){const QPointF at=widget->rect().center();
            QMouseEvent down(QEvent::MouseButtonPress,at,QPointF(widget->mapToGlobal(at.toPoint())),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(widget,&down);
            QMouseEvent up(QEvent::MouseButtonRelease,at,QPointF(widget->mapToGlobal(at.toPoint())),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(widget,&up);
        };
        auto* muteAction=viewer.findChild<QPushButton*>("sessionMute");click(muteAction);
        Wait([&]{return viewer.session().status().playback.selected.muted;});
        auto* volumeSlider=viewer.findChild<QSlider*>("sessionVolume");
        auto drag=[volumeSlider](QEvent::Type type,int x,Qt::MouseButton button,Qt::MouseButtons buttons){
            const QPointF at(x,volumeSlider->height()/2);QMouseEvent event(type,at,QPointF(volumeSlider->mapToGlobal(at.toPoint())),button,buttons,Qt::NoModifier);QApplication::sendEvent(volumeSlider,&event);
        };
        drag(QEvent::MouseButtonPress,volumeSlider->width()-7,Qt::LeftButton,Qt::LeftButton);
        drag(QEvent::MouseMove,7+(volumeSlider->width()-14)*41/100,Qt::NoButton,Qt::LeftButton);
        const auto draggedVolume=volumeSlider->value();Check(draggedVolume>=39&&draggedVolume<=42);
        drag(QEvent::MouseButtonRelease,7+(volumeSlider->width()-14)*41/100,Qt::LeftButton,Qt::NoButton);
        click(muteAction);
        Wait([&]{const auto p=viewer.session().status().playback.selected;return !p.muted&&p.volume==unsigned(draggedVolume);});
        host.findChild<QPushButton*>("sessionDetails")->click();
        auto* sessionDetails=host.findChild<QDialog*>("SessionDetailsPopup");Check(sessionDetails&&sessionDetails->isVisible()&&!sessionDetails->isWindow());
        Check(!sessionDetails->findChild<QLineEdit*>("roomLink"));
        auto* reportTable=host.findChild<QTableWidget*>("peerDiagnostics");
        auto* detailTabs=sessionDetails->findChild<QTabWidget*>("SessionDetailsTabs");
        Check(detailTabs->currentIndex()==0 && !reportTable->isVisible());
        Check(sessionDetails->findChild<QLabel*>("detailsConnectionState")->text()=="Connected");
        Check(sessionDetails->findChild<QComboBox*>("detailsViewer")->currentData().toString()==QString::fromStdString(viewer.session().status().peerId));
        for(int column=0;column<reportTable->columnCount();++column)
            Check(reportTable->columnWidth(column)>reportTable->fontMetrics().horizontalAdvance(reportTable->horizontalHeaderItem(column)->text()));
        Check(host.findChild<QTabWidget*>("SessionSettingsTabs")->count()==2);
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())Check(host.grab().save(QDir(output).filePath("host-details.png")));
        QKeyEvent closeDetails(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(sessionDetails,&closeDetails);Check(!sessionDetails->isVisible());
        host.findChild<QPushButton*>("openSessionSettings")->click();
        Check(!host.findChild<QComboBox*>("liveAudioDevice")->isVisible());
        Check(!host.findChild<QComboBox*>("liveCaptureSource")->isVisible());
        auto* advancedOptions=host.findChild<QWidget*>("SessionAdvancedContent");
        auto* advancedToggle=host.findChild<QPushButton*>("sessionStreamAdvanced");
        Check(!advancedOptions->isVisible());advancedToggle->click();QCoreApplication::processEvents();
        Check(advancedOptions->isVisible()&&advancedOptions->isAncestorOf(host.findChild<QSpinBox*>("uploadBudget")));
        Check(advancedOptions->mapToGlobal(QPoint()).y()>=advancedToggle->mapToGlobal(QPoint(0,advancedToggle->height())).y());
        if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())Check(host.grab().save(QDir(output).filePath("host-settings-advanced.png")));
        advancedToggle->click();
        auto* viewerCanvas=viewer.findChild<QWidget*>("roomVideo");
        const auto fullCanvasSize=viewerCanvas->size();
        const auto canvasFillsCard=[&]{return viewerCanvas->width()>=viewerCanvas->parentWidget()->width()-4;};
        Wait(canvasFillsCard);
        Check(!viewerCanvas->mask().contains(QPoint(0,0)) && viewerCanvas->mask().contains(viewerCanvas->rect().center()));
        for(auto* window:{&host,&viewer}) {
            window->findChild<QPushButton*>("openSessionSettings")->click();
            auto* overlay=window->findChild<QWidget*>("SessionSettingsOverlay");
            auto* panel=window->findChild<QWidget*>("SessionSettings");
            Wait([&]{return panel->x()==overlay->width()-qMin(520,overlay->width());});Check(overlay->isVisible());click(panel);Check(overlay->isVisible());
            if(window==&viewer){
                auto* live=dynamic_cast<VideoFrameWidget*>(viewer.findChild<QWidget*>("roomVideo"));Check(live->isVisible());
                Check(live->size()==fullCanvasSize);
                if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())Check(viewer.grab().save(QDir(output).filePath("viewer-settings-overlay.png")));
                const auto before=viewer.session().frameStatistics().received;
                Wait([&]{return viewer.session().frameStatistics().received>before+5;});
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
                const auto presented=live->presentedFrameCount();Wait([&]{return live->presentedFrameCount()>presented+5;});
#endif
            }
            const QPointF at(4,overlay->height()/2);
            QMouseEvent outside(QEvent::MouseButtonPress,at,QPointF(overlay->mapToGlobal(at.toPoint())),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            if(window==&viewer) {
                auto* surface=viewerCanvas->findChild<QWidget*>();Check(surface);
                QMouseEvent videoClick(QEvent::MouseButtonPress,QPointF(4,4),QPointF(surface->mapToGlobal(QPoint(4,4))),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                QApplication::sendEvent(surface,&videoClick);
            } else QApplication::sendEvent(overlay,&outside);
            Wait([&]{return !overlay->isVisible();});
            if(window==&viewer)Check(viewerCanvas->size()==fullCanvasSize);
        }
        Wait(canvasFillsCard);
        host.findChild<QPushButton*>("openSessionSettings")->click();
        host.findChild<QTabWidget*>("SessionSettingsTabs")->setCurrentIndex(1);
        host.findChild<QSpinBox*>("liveViewerLimit")->setValue(5);
        Check(host.findChild<QLabel*>("capacityWarning")->isVisible());
        host.findChild<QSpinBox*>("liveViewerLimit")->setValue(4);
        Check(!host.findChild<QLabel*>("capacityWarning")->isVisible());
        host.findChild<QPushButton*>("sessionSettingsBack")->click();Wait([&]{return !host.findChild<QWidget*>("SessionSettingsOverlay")->isVisible();});
        auto* resolutionPreset=host.findChild<QComboBox*>("sessionResolutionPreset");
        auto* bitratePreset=host.findChild<QComboBox*>("sessionBitratePreset");
        const auto autoBefore=host.session().status().stream.requestedRevision;
        resolutionPreset->setCurrentIndex(resolutionPreset->findData(QSize(2560,1440)));QMetaObject::invokeMethod(resolutionPreset,"activated",Q_ARG(int,resolutionPreset->currentIndex()));
        resolutionPreset->setCurrentIndex(resolutionPreset->findData(QSize(320,180)));QMetaObject::invokeMethod(resolutionPreset,"activated",Q_ARG(int,resolutionPreset->currentIndex()));
        bitratePreset->setCurrentIndex(bitratePreset->findData(5000000));QMetaObject::invokeMethod(bitratePreset,"activated",Q_ARG(int,bitratePreset->currentIndex()));
        Wait([&]{const auto status=host.session().status();return status.stream.requestedRevision==autoBefore+1&&status.stream.preferences.width==320&&status.stream.preferences.bitrateLimitBps==5000000&&!host.session().settingsPending();});
        bitratePreset->setCurrentIndex(0);QMetaObject::invokeMethod(bitratePreset,"activated",Q_ARG(int,0));
        Wait([&]{return host.session().status().stream.preferences.bitrateMode==SettingMode::Auto&&!host.session().settingsPending();});
        auto* roomName=host.findChild<QLineEdit*>("liveRoomName");roomName->setText("Auto-saved room");QMetaObject::invokeMethod(roomName,"textEdited",Q_ARG(QString,roomName->text()));
        Wait([&]{return viewer.session().status().policy.name=="Auto-saved room"&&!host.session().roomUpdatePending();});
        auto* localDiagnostics = viewer.findChild<QLabel*>("viewerPresentationDiagnostics");
        Check(localDiagnostics);
        Wait([&] { return localDiagnostics->text().contains("do not measure end-to-end latency"); });
        Check(localDiagnostics->text().contains("Graphics errors") && localDiagnostics->text().contains("recovery backoff"));
        Check(viewer.session().frameStatistics().retained >= 20 && viewer.session().frameStatistics().converted == 0 && viewer.session().frameStatistics().repacked == 0);
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        Check(viewer.session().frameStatistics().gpuRetained >= 20 && viewer.session().frameStatistics().gpuReadbacks >= 20);
        Check(localDiagnostics->text().contains("CPU readbacks")); // Pixel assertions explicitly request this fallback.
#endif
        auto* width = host.findChild<QSpinBox*>("streamWidth"); auto* height = host.findChild<QSpinBox*>("streamHeight");
        auto* apply = host.findChild<QPushButton*>("applyStream");
        Check(width && height && apply && apply->isEnabled());
        const auto before = host.session().status().stream.requestedRevision;
        width->setValue(321); apply->click();
        Check(!host.findChild<QLabel*>("roomError")->text().isEmpty());
        Check(host.session().status().stream.requestedRevision == before);
        // Programmatic widget actions; no physical input and no per-edit queue.
        for (int i = 0; i < 100; ++i) { width->setValue(200 + (i % 10) * 2); apply->click(); }
        width->setValue(160); height->setValue(90); apply->click();
        Check(host.session().settingsPending());
        Wait([&] {
            const auto stream = host.session().status().stream;
            return changed >= 20 && stream.requestedRevision == before + 1 && stream.peers.size() == 1 &&
                stream.peers[0].observedRevision == stream.requestedRevision && !host.session().settingsPending();
        });
        host.findChild<QCheckBox*>("uploadBudgetEnabled")->setChecked(true);
        host.findChild<QSpinBox*>("uploadBudget")->setValue(160000); apply->click();
        Wait([&] { const auto stream = host.session().status().stream;
            return stream.peers.size() == 1 && stream.peers[0].appliedRevision == stream.requestedRevision && stream.peers[0].appliedVideoBitrateBps == 0;
        });
        Wait([&] { return host.findChild<QLabel*>("uploadState")->text().contains("1 viewer(s) paused"); });
        auto* diagnostics = host.findChild<QTableWidget*>("peerDiagnostics");
        Wait([&] { return diagnostics->rowCount() == 1 && diagnostics->item(0, 1)->text() == "upload-paused"; });
        diagnostics->selectRow(0);
        Check(host.findChild<QLabel*>("peerDiagnosticsDetails")->text().contains("Physical display and end-to-end latency: unknown"));
        const auto diagnosticPeer = diagnostics->item(0, 0)->data(Qt::UserRole);
        host.findChild<QPushButton*>("sessionDetails")->click();detailTabs->setCurrentIndex(1);
        Check(host.findChild<QPushButton*>("openPeerDetails")->isVisible());
        host.findChild<QPushButton*>("openPeerDetails")->click();
        auto* popup = host.findChild<QDialog*>("peerDetailsDialog");
        auto* popupText = popup->findChild<QPlainTextEdit*>("peerDetailsText");
        Check(popup->isVisible() && !popup->isModal() && popup->property("peerId") == diagnosticPeer);
        Check(popupText->toPlainText().contains("Selected-path RTT") && popupText->toPlainText().contains("not image/input latency"));
        Check(popupText->toPlainText().contains("Source scaling:") && popupText->toPlainText().contains("Active image in source canvas:"));
        const auto drainUntil = std::chrono::steady_clock::now() + 500ms;
        Wait([&] { return std::chrono::steady_clock::now() >= drainUntil; });
        const auto pausedFrames = changed;
        const auto audioBeforePause = viewerAudio->audibleBlocks.load();
        const auto pauseUntil = std::chrono::steady_clock::now() + 300ms;
        Wait([&] { return std::chrono::steady_clock::now() >= pauseUntil; });
        Check(changed <= pausedFrames + 1 && viewerAudio->audibleBlocks > audioBeforePause);
        host.findChild<QSpinBox*>("uploadBudget")->setValue(1000000); apply->click();
        const auto resumeFrames = changed;
        Wait([&] { const auto stream = host.session().status().stream;
            return changed >= resumeFrames + 10 && stream.peers[0].appliedVideoBitrateBps == 672000;
        });
        host.findChild<QCheckBox*>("uploadBudgetEnabled")->setChecked(false); apply->click();
        Wait([&] { const auto stream = host.session().status().stream;
            return !stream.preferences.aggregateUploadLimitBps && stream.peers[0].appliedVideoBitrateBps == 2000000;
        });
        Wait([&] { return diagnostics->item(0, 1)->text() == "source-observed"; });
        Wait([&] { return diagnostics->item(0, 5)->text() == QString::fromUtf8("160 × 90"); });
        Wait([&] {
            const auto stream = host.session().status().stream;
            const auto& peer = stream.peers[0];
            return peer.receiver.observation && peer.receiver.observation->presentation &&
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
                peer.receiver.observation->decoder == CodecImplementation::MfH264Hardware &&
#else
                peer.receiver.observation->decoder == CodecImplementation::MfH264Software &&
#endif
                stream.capture.state == HostMediaState::Running && peer.delivery.delivered > 0 &&
                peer.recovery.state == PeerLifecycleState::Connected && peer.appliedPreferences &&
                peer.appliedPreferences->width == 160 && peer.settingsError == SettingsApplyError::None;
        });
        Wait([&] { return popupText->toPlainText().contains("Receiver presentation:") &&
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
            popupText->toPlainText().contains("receiver decoder: mf-h264-hardware") &&
#else
            popupText->toPlainText().contains("receiver decoder: mf-h264-software") &&
#endif
            popupText->toPlainText().contains("Capture: running"); });
        // Exercise the real frontend snapshot consumer independently of the
        // native SetParameters rejection test. No production fault switch.
        Wait([&] { const auto stream = host.session().status().stream;
            return !host.session().settingsPending() && stream.peers.size() == 1 &&
                stream.peers[0].observedRevision == stream.requestedRevision &&
                stream.peers[0].appliedRevision == stream.requestedRevision;
        });
        auto partialStatus = host.session().status();
        auto rejectedPeer = partialStatus.stream.peers[0]; rejectedPeer.peerId = "rejected-fixture";
        rejectedPeer.rejected = true; rejectedPeer.settingsError = SettingsApplyError::SenderRejected;
        --rejectedPeer.appliedRevision;
        partialStatus.stream.peers.push_back(rejectedPeer);
        host.session().statusChanged(partialStatus);
        Check(host.findChild<QLabel*>("streamSettingsState")->text().contains("Some viewers could not apply"));
        Check(host.findChild<QLabel*>("streamSettingsState")->text().contains("change the setting to retry"));
        Check(diagnostics->rowCount() == 2 && diagnostics->item(1, 0)->toolTip().contains("sender-rejected"));
        host.session().statusChanged(host.session().status());
        Check(diagnostics->rowCount() == 1);
        auto failedViewer = viewer.session().status(); failedViewer.failedPeers = 1;
        viewer.session().statusChanged(failedViewer);
        Check(viewer.findChild<QLabel*>("roomPhase")->text().contains("Connection failed"));
        viewer.session().statusChanged(viewer.session().status());
        const auto source = host.session().status().stream.peers[0].source;
#ifndef SCREENSHARE_WINDOWS_UI_PROOF
        Check(source.imageLeft == 0 && source.imageTop == 0 && source.imageWidth == 160 && source.imageHeight == 90);
        Check(source.scalingPath == SourceScalingPath::Cpu && source.scaled > 0 && source.gpuScaled == 0);
        Wait([&] { return popupText->toPlainText().contains("Source scaling: cpu."); });
#else
        // The WGC fixture is 640x400 with window chrome, not the synthetic 16:9
        // source. It must preserve that taller aspect ratio with even pillarboxes.
        Check(source.imageTop == 0 && source.imageHeight == 90 && source.imageWidth > 0 && source.imageWidth < 160);
        Check(source.imageLeft > 0 && source.imageLeft % 2 == 0 && source.imageWidth % 2 == 0);
        Check(std::abs(160 - source.imageWidth - 2 * source.imageLeft) <= 2);
#endif
        Check(host.findChild<QLabel*>("peerDiagnosticsDetails")->text().contains("Receiver-reported decode"));
        Check(diagnostics->item(diagnostics->currentRow(), 0)->data(Qt::UserRole) == diagnosticPeer);
#ifdef SCREENSHARE_WINDOWS_UI_PROOF
        auto* video = static_cast<VideoFrameWidget*>(viewer.findChild<QWidget*>("roomVideo"));
        Check(video && video->presentedFrameCount() >= 20);
        Check(video->presentationStats().maximumFrameLatency == 1);
#endif
        viewer.close(); Check(viewer.session().running()); // Close waits for drain.
        Wait([&] { return !viewer.session().running() && !viewer.isVisible(); });
        Wait([&] { return popupText->toPlainText().contains("viewer has left"); });
        Check(!host.findChild<QPushButton*>("openPeerDetails")->isEnabled());
        host.findChild<QPushButton*>("stopRoom")->click();
        Wait([&] { return !host.session().running(); });
        Check(host.session().status().phase == RoomPhase::Stopped);
        host.close();
        // Hold native retirement while proving Qt continues to dispatch timers.
        std::promise<void> release; auto barrier = release.get_future().share();
        QtRoomSession held(nullptr, [barrier](auto) { return [barrier](auto, auto) { return std::make_unique<HeldRuntime>(barrier); }; }, true);
        config.room.host = true; config.room.roomId.clear();
        unsigned finished = 0, heartbeats = 0;
        held.finished = [&](const auto&) { ++finished; };
        QTimer heartbeat; QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++heartbeats; }); heartbeat.start(1);
        try {
            Check(held.start(config)); Wait([&] { return held.status().phase == RoomPhase::Active; });
            held.stop(); held.stop(); const auto previous = heartbeats;
            Wait([&] { return heartbeats >= previous + 10; });
            Check(held.running() && finished == 0);
        } catch (...) { release.set_value(); throw; }
        release.set_value(); Wait([&] { return !held.running(); }); Check(finished == 1);
        Check(held.start(config)); Wait([&] { return held.status().phase == RoomPhase::Active; });
        held.stop(); Wait([&] { return !held.running(); }); Check(finished == 2);
        BrowserScenario(QUrl(QString::fromLocal8Bit(argv[1])));
        NormalHomeScenario(QUrl(QString::fromLocal8Bit(argv[1])));
        if (qEnvironmentVariableIsSet("SCREENSHARE_SOURCE_PREVIEW_PROOF")) {
            RoomApplication app(QUrl(QString::fromLocal8Bit(argv[1])), screenshare::media::WindowsRoomRuntimeFactory, true, {}, true, true);
            app.show(); auto& browser = *app.browser();
            app.home()->findChild<QPushButton*>("HomePrimary")->click();
            auto* selectedPreview=browser.findChild<QLabel*>("createSourcePreview");
            Wait([&]{return selectedPreview->property("previewReady").toBool();});
            Check(!selectedPreview->pixmap().isNull());
            if(const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");!output.isEmpty())
                Check(browser.grab().save(QDir(output).filePath("selected-source-preview.png")));
            browser.findChild<QPushButton*>("chooseCaptureSource")->click();
            auto* picker=browser.findChild<QDialog*>("SourcePickerDialog");
            auto* cards = picker->findChild<QListWidget*>("SourceCards");
            const auto placeholder = cards->item(0)->icon().pixmap(144,80).toImage();
            QShowEvent repeatedShow; QApplication::sendEvent(&browser,&repeatedShow);
            Wait([&] { return cards->property("previewCaptureFinished").toBool(); });
            Check(cards->property("previewCaptureCount").toInt() > 0);
            const auto thumbnail = cards->item(0)->icon().pixmap(144,80).toImage();
            Check(thumbnail != placeholder);
            if (const auto output=qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS"); !output.isEmpty())
                Check(thumbnail.save(QDir(output).filePath("native-display-thumbnail.png")));
            QSet<QRgb> thumbnailColors;
            for (int y=0;y<thumbnail.height();y+=2) for (int x=0;x<thumbnail.width();x+=2) thumbnailColors.insert(thumbnail.pixel(x,y));
            Check(thumbnailColors.size()>8); // This interactive proof expects a visible desktop, not a blank capture.
            picker->findChild<QButtonGroup*>("SourceKinds")->button(1)->click();
            Check(cards->property("previewCaptureFinished").toBool());
            const auto cachedWindow = cards->item(0)->icon().cacheKey();
            auto* kinds = picker->findChild<QButtonGroup*>("SourceKinds");
            kinds->button(0)->click();
            const auto cachedDisplay = cards->item(0)->icon().cacheKey();
            for (int repeat = 0; repeat < 3; ++repeat) {
                kinds->button(1)->click();
                Check(cards->item(0)->icon().cacheKey() == cachedWindow);
                kinds->button(0)->click();
                Check(cards->item(0)->icon().cacheKey() == cachedDisplay);
                Check(cards->property("previewCaptureFinished").toBool());
            }
            browser.close();
        }
        MutationLifecycle(argv[1]);
          SourceSwitchScenario(argv[1]);
        std::cout << "{\"passed\":true,\"qt_ui\":true,\"normal_home\":true,\"browser\":true,\"directory_push\":true,\"nickname_persistence\":true,\"coalesced_settings\":true,\"responsive_stop\":true,\"restart_owner\":true,\"original_frames\":" << original << ",\"changed_frames\":" << changed << "}\n";
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    webrtc::CleanupSSL(); return result;
}

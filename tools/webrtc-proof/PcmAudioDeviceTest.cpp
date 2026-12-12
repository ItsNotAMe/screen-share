#include "media/webrtc/PcmAudioDeviceModule.h"
#include "media/audio/WasapiPcmEndpoint.h"
#include "media/audio/RoomEchoReference.h"
#include "media/audio/DefaultAudioDeviceNotification.h"
#include "SyntheticAudio.h"
#include "AudioProcessingTest.h"
#include "RoutedPcmCaptureTest.h"
#include "CaptureAudioRecoveryTest.h"
#include "RenderProgressTest.h"
#include <condition_variable>
#include <bit>
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Ownership { std::atomic<unsigned> live{0}, created{0}; std::atomic<bool> wrongThread{false}, unavailable{false}; };
class OwnedCapture final : public screenshare::media::PcmCaptureEndpoint {
    std::shared_ptr<Ownership> ownership_;
    std::thread::id owner_ = std::this_thread::get_id();
    bool stalled_;
    bool stalledStart_;
    proof::ToneCapture tone_;
public:
    OwnedCapture(std::shared_ptr<Ownership> ownership, bool stalled, bool stalledStart = false)
        : ownership_(std::move(ownership)), stalled_(stalled), stalledStart_(stalledStart) { ++ownership_->live; ++ownership_->created; }
    ~OwnedCapture() override { if (owner_ != std::this_thread::get_id()) ownership_->wrongThread = true; --ownership_->live; }
    void Start() override { if (ownership_->unavailable) throw std::runtime_error("Capture unavailable"); tone_.Start(); }
    void Start(std::stop_token stop) override {
        if (stalledStart_) {
            std::mutex mutex; std::condition_variable_any wake; std::unique_lock lock(mutex);
            wake.wait(lock, stop, [] { return false; }); throw std::runtime_error("Activation cancelled");
        }
        Start();
    }
    bool Read(screenshare::media::PcmBlock& block, std::stop_token stop) override {
        if (ownership_->unavailable) throw std::runtime_error("Capture lost");
        if (!stalled_) return tone_.Read(block, stop);
        std::mutex mutex; std::condition_variable_any wake; std::unique_lock lock(mutex);
        wake.wait(lock, stop, [] { return false; }); return false;
    }
    uint32_t DelayMs() const override { return 0; }
};
void Switches() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    auto ownership = std::make_shared<Ownership>();
    AudioSwitchControl::Factory good = [ownership] { return std::make_unique<OwnedCapture>(ownership, false); };
    AudioSwitchControl::Factory stalled = [ownership] { return std::make_unique<OwnedCapture>(ownership, true); };
    std::atomic<unsigned> processors{0};
    std::atomic<bool> failProcessor{false};
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, good,
        [&](std::unique_ptr<PcmCaptureEndpoint> endpoint) {
            ++processors; if (failProcessor) throw std::runtime_error("Injected processor startup failure");
            return ProcessMicrophone(std::move(endpoint));
        });
    auto capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    PcmBlock block; std::stop_source stop;
    Require(capture->Read(block, stop.get_token()), "Initial capture stopped");
    auto pump = [&](std::future<AudioUpdateResult>& future) {
        const auto deadline = std::chrono::steady_clock::now() + 6s;
        unsigned nonzero = 0;
        while (future.wait_for(0ms) != std::future_status::ready) {
            Require(std::chrono::steady_clock::now() < deadline && capture->Read(block, stop.get_token()), "Audio handover hung");
            if (std::any_of(block.begin(), block.end(), [](auto value) { return value != 0; })) ++nonzero;
        }
        return nonzero;
    };
    auto failure = control->Submit({}, []() -> std::unique_ptr<PcmCaptureEndpoint> { throw std::runtime_error("Injected failure"); });
    pump(failure); Require(failure.get().error == AudioUpdateError::Failed && control->Status().revision == 1, "Failed source committed");
    failProcessor = true;
    auto processingFailure = control->Submit({AudioKind::Microphone}, good); pump(processingFailure);
    Require(processingFailure.get().error == AudioUpdateError::Failed && control->Status().revision == 1 &&
        !control->Status().microphoneProcessing && ownership->live == 1, "Failed microphone processor replaced healthy system audio");
    failProcessor = false; processors = 0;
    auto timeout = control->Submit({}, stalled);
    Require(control->Submit({}, good).get().error == AudioUpdateError::Busy, "Unbounded audio requests");
    Require(pump(timeout) > 100, "Old audio interrupted while candidate stalled");
    Require(timeout.get().error == AudioUpdateError::Timeout && control->Status().revision == 1, "Missing audio did not time out");
    for (int i = 0; i < 3; ++i) {
        auto success = control->Submit({AudioKind::Microphone}, good); pump(success);
        Require(success.get().error == AudioUpdateError::None && control->Status().revision == uint64_t(i + 2), "Audio handover failed");
        Require(control->Status().microphoneProcessing && processors == unsigned(i + 1), "Microphone processing was not isolated per endpoint");
    }
    auto cancelled = control->Submit({}, stalled); capture->Read(block, stop.get_token());
    const auto beforeStop = std::chrono::steady_clock::now(); capture.reset();
    Require(cancelled.get().error == AudioUpdateError::Cancelled && std::chrono::steady_clock::now() - beforeStop < 300ms, "Audio cancellation hung");
    Require(ownership->live == 0 && !ownership->wrongThread, "Audio endpoint ownership leak");
    // Recording can restart after its last viewer leaves; successful selection persists.
    capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    Require(control->Status().revision == 4 && control->Status().selected.kind == AudioKind::Microphone, "Selection lost on recording restart");
    capture_audio_recovery_test::Pump(*capture, block, [&] { return control->Status().health.state == AudioEndpointState::Running; });
    Require(processors == 4, "Microphone processor was nested or reused on restart");
    for (auto selection : {AudioSelection{AudioKind::None}, AudioSelection{}, AudioSelection{AudioKind::Process, {}, 1}}) {
        auto bypass = control->Submit(selection, good); pump(bypass);
        Require(bypass.get().error == AudioUpdateError::None && !control->Status().microphoneProcessing && processors == 4,
            "Speech processing leaked into non-microphone capture");
    }
    auto queued = control->Submit({}, good); control->Close();
    Require(queued.get().error == AudioUpdateError::Cancelled, "Queued audio cancellation failed");
    Require(control->Submit({}, good).get().error == AudioUpdateError::Unavailable, "Closed control accepted audio");
    capture.reset(); Require(ownership->live == 0, "Restarted endpoint leaked");
    auto startingControl = std::make_shared<AudioSwitchControl>(AudioSelection{}, good);
    capture = std::make_unique<SwitchablePcmCapture>(startingControl); capture->Start();
    auto starting = startingControl->Submit({}, [ownership] { return std::make_unique<OwnedCapture>(ownership, false, true); });
    capture->Read(block, stop.get_token());
    const auto cancelStart = std::chrono::steady_clock::now(); capture.reset();
    Require(starting.get().error == AudioUpdateError::Cancelled && std::chrono::steady_clock::now() - cancelStart < 300ms && ownership->live == 0,
        "In-flight activation did not cancel promptly");
}
void InactiveAudioSelection() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    auto original = std::make_shared<Ownership>();
    auto replacement = std::make_shared<Ownership>();
    AudioSwitchControl::Factory oldSource = [original] { return std::make_unique<OwnedCapture>(original, false); };
    AudioSwitchControl::Factory newSource = [replacement] { return std::make_unique<OwnedCapture>(replacement, false); };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, oldSource);
    auto muted = control->Submit({AudioKind::None}, {});
    Require(muted.wait_for(0ms) == std::future_status::ready && muted.get().error == AudioUpdateError::None,
        "Cannot mute before the first viewer joins");
    Require(control->Status().selected.kind == AudioKind::None && control->Status().revision == 2 &&
        control->Status().health.state == AudioEndpointState::Inactive && original->created == 0,
        "Idle selection opened an endpoint or claimed active capture");
    auto capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    PcmBlock block;
    for (int i = 0; i < 5; ++i) {
        Require(capture->Read(block, {}) && std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 0; }),
            "Pre-muted recording exposed audio");
    }
    Require(original->created == 0 && control->Status().health.state == AudioEndpointState::Silent,
        "Muted recording opened the previous source");
    capture.reset();
    // The latest selection also applies when recording restarts after a departure.
    const AudioSelection selected{AudioKind::System, L"new-output"};
    auto selectedResult = control->Submit(selected, newSource).get();
    Require(selectedResult.error == AudioUpdateError::None && selectedResult.revision == 3 &&
        control->Status().selected == selected && control->Status().health.state == AudioEndpointState::Inactive && replacement->created == 0,
        "Idle replacement did not retain configuration without opening a device");
    capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    bool audible = false;
    for (int i = 0; i < 5; ++i) {
        Require(capture->Read(block, {}), "Replacement recording stopped");
        audible |= std::any_of(block.begin(), block.end(), [](auto sample) { return sample != 0; });
    }
    Require(audible && original->created == 0 && replacement->created == 1, "Restart used the previous audio source");
    capture.reset();
    // A deferred endpoint failure stays silent and never falls back to an old source.
    replacement->unavailable = true;
    Require(control->Submit(selected, newSource).get().error == AudioUpdateError::None, "Idle retry rejected");
    capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    Require(capture->Read(block, {}) && block == PcmBlock{} && control->Status().health.state == AudioEndpointState::Failed && original->created == 0,
        "Unavailable deferred source fell back or concealed its failure");
    capture.reset();
    control->Close();
    Require(control->Submit({AudioKind::None}, {}).get().error == AudioUpdateError::Unavailable,
        "Stopped room accepted an idle mute");
    Require(original->live == 0 && replacement->live == 0 && !replacement->wrongThread,
        "Idle audio selection leaked endpoint ownership");
}
void ActiveCaptureBurstReserve() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    struct Burst {
        std::mutex mutex;
        std::condition_variable_any changed;
        int16_t requested = 0, queued = 0;
        void QueueThrough(int16_t last) {
            std::unique_lock lock(mutex);
            requested = last;
            changed.notify_all();
            Require(changed.wait_for(lock, 1s, [&] { return queued == last; }), "Capture did not queue the burst");
        }
    } burst;
    class BurstCapture final : public PcmCaptureEndpoint {
        Burst& burst_;
        int16_t produced_ = 0;
    public:
        explicit BurstCapture(Burst& burst) : burst_(burst) {}
        void Start() override {}
        bool Read(PcmBlock& block, std::stop_token stop) override {
            std::unique_lock lock(burst_.mutex);
            // The producer calls Read again only after queueing the previous block.
            burst_.queued = produced_;
            burst_.changed.notify_all();
            if (!burst_.changed.wait(lock, stop, [&] { return produced_ < burst_.requested; })) return false;
            block.fill(++produced_);
            return true;
        }
        uint32_t DelayMs() const override { return 0; }
    };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, [&] { return std::make_unique<BurstCapture>(burst); });
    SwitchablePcmCapture capture(control);
    capture.Start();
    AudioThreadTask scheduling(AudioWorker::Capture);
    PcmBlock block;
    Require(capture.Read(block, {}) && block[0] == 0, "Capture did not start its paced timeline");
    burst.QueueThrough(1);
    Require(capture.Read(block, {}) && block[0] == 1, "Burst proof did not start on active PCM");

    burst.QueueThrough(9);
    Require(capture.Read(block, {}) && block[0] == 2 && capture.DroppedFrames() == 0,
        "Active capture dropped fresh PCM from an eight-block burst");

    burst.QueueThrough(19);
    Require(capture.Read(block, {}) && block[0] == 12 && capture.DroppedFrames() == 9 * 480 && capture.DelayMs() <= 80,
        "Oversized burst did not retain only the newest eight blocks");
    std::this_thread::sleep_for(100ms);
    Require(capture.Read(block, {}) && block[0] == 0, "Capture replayed stale PCM after a stall");
    burst.QueueThrough(20);
    Require(capture.Read(block, {}) && block[0] == 20 && capture.DroppedFrames() == 16 * 480,
        "Capture failed to resume fresh PCM or account for discarded blocks");
}
// A device that produces just after the old 10ms timeout used to cause one
// silence block plus one immediate captured block per read interval.
void BurstyCaptureCadence() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    class Bursty final : public PcmCaptureEndpoint {
        screenshare::ShortWait wait_;
        std::chrono::steady_clock::time_point next_;
        int16_t sequence_ = 0;
    public:
        void Start() override { next_ = std::chrono::steady_clock::now(); }
        uint32_t DelayMs() const override { return 0; }
        bool Read(PcmBlock& block, std::stop_token stop) override {
            if (sequence_ % 5 == 0) {
                next_ += 50ms;
                while (!stop.stop_requested() && std::chrono::steady_clock::now() < next_) wait_.Wait(1ms);
            }
            if(stop.stop_requested())return false;
            block.fill(++sequence_);return true;
        }
    };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, [] { return std::make_unique<Bursty>(); });
    SwitchablePcmCapture capture(control);capture.Start();
    AudioThreadTask scheduling(AudioWorker::Capture);
    int last=0, skipped=0, silent=0, gaps=0;
    for(int index=0;index<150;++index) {
        PcmBlock block;Require(capture.Read(block,{}),"Bursty capture stopped");
        if(!block[0]) {++silent;if(last)++gaps;continue;}
        if(last)skipped+=block[0]-last-1;
        last=block[0];
    }
    std::cout<<"Burst continuity: skipped="<<skipped<<" gaps="<<gaps<<" initial silence="<<silent-gaps<<" dropped="<<capture.DroppedFrames()<<'\n';
    Require(skipped==0 && gaps==0 && silent<=2,"Device packet bursts lost PCM or introduced holes");
}
void LateCaptureCadence() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    class LateCapture final : public PcmCaptureEndpoint {
    public:
        void Start() override {}
        bool Read(PcmBlock& block, std::stop_token stop) override {
            std::this_thread::sleep_for(13ms);
            block.fill(500); return !stop.stop_requested();
        }
        uint32_t DelayMs() const override { return 0; }
    };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, [] { return std::make_unique<LateCapture>(); });
    SwitchablePcmCapture capture(control); capture.Start();
    PcmBlock block; unsigned audible = 0, silent = 0;
    const auto started = std::chrono::steady_clock::now();
    for (unsigned n = 0; n < 200; ++n) {
        Require(capture.Read(block, {}), "Late capture ended");
        if (block[0]) ++audible; else ++silent;
    }
    Require(std::chrono::steady_clock::now() - started >= 1950ms,
        "Late capture and replacement silence overfed the audio timeline");
    Require(audible > 80 && silent > 5, "Late-capture regression did not exercise both PCM and timeout silence");
    std::this_thread::sleep_for(50ms);
    capture.Read(block, {});
    const auto resumed = std::chrono::steady_clock::now();
    capture.Read(block, {});
    Require(std::chrono::steady_clock::now() - resumed >= 8ms, "Capture replayed missed output slots");
    std::stop_source stop; stop.request_stop();
    Require(!capture.Read(block, stop.get_token()), "Paced capture ignored cancellation");
}
void NoSharedAudio() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    auto ownership = std::make_shared<Ownership>();
    AudioSwitchControl::Factory good = [ownership] { return std::make_unique<OwnedCapture>(ownership, false); };
    std::atomic<unsigned> forbiddenCalls{0};
    AudioSwitchControl::Factory forbidden = [&]() -> std::unique_ptr<PcmCaptureEndpoint> {
        ++forbiddenCalls; throw std::runtime_error("None invoked a device factory");
    };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{AudioKind::None}, forbidden);
    auto capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start();
    PcmBlock block;
    auto silence = [&] {
        block.fill(123); Require(capture->Read(block, {}), "Silent source stopped");
        Require(std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 0; }), "Silent source leaked audio");
    };
    silence();
    auto pump = [&](std::future<AudioUpdateResult>& result) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (result.wait_for(0ms) != std::future_status::ready) {
            Require(std::chrono::steady_clock::now() < deadline && capture->Read(block, {}), "None handover hung");
        }
    };
    auto failed = control->Submit({}, forbidden); pump(failed);
    Require(failed.get().error == AudioUpdateError::Failed && control->Status().revision == 1, "Failed resume committed");
    silence();
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
        auto resume = control->Submit({}, good); pump(resume);
        Require(resume.get().error == AudioUpdateError::None && ownership->live == 1, "Resume did not open capture");
        auto quiet = control->Submit({AudioKind::None}, forbidden); pump(quiet);
        Require(quiet.get().error == AudioUpdateError::None && ownership->live == 0 && !ownership->wrongThread,
            "None retained capture device or destroyed it on the wrong thread");
        silence();
    }
    capture.reset(); capture = std::make_unique<SwitchablePcmCapture>(control); capture->Start(); silence();
    Require(control->Status().selected.kind == AudioKind::None && forbiddenCalls == 1, "None lost on restart or invoked device factory");
    capture.reset();
    // Exercise the production Windows endpoint selector without any audio device.
    screenshare::AudioCaptureConfig config; config.source = screenshare::AudioCaptureSource::None;
    auto endpoint = WasapiPcmEndpoints(config).capture(); endpoint->Start();
    Require(endpoint->Read(block, {}), "Device-free endpoint failed");
    std::this_thread::sleep_for(50ms); // A delayed consumer may read one block, never a catch-up burst.
    endpoint->Read(block, {});
    const auto before = std::chrono::steady_clock::now();
    endpoint->Read(block, {});
    Require(std::chrono::steady_clock::now() - before >= 8ms, "Silent endpoint emitted catch-up burst");
    std::stop_source stopped; stopped.request_stop();
    Require(!endpoint->Read(block, stopped.get_token()), "Silent endpoint ignored cancellation");
    Require(std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 0; }), "Production selector did not silence capture");
}
struct PlaybackEvidence { std::atomic<int> sample{0}, live{0}, created{0}; std::atomic<bool> wrongThread{false}, entered{false}, unavailable{false}, rerouteOnWrite{false}; };
class Output final : public screenshare::media::PcmPlayoutEndpoint {
    std::shared_ptr<PlaybackEvidence> evidence_;
    std::thread::id owner_ = std::this_thread::get_id();
    bool fail_, block_, failWrite_;
    std::shared_ptr<std::atomic<uint64_t>> route_;
    uint64_t openedRoute_ = 0;
public:
    Output(std::shared_ptr<PlaybackEvidence> evidence, bool fail = false, bool block = false, bool failWrite = false,
        std::shared_ptr<std::atomic<uint64_t>> route = {})
        : evidence_(std::move(evidence)), fail_(fail), block_(block), failWrite_(failWrite), route_(std::move(route)) {
        if (route_) openedRoute_ = route_->load();
        ++evidence_->live; ++evidence_->created;
    }
    ~Output() override { if (owner_ != std::this_thread::get_id()) evidence_->wrongThread = true; --evidence_->live; }
    void Start() override { if (fail_ || evidence_->unavailable) throw std::runtime_error("Injected output startup failure"); }
    void Write(const screenshare::media::PcmBlock& block, std::stop_token stop) override {
        if (route_ && evidence_->rerouteOnWrite.exchange(false)) { ++*route_; throw std::runtime_error("Route changed during write"); }
        if (failWrite_ || evidence_->unavailable) throw std::runtime_error("Injected output write failure");
        if (block_) {
            evidence_->entered = true; std::mutex mutex; std::condition_variable_any wake; std::unique_lock lock(mutex);
            wake.wait(lock, stop, [] { return false; }); return;
        }
        evidence_->sample = block[0];
    }
    uint32_t DelayMs() const override { return 7; }
    uint32_t BufferFrames() const override { return 480; }
    uint32_t EnginePeriodUs() const override { return 10000; }
    bool DeviceChanged() const override { return route_ && route_->load() != openedRoute_; }
};
void AutomaticPlaybackRecovery() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    auto notifications = Microsoft::WRL::Make<DefaultAudioDeviceNotification>();
    Require(bool(notifications), "Notification allocation failed");
    notifications->OnDefaultDeviceChanged(eCapture, eConsole, L"microphone");
    notifications->OnDefaultDeviceChanged(eRender, eCommunications, L"communications");
    notifications->OnDeviceStateChanged(L"device", DEVICE_STATE_DISABLED);
    Require(notifications->revision() == 0, "Unrelated role/device event changed playback routing");
    notifications->OnDefaultDeviceChanged(eRender, eConsole, nullptr);
    notifications->OnDefaultDeviceChanged(eRender, eConsole, L"new-output");
    Require(notifications->revision() == 2, "Default output loss/arrival was ignored");
    auto chat = Microsoft::WRL::Make<DefaultAudioDeviceNotification>(eRender, eCommunications);
    chat->OnDefaultDeviceChanged(eRender, eConsole, L"game");
    chat->OnDefaultDeviceChanged(eCapture, eCommunications, L"microphone");
    Require(chat->revision() == 0, "Game or microphone change interrupted chat");
    chat->OnDefaultDeviceChanged(eRender, eCommunications, nullptr);
    chat->OnDefaultDeviceChanged(eRender, eCommunications, L"chat");
    Require(chat->revision() == 2, "Chat output loss/arrival was ignored");

    auto now = std::chrono::steady_clock::time_point{};
    auto evidence = std::make_shared<PlaybackEvidence>(); evidence->unavailable = true;
    PlaybackControl::Factory factory = [evidence] { return std::make_unique<Output>(evidence); };
    auto control = std::make_shared<PlaybackControl>(PlaybackSelection{L"pinned",25,true}, factory);
    {
        ControlledPcmPlayout output(control, [&] { return now; }); output.Start();
        PcmBlock block; block.fill(2000);
        Require(evidence->created == 0, "Playback start waited on output activation");
        output.Write(block, {});
        Require(evidence->created == 1 && evidence->live == 0, "Unavailable output retained resources");
        for (auto delay : {250ms,500ms,1000ms,2000ms,4000ms,5000ms,5000ms}) {
            const auto attempts = evidence->created.load();
            now += delay - 1ms; output.Write(block, {});
            Require(evidence->created == attempts, "Output retry spun before its backoff");
            now += 1ms; output.Write(block, {});
            Require(evidence->created == attempts + 1 && evidence->live == 0, "Output backoff did not retry/release failed endpoint");
        }
        Require(control->Status().revision == 1 && control->Status().health.failures == 1,
            "Automatic retries changed preferences or multiplied one outage");
        evidence->unavailable = false; now += 5000ms; output.Write(block, {});
        Require(evidence->sample == 0 && evidence->live == 1 && control->Status().health.state == AudioEndpointState::Running,
            "Automatic output recovery failed or replayed transition audio");
        output.Write(block, {}); Require(evidence->sample == 0, "Recovery lost mute");
        auto unmute = control->Submit({L"pinned",40,false}, factory); output.Write(block, {});
        Require(unmute.get().error == AudioUpdateError::None && evidence->sample == 800, "Recovery lost volume/control usability");
        evidence->unavailable = true; output.Write(block, {});
        evidence->unavailable = false; now += 250ms; output.Write(block, {});
        block.fill(4000); output.Write(block, {});
        Require(evidence->sample == 1600 && control->Status().revision == 2 && control->Status().selected.deviceId == L"pinned" &&
            control->Status().health.failures == 2, "A second outage lost settings, target or retry reset");
        evidence->unavailable = true; output.Write(block, {}); const auto attempts = evidence->created.load();
        control->Close(); now += 30s; output.Write(block, {});
        std::stop_source stop; stop.request_stop(); output.Write(block, stop.get_token());
        Require(evidence->created == attempts && control->Status().health.state == AudioEndpointState::Inactive,
            "Closed/cancelled playback reopened an endpoint");
    }
    Require(evidence->live == 0 && !evidence->wrongThread, "Automatic recovery leaked/crossed endpoint ownership");

    evidence = std::make_shared<PlaybackEvidence>(); evidence->unavailable = true;
    bool closeDuringActivation = false;
    PlaybackControl::Factory closingFactory = [&] {
        if (closeDuringActivation) control->Close();
        return std::make_unique<Output>(evidence);
    };
    control = std::make_shared<PlaybackControl>(PlaybackSelection{}, closingFactory);
    {
        ControlledPcmPlayout output(control, [&] { return now; }); output.Start();
        closeDuringActivation = true; evidence->unavailable = false; evidence->sample = -1;
        output.Write(PcmBlock{}, {});
        Require(evidence->live == 0 && evidence->sample == -1 && control->Status().health.state == AudioEndpointState::Inactive,
            "Close during initial activation installed or wrote an endpoint");
    }

    auto route = std::make_shared<std::atomic<uint64_t>>(0);
    evidence = std::make_shared<PlaybackEvidence>();
    bool changeDuringStart = true, failFirstWrite = false;
    PlaybackControl::Factory routed = [&] {
        auto endpoint = std::make_unique<Output>(evidence, false, false, failFirstWrite, route);
        if (changeDuringStart) { ++*route; changeDuringStart = false; }
        return endpoint;
    };
    control = std::make_shared<PlaybackControl>(PlaybackSelection{}, routed);
    {
        ControlledPcmPlayout output(control, [&] { return now; }); output.Start(); PcmBlock block; block.fill(3000);
        output.Write(block, {});
        output.Write(block, {});
        Require(evidence->created == 2 && evidence->live == 1 && evidence->sample == 0,
            "Default route change during startup was lost");
        *route += 3; output.Write(block, {});
        Require(evidence->created == 3 && control->Status().revision == 1 && control->Status().health.failures == 0,
            "Default-route notifications were not coalesced or changed preferences");
        output.Write(block, {}); Require(evidence->sample == 3000, "New route did not receive fresh audio");
        evidence->rerouteOnWrite = true; output.Write(block, {}); output.Write(block, {});
        Require(evidence->created == 4 && control->Status().health.failures == 0 && evidence->sample == 0,
            "Route notification during a write was treated as a device failure");
        failFirstWrite = true; ++*route; output.Write(block, {});
        Require(control->Status().health.state == AudioEndpointState::Failed && evidence->live == 0,
            "Failed route activation write was accepted");
        failFirstWrite = false;
        auto pinned = std::make_shared<PlaybackEvidence>();
        PlaybackControl::Factory pinnedFactory = [pinned] { return std::make_unique<Output>(pinned); };
        const auto oldAttempts = evidence->created.load();
        auto manual = control->Submit({L"manual-output",50,false}, pinnedFactory); output.Write(block, {});
        Require(manual.get().error == AudioUpdateError::None && pinned->sample == 1500,
            "Manual device selection did not override recovery immediately");
        ++*route; output.Write(block, {});
        Require(evidence->created == oldAttempts && pinned->created == 1, "Default changes overrode a pinned device");
        pinned->unavailable = true; output.Write(block, {});
        pinned->unavailable = false; now += 250ms; output.Write(block, {}); output.Write(block, {});
        Require(pinned->created == 2 && pinned->sample == 1500 && evidence->created == oldAttempts &&
            control->Status().selected.deviceId == L"manual-output", "Recovery fell back from the selected device");
    }
    Require(evidence->live == 0 && !evidence->wrongThread, "Routed output leaked ownership");
    std::cout << "Automatic playback: capped backoff, routing races, fresh PCM, mute/volume, manual override and cancellation passed\n";
}
void Playback() {
    using namespace screenshare::media;
    auto evidence = std::make_shared<PlaybackEvidence>();
    PlaybackControl::Factory good = [evidence] { return std::make_unique<Output>(evidence); };
    RoomEchoReference echo;
    using Source = RoomEchoReference::Source;
    auto control = std::make_shared<PlaybackControl>(PlaybackSelection{}, good,
        [&](const PcmBlock& block) { echo.Push(Source::Watched, block); });
    Require(control->Submit({}, good).get().error == AudioUpdateError::Unavailable, "Inactive playback accepted");
    {
        ControlledPcmPlayout output(control); output.Start(); PcmBlock block; block.fill(2000);
        echo.Push(Source::Voice, block);
        echo.Enable(true);
        Require(echo.Take()[0] == 0, "Inactive playback retained for voice");
        auto gain = control->Submit({L"", 25, false}, good);
        Require(control->Submit({}, good).get().error == AudioUpdateError::Busy, "Playback queue unbounded");
        output.Write(block, {});
        Require(gain.get().error == AudioUpdateError::None && evidence->sample == 500 && evidence->created == 1, "Volume changed endpoint or applied incorrectly");
        echo.Push(Source::Voice, block);
        echo.Push(Source::Shared, block);
        Require(echo.Take()[0] == 4500 && echo.Take()[0] == 0, "Missing or duplicated speaker reference");
        auto muted = control->Submit({L"", 25, true}, good); output.Write(block, {});
        Require(muted.get().error == AudioUpdateError::None && evidence->sample == 0 && evidence->created == 1, "Mute did not preserve endpoint");
        Require(echo.Take()[0] == 0, "Muted stream leaked into the speaker reference");
        auto replacement = control->Submit({L"next", 50, false}, good); output.Write(block, {});
        Require(replacement.get().error == AudioUpdateError::None && evidence->sample == 1000 && evidence->live == 1, "Output handover failed");
        Require(echo.Take()[0] == 1000, "Replacement device lost the speaker reference");
        echo.Push(Source::Shared, block);
        echo.Enable(false);
        Require(echo.Take()[0] == 0, "Mute retained a speaker reference");
        auto failed = control->Submit({L"bad", 100, false}, [evidence] { return std::make_unique<Output>(evidence, true); });
        output.Write(block, {});
        Require(failed.get().error == AudioUpdateError::Failed && evidence->sample == 1000 && control->Status().revision == 4 && evidence->live == 1, "Output rollback failed");
        auto badWrite = control->Submit({L"bad-write", 100, false}, [evidence] { return std::make_unique<Output>(evidence, false, false, true); });
        output.Write(block, {});
        Require(badWrite.get().error == AudioUpdateError::Failed && evidence->sample == 1000 && control->Status().revision == 4 && evidence->live == 1,
            "Failed first write committed replacement");
        Require(output.BufferFrames() == 480 && output.EnginePeriodUs() == 10000 && output.DelayMs() == 7, "Output diagnostics lost");
    }
    Require(evidence->live == 0 && !evidence->wrongThread, "Output ownership leaked");
    {
        ControlledPcmPlayout output(control); output.Start(); PcmBlock block; block.fill(2000);
        output.Write(block, {}); output.Write(block, {});
        Require(evidence->sample == 1000 && control->Status().selected.deviceId == L"next", "Playback settings lost on restart");
        auto pending = control->Submit({}, good); control->Close();
        Require(pending.get().error == AudioUpdateError::Cancelled && control->Submit({}, good).get().error == AudioUpdateError::Unavailable, "Output close ordering failed");
    }
    auto cancelling = std::make_shared<PlaybackControl>(PlaybackSelection{}, good);
    std::promise<void> ready; auto started = ready.get_future();
    std::jthread worker([&](std::stop_token stop) {
        ControlledPcmPlayout output(cancelling); output.Start(); ready.set_value();
        while (!stop.stop_requested()) { PcmBlock block{}; output.Write(block, stop); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    });
    started.get(); auto pending = cancelling->Submit({L"blocked"}, [evidence] { return std::make_unique<Output>(evidence, false, true); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!evidence->entered) { Require(std::chrono::steady_clock::now() < deadline, "Output did not enter blocking write"); std::this_thread::yield(); }
    worker.request_stop(); worker.join();
    Require(pending.get().error == AudioUpdateError::Cancelled && evidence->live == 0 && !evidence->wrongThread, "Output write cancellation failed");
}
void AudioRecovery() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    auto ownership = std::make_shared<Ownership>(); ownership->unavailable = true;
    AudioSwitchControl::Factory factory = [ownership] { return std::make_unique<OwnedCapture>(ownership, false); };
    auto control = std::make_shared<AudioSwitchControl>(AudioSelection{}, factory);
    auto capture = std::make_unique<SwitchablePcmCapture>(control, [] { return std::chrono::steady_clock::time_point{}; }); capture->Start();
    PcmBlock block;
    capture_audio_recovery_test::Pump(*capture, block, [&] { return control->Status().health.state == AudioEndpointState::Failed; });
    Require(control->Status().health.state == AudioEndpointState::Failed && control->Status().health.failures == 1 && ownership->live == 0,
        "Initial capture failure was hidden or retained its endpoint");
    for (int i = 0; i < 10; ++i) {
        block.fill(2000); Require(capture->Read(block, {}) && std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 0; }),
            "Failed capture did not supply silence");
    }
    Require(ownership->created == 1 && control->Status().revision == 1, "Capture retried without a user command");
    auto pump = [&](std::future<AudioUpdateResult>& result) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (result.wait_for(0ms) != std::future_status::ready)
            Require(std::chrono::steady_clock::now() < deadline && capture->Read(block, {}), "Capture retry hung");
    };
    ownership->unavailable = false;
    auto retry = control->Submit({}, factory); pump(retry);
    Require(retry.get().error == AudioUpdateError::None && control->Status().health.state == AudioEndpointState::Running &&
        ownership->live == 1 && control->Status().health.failures == 1, "Same-source capture retry failed");
    ownership->unavailable = true;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (control->Status().health.state != AudioEndpointState::Failed)
        Require(std::chrono::steady_clock::now() < deadline && capture->Read(block, {}), "Live capture failure stopped the worker");
    Require(control->Status().health.failures == 2 && ownership->live == 0, "Lost capture endpoint was retained");
    retry = control->Submit({}, factory); pump(retry);
    Require(retry.get().error == AudioUpdateError::Failed && control->Status().revision == 2, "Failed capture retry changed selection");
    ownership->unavailable = false; retry = control->Submit({}, factory); pump(retry);
    Require(retry.get().error == AudioUpdateError::None && control->Status().health.failures == 2, "Capture recovery lost failure history");
    control->Close(); capture.reset();
    Require(ownership->live == 0 && !ownership->wrongThread && control->Status().health.state == AudioEndpointState::Inactive, "Capture recovery leaked ownership");

    auto evidence = std::make_shared<PlaybackEvidence>(); evidence->unavailable = true;
    PlaybackControl::Factory outputFactory = [evidence] { return std::make_unique<Output>(evidence); };
    auto playback = std::make_shared<PlaybackControl>(PlaybackSelection{}, outputFactory);
    {
        // Keep this manual-retry proof independent of wall-clock load; automatic
        // backoff and recovery are exercised with an advanced clock separately.
        ControlledPcmPlayout output(playback, [] { return std::chrono::steady_clock::time_point{}; }); output.Start(); block.fill(2000);
        output.Write(block, {});
        Require(playback->Status().health.state == AudioEndpointState::Failed && evidence->live == 0, "Initial output failure killed recovery or retained device");
        for (int i = 0; i < 10; ++i) output.Write(block, {});
        Require(evidence->created == 1 && evidence->sample == 0 && output.BufferFrames() == 0, "Discard path retried, played or buffered failed output");
        evidence->unavailable = false;
        auto retryOutput = playback->Submit({}, outputFactory); output.Write(block, {});
        Require(retryOutput.get().error == AudioUpdateError::None && evidence->sample == 2000 && evidence->created == 2,
            "Same-device output retry did not reopen endpoint");
        evidence->unavailable = true; output.Write(block, {});
        Require(playback->Status().health.state == AudioEndpointState::Failed && playback->Status().health.failures == 2 && evidence->live == 0,
            "Output failure did not release device and keep worker alive");
        retryOutput = playback->Submit({}, outputFactory); output.Write(block, {});
        Require(retryOutput.get().error == AudioUpdateError::Failed && playback->Status().revision == 2, "Failed output retry committed settings");
        evidence->unavailable = false; retryOutput = playback->Submit({L"", 25, false}, outputFactory); output.Write(block, {});
        Require(retryOutput.get().error == AudioUpdateError::None && evidence->sample == 500 && playback->Status().health.state == AudioEndpointState::Running,
            "Recovered output lost volume or remained failed");
        playback->Close();
    }
    Require(evidence->live == 0 && !evidence->wrongThread && playback->Status().health.state == AudioEndpointState::Inactive, "Output recovery leaked ownership");
}
class Transport final : public webrtc::AudioTransport {
public:
    int32_t RecordedDataIsAvailable(const void* data, size_t frames, size_t bytes, size_t channels,
        uint32_t rate, uint32_t, int32_t, uint32_t, bool, uint32_t& level) override {
        level = 0;
        if (frames != 480 || rate != 48000 || bytes != channels * 2 || (channels != 1 && channels != 2)) { invalid = true; return -1; }
        const auto* pcm = static_cast<const int16_t*>(data);
        if (std::any_of(pcm, pcm + frames * channels, [](int16_t sample) { return std::abs(int(sample)) > 20; })) ++audible;
        else ++silent;
        ++captured; changed.notify_all(); return 0;
    }
    int32_t NeedMorePlayData(size_t frames, size_t bytes, size_t channels, uint32_t rate, void* data,
        size_t& produced, int64_t* elapsed, int64_t* ntp) override {
        produced = 0; *elapsed = *ntp = -1;
        if (frames != 480 || rate != 48000 || bytes != channels * 2) { invalid = true; return -1; }
        auto* pcm = static_cast<int16_t*>(data);
        for (size_t i = 0; i < frames; ++i) {
            const auto value = silentOutput ? int16_t(0) : int16_t(200 * std::sin(double(position_++) * 2 * 3.141592653589793 * 440 / 48000));
            for (size_t c = 0; c < channels; ++c) pcm[i * channels + c] = value;
        }
        produced = frames * channels; ++played; changed.notify_all(); return 0;
    }
    void PullRenderData(int, int, size_t, size_t, void*, int64_t*, int64_t*) override { invalid = true; }
    template<class Predicate> void Wait(Predicate predicate) {
        std::unique_lock lock(mutex);
        Require(changed.wait_for(lock, std::chrono::seconds(4), predicate), "PCM callback timeout");
    }
    std::atomic<unsigned> captured{0}, played{0}, audible{0}, silent{0};
    std::atomic<bool> invalid{false};
    std::mutex mutex;
    std::condition_variable changed;
    uint64_t position_ = 0;
    bool silentOutput = false;
};
void OutputClockCadence() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    PcmBlockPacer pacer; pacer.Start();
    screenshare::ShortWait work;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 100; ++i) {
        Require(pacer.Wait({}), "Output clock stopped");
        work.Wait(2ms); // Callback/mixing work belongs inside the 10ms period.
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "Output clock elapsed ms: " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << '\n';
    Require(elapsed >= 990ms && elapsed < 1120ms, "Output clock accumulated per-block work and wake-up overshoot");
    std::this_thread::sleep_for(50ms);
    pacer.Wait({});
    const auto resumed = std::chrono::steady_clock::now(); pacer.Wait({});
    Require(std::chrono::steady_clock::now() - resumed >= 8ms, "Output clock replayed missed slots");
    std::stop_source stop; stop.request_stop();
    Require(!pacer.Wait(stop.get_token()), "Output clock ignored cancellation");
}
// Opt-in scheduling experiment. Saturate one allowed CPU briefly; leave every
// other CPU available and never open a physical audio endpoint.
void SchedulingUnderLoad() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    DWORD_PTR allowed = 0, system = 0;
    Require(GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) && std::popcount(uint64_t(allowed)) >= 2,
        "Scheduling proof needs at least two allowed CPUs");
    const auto cpu = DWORD_PTR(std::bit_floor(uint64_t(allowed)));
    auto wrongCpu = std::make_shared<std::atomic<bool>>(false);
    class Output final : public PcmPlayoutEndpoint {
        DWORD_PTR cpu_;
        std::shared_ptr<std::atomic<bool>> wrongCpu_;
        bool pinned_ = false;
        PcmBlockPacer pacer_;
    public:
        Output(DWORD_PTR cpu, std::shared_ptr<std::atomic<bool>> wrongCpu) : cpu_(cpu), wrongCpu_(std::move(wrongCpu)) {}
        void Start() override {
            Require(SetThreadAffinityMask(GetCurrentThread(), cpu_) != 0, "Output affinity failed");
            pacer_.Start();
        }
        void Write(const PcmBlock&, std::stop_token stop) override {
            // MMCSS applies its task's affinity during registration, which runs
            // after endpoint startup. Pin the experiment after that policy.
            if (!pinned_) {
                Require(SetThreadAffinityMask(GetCurrentThread(), cpu_) != 0, "Post-registration output affinity failed");
                pinned_ = true;
            }
            if (!(cpu_ & (DWORD_PTR(1) << GetCurrentProcessorNumber()))) *wrongCpu_ = true;
            pacer_.Wait(stop);
        }
        uint32_t DelayMs() const override { return 0; }
        uint32_t BufferFrames() const override { return 2400; }
    };
    auto diagnostics = std::make_shared<PcmAudioDiagnostics>();
    PcmEndpointFactories endpoints; endpoints.playout = [cpu, wrongCpu] { return std::make_unique<Output>(cpu, wrongCpu); };
    auto adm = CreatePcmAudioDeviceModule(std::move(endpoints), diagnostics);
    Transport transport;
    struct Cleanup { webrtc::AudioDeviceModule& adm; ~Cleanup() { adm.Terminate(); } } cleanup{*adm};
    Require(adm->Init() == 0 && adm->RegisterAudioCallback(&transport) == 0 && adm->InitPlayout() == 0 &&
        adm->StartPlayout() == 0, "Scheduling output startup failed");
    transport.Wait([&] { return transport.played >= 10; });
    std::atomic<bool> loaded{false};
    std::jthread competitor([&](std::stop_token stop) {
        if (!SetThreadAffinityMask(GetCurrentThread(), cpu) || !SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST)) return;
        loaded = true;
        const auto end = std::chrono::steady_clock::now() + 750ms;
        uint64_t work = 0;
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < end) {
            for (unsigned i = 0; i < 10000; ++i) work = work * 1664525 + i + 1013904223;
            std::atomic_signal_fence(std::memory_order_seq_cst);
        }
        if (work == 123) std::cerr << work;
    });
    competitor.join();
    Require(loaded, "Scheduling competitor did not start");
    Require(!*wrongCpu, "Audio escaped the contended CPU");
    const auto played = transport.played.load(); transport.Wait([&] { return transport.played >= played + 5; });
    adm->Terminate();
    std::cout << "Single-CPU contention: maximum playback callback gap ms=" << diagnostics->maxPlayoutGapMs
        << " scheduling=" << diagnostics->playoutScheduling << '\n';
    Require(diagnostics->playoutScheduling == 1, "MMCSS unavailable in the scheduling proof");
    Require(diagnostics->maxPlayoutGapMs < 50, "CPU contention starved the 10ms audio worker beyond the 50ms output reserve");
    Require(diagnostics->playoutErrors == 0 && !transport.invalid, "Scheduling test failed audio transport");
}
void NativeCaptureSelections() {
    // Actual capture endpoints, discarded in-memory callbacks only. No render
    // endpoint starts, and no microphone/system content is written to disk.
    bool passed = true;
    for (const auto source : {screenshare::AudioCaptureSource::None, screenshare::AudioCaptureSource::SystemOutput,
                             screenshare::AudioCaptureSource::Microphone, screenshare::AudioCaptureSource::ProcessOutput}) {
        try {
            screenshare::AudioCaptureConfig config; config.source = source;
            if (source == screenshare::AudioCaptureSource::ProcessOutput) config.processId = GetCurrentProcessId();
            auto diagnostics = std::make_shared<screenshare::media::PcmAudioDiagnostics>();
            auto adm = screenshare::media::CreatePcmAudioDeviceModule(
                screenshare::media::WasapiPcmEndpoints(config), diagnostics);
            Transport transport;
            struct Cleanup { webrtc::AudioDeviceModule& adm; ~Cleanup() { adm.Terminate(); } } cleanup{*adm};
            for (const bool stereo : {false, true}) {
                Require(adm->Init() == 0 && adm->RegisterAudioCallback(&transport) == 0 &&
                    adm->SetStereoRecording(stereo) == 0 && adm->InitRecording() == 0, "Native capture initialization failed");
                Require(adm->SetMicrophoneMute(false) == 0, "Capture unmute failed");
                const auto before = transport.captured.load();
                Require(adm->StartRecording() == 0, "Selected native capture unavailable");
                transport.Wait([&] { return transport.captured >= before + 10; });
                Require(adm->SetMicrophoneMute(true) == 0, "Capture mute failed");
                const auto quiet = transport.silent.load();
                transport.Wait([&] { return transport.silent >= quiet + 3; });
                adm->Terminate();
                Require(!adm->Recording() && !adm->Playing() && !transport.invalid && !transport.played,
                    "Native capture format/lifetime or unwanted playback");
            }
            Require(diagnostics->captureErrors == 0, "Native capture errors");
            std::cout << "{\"source\":\"" << screenshare::AudioCaptureSourceName(source)
                      << "\",\"passed\":true,\"captureBlocks\":" << diagnostics->capturedBlocks
                      << ",\"audiblePlayback\":false,\"audioContentSaved\":false}\n";
        } catch (const std::exception& error) {
            passed = false;
            std::cout << "{\"source\":\"" << screenshare::AudioCaptureSourceName(source) << "\",\"passed\":false}\n";
            std::cerr << screenshare::AudioCaptureSourceName(source) << ": " << error.what() << '\n';
        }
    }
    Require(passed, "One or more native capture sources failed; see per-source results");
}
void Run(bool wasapi) {
    auto diagnostics = std::make_shared<screenshare::media::PcmAudioDiagnostics>();
    auto evidence = std::make_shared<proof::AudioEvidence>();
    auto endpoints = proof::SyntheticAudio(evidence);
    if (wasapi) {
        screenshare::AudioCaptureConfig config;
        config.source = screenshare::AudioCaptureSource::ProcessOutput;
        config.processId = GetCurrentProcessId(); // Capture only this proof's silent output.
        endpoints = screenshare::media::WasapiPcmEndpoints(config);
    }
    auto adm = screenshare::media::CreatePcmAudioDeviceModule(endpoints, diagnostics);
    Transport transport;
    transport.silentOutput = wasapi; // Native endpoint tests must never play the synthetic tone.
    struct Cleanup { webrtc::AudioDeviceModule& adm; ~Cleanup() { adm.Terminate(); } } cleanup{*adm};
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
        Require(adm->Init() == 0, "ADM init failed");
        Require(adm->RegisterAudioCallback(&transport) == 0, "Callback registration failed");
        Require(adm->SetStereoRecording(cycle != 1) == 0 && adm->SetStereoPlayout(cycle != 1) == 0, "Stereo selection failed");
        Require(adm->InitPlayout() == 0 && adm->InitRecording() == 0, "PCM initialization failed");
        adm->SetMicrophoneMute(false); adm->SetSpeakerMute(false); adm->SetSpeakerVolume(255);
        const auto heard = transport.audible.load();
        const auto captured = transport.captured.load();
        Require(adm->StartPlayout() == 0, "Playout device startup failed");
        Require(adm->StartRecording() == 0, "Capture device startup failed");
        transport.Wait([&] { return wasapi ? transport.captured >= captured + 10 : transport.audible >= heard + 10; });
        adm->SetMicrophoneMute(true);
        const auto quiet = transport.silent.load();
        transport.Wait([&] { return transport.silent >= quiet + 3; });
        const auto beforeStop = std::chrono::steady_clock::now();
        adm->Terminate(); adm->Terminate();
        Require(std::chrono::steady_clock::now() - beforeStop < std::chrono::milliseconds(300), "PCM stop took too long");
        Require(!adm->Playing() && !adm->Recording() && !adm->Initialized(), "ADM remained active after termination");
        const auto stopped = transport.captured.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Require(transport.captured == stopped, "Callback occurred after termination");
    }
    Require(!transport.invalid && diagnostics->captureErrors == 0 && diagnostics->playoutErrors == 0, "PCM format or endpoint errors");
    Require(diagnostics->playoutBufferFrames > 0, "Actual playout buffer was not reported");
    std::cout << (wasapi ? "WASAPI silent endpoint lifecycle (signal fidelity not measured)" : "Synthetic") << " PCM: mono/stereo, capture mute, three lifecycle cycles passed; capture_blocks="
              << diagnostics->capturedBlocks << " output_buffer_frames=" << diagnostics->playoutBufferFrames
              << " output_engine_period_us=" << diagnostics->playoutEnginePeriodUs << '\n';
    // A bad explicit selection fails, and does not substitute another endpoint.
    if (wasapi) {
        screenshare::AudioCaptureConfig invalid;
        invalid.deviceId = L"invalid-device-id-for-proof";
        auto bad = screenshare::media::CreatePcmAudioDeviceModule(
            screenshare::media::WasapiPcmEndpoints(invalid, invalid.deviceId), std::make_shared<screenshare::media::PcmAudioDiagnostics>());
        bad->Init(); bad->InitRecording(); bad->InitPlayout();
        Require(bad->StartRecording() == -1 && bad->StartPlayout() == -1, "Invalid selection silently fell back");
        bad->Terminate();
    }
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--native-capture-silent") { NativeCaptureSelections(); return 0; }
        if (argc == 2 && std::string(argv[1]) == "--scheduling") { SchedulingUnderLoad(); return 0; }
        Require(argc == 1 || (argc == 2 && std::string(argv[1]) == "--wasapi"), "Unknown audio proof option");
        ActiveCaptureBurstReserve();
        capture_audio_recovery_test::Run();
        render_progress_test::Run(); routed_capture_test::Run(); InactiveAudioSelection(); OutputClockCadence(); BurstyCaptureCadence(); LateCaptureCadence(); audio_processing_test::Downmix(); audio_processing_test::Microphone(); Switches(); NoSharedAudio(); Playback(); AudioRecovery(); AutomaticPlaybackRecovery(); Run(argc == 2); return 0;
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

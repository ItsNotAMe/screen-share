#include "media/webrtc/VoiceSession.h"
#include "media/webrtc/MicrophoneTest.h"
#include "media/audio/RoomEchoReference.h"
#include "../tools/webrtc-proof/SyntheticAudio.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/win32_socket_init.h"
#include <iostream>

using namespace std::chrono_literals;
using namespace screenshare::media;
namespace {
// Deterministic stationary noise for measuring the live Opus monitor.
class PreviewMic final : public PcmCaptureEndpoint {
    bool silent_;
    uint32_t seed_ = 1;
public:
    explicit PreviewMic(bool silent) : silent_(silent) {}
    void Start() override {}
    uint32_t DelayMs() const override { return 0; }
    bool Read(PcmBlock& pcm, std::stop_token) override {
        for (int i = 0; i < 480; ++i) {
            seed_ = seed_ * 1664525u + 1013904223u;
            pcm[2*i] = pcm[2*i+1] = silent_ ? 0 : int16_t(int(seed_ >> 19) - 4096);
        }
        return true;
    }
};
void TestMicrophonePreview() {
    using Phase = MicrophoneTest::Phase;
    const auto wait = [](auto ready) {
        const auto until = std::chrono::steady_clock::now() + 3s;
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= until) throw std::runtime_error("Microphone test timeout");
            std::this_thread::sleep_for(2ms);
        }
    };
    auto evidence = std::make_shared<proof::AudioEvidence>();
    PcmEndpointFactories devices{[]{ return std::make_unique<PreviewMic>(true); },
                                 [evidence]{ return std::make_unique<proof::MeasuredPlayout>(evidence); }};
    {
        MicrophoneTest silent(devices);
        wait([&]{return evidence->playedBlocks>=10;});
        if (evidence->audibleBlocks || silent.phase()!=Phase::Monitoring) throw std::runtime_error("Silent monitor");
    }
    devices.capture = [evidence]{ return std::make_unique<proof::ToneCapture>(false, evidence, true); };
    {
        MicrophoneTest switched(devices);
        wait([&]{return switched.phase()==Phase::Monitoring;});
        ++evidence->captureRoute;
        wait([&]{return switched.phase()==Phase::InputError;});
        if (evidence->liveOutputs || evidence->liveCaptures) throw std::runtime_error("Changed mic stayed active");
    }
    devices.capture = []{ return std::make_unique<PreviewMic>(false); };
    {
        MicrophoneTest lostOutput(devices);
        wait([&]{return lostOutput.phase()==Phase::Monitoring;});
        ++evidence->outputRoute;
        wait([&]{return lostOutput.phase()==Phase::OutputError;});
    }
    {
        MicrophoneTest cancelled(devices);
        wait([&]{return cancelled.phase()==Phase::Monitoring;});
    }
    if (evidence->liveOutputs || evidence->playedBlocks>=500) throw std::runtime_error("Playback did not cancel");
    evidence = std::make_shared<proof::AudioEvidence>();
    devices.playout = [evidence]{ return std::make_unique<proof::MeasuredPlayout>(evidence); };
    MicrophoneTest live(devices, {}, NoiseSuppression::Off);
    double previous = 10000;
    for (auto strength : {NoiseSuppression::Off, NoiseSuppression::Low, NoiseSuppression::Moderate,
                          NoiseSuppression::High, NoiseSuppression::VeryHigh}) {
        live.SetNoiseSuppression(strength);
        const auto start = evidence->playedBlocks.load();
        wait([&]{return evidence->playedBlocks >= start+90;});
        const auto energy = evidence->renderedEnergy.load(), blocks = evidence->playedBlocks.load();
        wait([&]{return evidence->playedBlocks >= blocks+50;});
        const double rms = std::sqrt(double(evidence->renderedEnergy-energy)/(960*(evidence->playedBlocks-blocks)));
        std::cout << "Suppression " << int(strength) << " noise RMS " << rms << '\n';
        if (rms >= previous || rms <= 0 || evidence->outputStarts != 1)
            throw std::runtime_error("Noise suppression did not reduce the monitored noise");
        previous = rms;
    }
    if (live.Stop()!=Phase::Done || evidence->liveOutputs) throw std::runtime_error("Live monitor did not stop");
}

// Speech processing intentionally attenuates continuous, stationary tones.
// Use voiced bursts with a changing pitch and an envelope for speech activity.
class TestMic final : public PcmCaptureEndpoint {
    proof::ToneCapture clock_;
    unsigned block_ = 0;
    double phase_ = 0;

public:
    explicit TestMic(std::shared_ptr<proof::AudioEvidence> e) : clock_(false, std::move(e), true) {}
    void Start() override { clock_.Start(); }
    bool DeviceChanged() const override { return clock_.DeviceChanged(); }
    uint32_t DelayMs() const override { return 0; }
    bool Read(PcmBlock& block, std::stop_token stop) override {
        if (!clock_.Read(block, stop)) return false;
        const int t = block_++ % 32;
        const double gain = t < 24 ? 9000 * std::sin(t * 3.14159 / 24) : 0;
        for (size_t i = 0; i < 480; ++i) {
            phase_ += (180 + t * 4) * 6.283185 / 48000;
            block[2 * i] = block[2 * i + 1] = int16_t(gain * (std::sin(phase_) + .45 * std::sin(phase_ * 3)));
        }
        return true;
    }
};
// A speaker playing a watched stream reaches the mic 60 ms later at half
// amplitude. Only the speaker block is available to the echo canceller.
class EchoMic final : public PcmCaptureEndpoint {
    TestMic speaker_;
    std::shared_ptr<RoomEchoReference> reference_;
    std::shared_ptr<std::atomic_bool> talking_;
    std::array<PcmBlock, 6> delay_{};
    size_t index_ = 0;
    unsigned tick_ = 0;
    double phase_ = 0;
public:
    EchoMic(std::shared_ptr<proof::AudioEvidence> e, std::shared_ptr<RoomEchoReference> reference,
            std::shared_ptr<std::atomic_bool> talking)
        : speaker_(e), reference_(std::move(reference)), talking_(std::move(talking)) {}
    void Start() override { speaker_.Start(); }
    uint32_t DelayMs() const override { return 0; }
    bool Read(PcmBlock& block, std::stop_token stop) override {
        PcmBlock speaker;
        if (!speaker_.Read(speaker, stop)) return false;
        reference_->Push(RoomEchoReference::Source::Watched, speaker);
        for (size_t i = 0; i < block.size(); ++i) block[i] = delay_[index_][i] / 2;
        if (*talking_) {
            // Independent local voice mixed into the microphone only.
            const int t = tick_++ % 23;
            for (size_t i = 0; i < 480; ++i) {
                phase_ += (120 + 2 * t) * 6.283185 / 48000;
                const auto speech = int16_t(8500 * std::sin(t * 3.14159 / 23) * std::sin(phase_));
                block[2*i] += speech;
                block[2*i+1] += speech;
            }
        }
        delay_[index_] = speaker;
        index_ = (index_ + 1) % delay_.size();
        return true;
    }
};
struct Participant {
    std::shared_ptr<proof::AudioEvidence> audio = std::make_shared<proof::AudioEvidence>();
    std::shared_ptr<RoomEchoReference> reference = std::make_shared<RoomEchoReference>();
    std::shared_ptr<std::atomic_bool> talking = std::make_shared<std::atomic_bool>(false);
    VoiceSession voice;
    VoiceSession::Status state;
    explicit Participant(int id, bool echo = false)
        : voice(id, PcmEndpointFactories{[e = audio, echo, ref = reference, talk = talking]() -> std::unique_ptr<PcmCaptureEndpoint> {
                                             if (echo) return std::make_unique<EchoMic>(e, ref, talk);
                                             return std::make_unique<TestMic>(e);
                                         },
                                         [e = audio] { return std::make_unique<proof::MeasuredPlayout>(e); }}, reference, false) {}
};
void TestCall() {
    Participant a(1), b(2), c(3, true);
    std::map<int64_t, Participant*> call{{1, &a}, {2, &b}, {3, &c}};
    a.voice.SetPeers({{2, 100}, {3, 100}});
    b.voice.SetPeers({{1, 100}, {3, 100}});
    c.voice.SetPeers({{1, 0}, {2, 100}});
    std::string oldOffer;
    int retryMessages = 0;
    auto wait = [&](const char* what, auto condition, std::chrono::seconds timeout = 7s) {
        const auto until = std::chrono::steady_clock::now() + timeout;
        do {
            for (auto [id, user] : call) {
                user->state = user->voice.Poll();
                if (user->state.failed) throw std::runtime_error("Voice engine failed");
                for (auto& [to, sdp] : user->state.outgoing) {
                    const auto round = user->state.peers.at(to).round;
                    if (!round && id == 1 && to == 2) oldOffer = sdp;
                    if (round) ++retryMessages;
                    call.at(to)->voice.Receive(id, sdp, round);
                }
            }
            if (condition()) return;
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < until);
        for (auto [id, user] : call) {
            std::cerr << id << " captures " << user->audio->captureStarts << " audible " << user->audio->audibleBlocks
                      << " played " << user->audio->playedBlocks << " peak " << user->audio->lastPeak << '\n';
            for (const auto& [peer, state] : user->state.peers)
                std::cerr << "  " << peer << " connected " << state.connected << " muted " << state.muted
                          << " speaking " << state.speaking << '\n';
        }
        throw std::runtime_error(what);
    };
    wait("mesh connection", [&] {
        for (auto [id, user] : call) {
            if (user->state.peers.size() != 2 || !user->audio->playedBlocks) return false;
            for (auto& [seat, peer] : user->state.peers)
                if (!peer.connected || !peer.muted) return false;
        }
        return true;
    });
    for (auto [id, user] : call)
        if (user->audio->captureStarts) throw std::runtime_error("Muted join opened microphone");
    a.voice.SetMicrophone(true);
    wait("A to B audio", [&] { return b.audio->audibleBlocks >= 6; });
    wait("local and remote speaking indicators", [&] { return a.state.localSpeaking && b.state.peers[1].speaking; });
    if (b.state.localSpeaking || c.state.localSpeaking || c.state.peers[1].speaking)
        throw std::runtime_error("Muted participant showed speaking activity");
    if (a.audio->captureStarts != 1 || c.audio->audibleBlocks)
        throw std::runtime_error("Voice gain or capture isolation");
    for (auto level : {NoiseSuppression::VeryHigh, NoiseSuppression::Off, NoiseSuppression::Low}) {
        a.voice.SetNoiseSuppression(level);
        const auto heard = b.audio->audibleBlocks.load();
        wait("change suppression live", [&]{return b.audio->audibleBlocks>=heard+16;});
        if (a.audio->captureStarts!=1 || b.state.peers.at(1).muted) throw std::runtime_error("Suppression disrupted voice");
    }
    c.voice.SetPeers({{1, 100}, {2, 100}});
    wait("C volume restore", [&] { return c.audio->audibleBlocks >= 3; });
    // B and C hear the same non-clipping signal from A. Measure five full
    // 32-block speech cycles after the gain change reaches the audio mixer.
    c.voice.SetPeers({{1, 200}, {2, 100}});
    const auto warmup = c.audio->playedBlocks.load();
    wait("voice boost applied", [&] { return c.audio->playedBlocks >= warmup + 20; });
    const auto startB = b.audio->renderedEnergy.load(), startC = c.audio->renderedEnergy.load();
    const auto blocksB = b.audio->playedBlocks.load(), blocksC = c.audio->playedBlocks.load();
    wait("voice boost measurement", [&] {
        return b.audio->playedBlocks >= blocksB + 160 && c.audio->playedBlocks >= blocksC + 160;
    });
    const auto rmsB = std::sqrt(double(b.audio->renderedEnergy - startB) / (960 * (b.audio->playedBlocks - blocksB)));
    const auto rmsC = std::sqrt(double(c.audio->renderedEnergy - startC) / (960 * (c.audio->playedBlocks - blocksC)));
    std::cout << "Voice RMS: 100% " << rmsB << ", 200% " << rmsC << '\n';
    if (rmsB < 100 || rmsC < 1.8 * rmsB || rmsC > 2.2 * rmsB)
        throw std::runtime_error("Per-listener voice gain");
    c.voice.SetPeers({{1, 100}, {2, 100}});
    // Rebuild only A-B during live audio. Delay the old offer until the new
    // exchange and repeat the restart notification to exercise both guards.
    if (oldOffer.empty()) throw std::runtime_error("No initial voice exchange");
    const auto toC = c.audio->audibleBlocks.load();
    b.voice.SetPeers({{3, 100}}); // Lose one endpoint without retiring A's seat.
    wait("lost transport detected", [&] {
        if (!c.state.peers.at(1).connected || !c.state.peers.at(2).connected)
            throw std::runtime_error("One outage disconnected the third caller");
        const auto& ab = a.state.peers.at(2);
        return ab.failed && ab.canRetry && b.audio->quietStreak >= 15 && c.audio->audibleBlocks >= toC + 15;
    }, 40s);
    b.voice.SetPeers({{1, 100}, {3, 100}});
    constexpr int64_t retry = 1800000000123;
    a.voice.Restart(2, retry);
    b.voice.Restart(1, retry);
    b.voice.Receive(1, oldOffer);
    a.voice.Restart(2, retry);
    b.voice.Restart(1, retry - 1);
    wait("one voice link recovered", [&] {
        if (!c.state.peers.at(1).connected || !c.state.peers.at(2).connected ||
            c.state.peers.at(1).round || c.state.peers.at(2).round || a.audio->captureStarts != 1)
            throw std::runtime_error("Retry disturbed a healthy voice link");
        auto& ab = a.state.peers[2];
        auto& ba = b.state.peers[1];
        return ab.round == retry && ba.round == retry && ab.connected && ba.connected && !ba.muted &&
               !ab.canRetry && !ba.canRetry;
    });
    const auto afterB = b.audio->audibleBlocks.load(), afterC = c.audio->audibleBlocks.load();
    wait("audio after retry", [&] {
        return b.audio->audibleBlocks >= afterB + 15 && c.audio->audibleBlocks >= afterC + 15;
    });
    if (retryMessages != 2 || b.audio->captureStarts || c.audio->captureStarts)
        throw std::runtime_error("Duplicate voice negotiation or microphone activation");
    // A headset disconnect must not silently move the call to another mic.
    ++a.audio->captureRoute;
    wait("device change reported", [&] { return a.state.microphoneIssue == VoiceSession::MicrophoneIssue::DeviceChanged; });
    if (a.state.localSpeaking) throw std::runtime_error("Speech survived device change");
    wait("changed microphone muted", [&] {
        return !a.audio->liveCaptures && b.state.peers[1].muted && c.state.peers[1].muted &&
               b.audio->quietStreak >= 12 && c.audio->quietStreak >= 12;
    });
    if (a.audio->captureStarts != 1) throw std::runtime_error("Replacement microphone opened without permission");
    const auto heard = b.audio->audibleBlocks.load();
    a.voice.SetMicrophone(true);
    wait("explicit unmute after device change", [&] {
        return a.audio->captureStarts == 2 && !b.state.peers[1].muted && b.audio->audibleBlocks >= heard + 5;
    });
    a.voice.SetMicrophone(false);
    wait("mute release", [&] {
        return !a.audio->liveCaptures && b.state.peers[1].muted && b.audio->quietStreak >= 12 &&
               c.audio->quietStreak >= 12;
    });
    c.voice.SetMicrophone(true);
    wait("echo path active", [&] { return !b.state.peers[3].muted && c.audio->liveCaptures; });
    const auto start = b.audio->playedBlocks.load();
    wait("echo filter convergence", [&] { return b.audio->playedBlocks >= start + 450; });
    auto remoteRms = [&] {
        const auto played = b.audio->playedBlocks.load();
        const auto energy = b.audio->renderedEnergy.load();
        wait("remote echo measurement", [&] { return b.audio->playedBlocks >= played + 100; });
        return std::sqrt(double(b.audio->renderedEnergy - energy) / (960 * (b.audio->playedBlocks - played)));
    };
    const double echo = remoteRms();
    *c.talking = true;
    const double speech = remoteRms();
    wait("local speech over stream", [&] { return c.state.localSpeaking; });
    *c.talking = false;
    wait("local ring clears during silence", [&] { return !c.state.localSpeaking && c.audio->liveCaptures; });
    std::cout << "Remote RMS: echo " << echo << ", talking over stream " << speech << '\n';
    if (echo > 500 || speech < 1000) throw std::runtime_error("Stream echo or local speech suppression");
    c.voice.SetMicrophone(false);
    wait("echo mic release", [&] { return !c.audio->liveCaptures && b.state.peers[3].muted && a.audio->quietStreak >= 12; });
    const auto prior = a.audio->audibleBlocks.load();
    b.audio->captureUnavailable = true;
    b.voice.SetMicrophone(true);
    wait("missing microphone", [&] { return b.state.microphoneIssue == VoiceSession::MicrophoneIssue::Unavailable; });
    b.audio->captureUnavailable = false;
    b.voice.SetMicrophone(true);
    wait("B to A audio", [&] { return a.audio->audibleBlocks >= prior + 5 && !a.state.peers[2].muted; });
    auto replacement = std::make_shared<proof::AudioEvidence>();
    a.voice.SetOutputDevice([replacement] { return std::make_unique<proof::MeasuredPlayout>(replacement); });
    wait("new output receives voice", [&] { return !a.audio->liveOutputs && replacement->audibleBlocks >= 5; });
    b.voice.SetInputDevice([replacement] { return std::make_unique<TestMic>(replacement); });
    wait("input switch mutes", [&] { return !b.audio->liveCaptures && a.state.peers[2].muted && replacement->quietStreak >= 12; });
    if (replacement->captureStarts) throw std::runtime_error("New input recorded without explicit unmute");
    const auto newOutput = replacement->audibleBlocks.load();
    b.voice.SetMicrophone(true);
    wait("new input after explicit unmute", [&] {
        return replacement->liveCaptures && replacement->audibleBlocks >= newOutput + 5 && !a.state.peers[2].muted;
    });
    const auto before = c.audio->audibleBlocks.load();
    a.voice.SetPeers({});
    b.voice.SetPeers({{3, 100}});
    c.voice.SetPeers({{2, 100}});
    wait("remaining peers continue", [&] {
        return !replacement->liveOutputs && c.audio->audibleBlocks >= before + 5 && c.state.peers.size() == 1 &&
               c.state.peers[2].connected;
    });
}
} // namespace
int main() {
    webrtc::WinsockInitializer winsock;
    if (winsock.error() || !webrtc::InitializeSSL()) return 1;
    int result = 0;
    try {
        TestMicrophonePreview();
        std::cout << "Local microphone preview passed\n";
        TestCall();
        std::cout << "Three-way voice passed\n";
    } catch (const std::exception& e) {
        std::cerr << "Failed: " << e.what() << '\n';
        result = 1;
    }
    webrtc::CleanupSSL();
    return result;
}

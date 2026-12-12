#include "VoiceSession.h"
#include "MediaPeer.h"
#include "PcmAudioDeviceModule.h"
#include "RoomIceConfiguration.h"
#include "media/audio/PlaybackControl.h"
#include "media/audio/RoomEchoReference.h"
#include "media/audio/SilentPcmCapture.h"
#include "api/jsep.h"
#include "api/audio/builtin_audio_processing_builder.h"
#include "api/environment/environment_factory.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>

namespace screenshare::media {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Seat = VoiceSession::Seat;
using MicrophoneIssue = VoiceSession::MicrophoneIssue;

// Measure the same short-term level on the processed mic and decoded peers.
// Tag activity with the mic permission epoch so a quick mute/unmute cannot
// reuse a speech burst from the previous device or push-to-talk press.
class VoiceActivity {
    std::atomic<Clock::time_point> until_{Clock::time_point{}};
    std::atomic<uint64_t> epoch_{0};
public:
    void Observe(const int16_t* pcm, size_t samples, uint64_t epoch = 1) {
        int64_t energy = 0;
        for (size_t i = 0; i < samples; ++i) energy += int(pcm[i]) * pcm[i];
        if (energy > int64_t(samples) * 350 * 350) {
            until_ = Clock::now() + 300ms;
            epoch_ = epoch;
        }
    }
    bool Speaking(Clock::time_point now, uint64_t epoch = 1) const {
        return (epoch & 1) && epoch_ == epoch && now < until_.load();
    }
};

// Odd epochs allow recording. Recheck after each blocking read, so even a
// mute/unmute within a single packet cannot forward audio from before mute.
struct Gate {
    std::atomic<uint64_t> epoch{0};
    VoiceActivity activity;
    std::atomic<MicrophoneIssue> issue{MicrophoneIssue::None};
    std::mutex mutex;
    decltype(PcmEndpointFactories::capture) open;
};
class VoiceCapture final : public PcmCaptureEndpoint {
    std::shared_ptr<Gate> gate_;
    std::unique_ptr<PcmCaptureEndpoint> mic_;
    std::shared_ptr<RoomEchoReference> echo_;
    webrtc::scoped_refptr<webrtc::AudioProcessing> processor_;
    SilentPcmCapture silence_;
    uint64_t active_ = 0;

    void Close() {
        echo_->Enable(false);
        mic_.reset();
        processor_ = nullptr;
    }
    void Open(std::stop_token stop) {
        webrtc::AudioProcessing::Config config;
        config.high_pass_filter.enabled = true;
        config.echo_canceller.enabled = true;
        config.noise_suppression.enabled = true;
        // Preserve softer harmonics, especially on headset mics that have
        // already been denoised. Keep the separate echo canceller active.
        config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kLow;
        processor_ = webrtc::BuiltinAudioProcessingBuilder(config).Build(webrtc::CreateEnvironment());
        if (!processor_ || processor_->Initialize() != 0) throw std::runtime_error("Voice processing failed");
        decltype(gate_->open) open;
        {
            std::lock_guard lock(gate_->mutex);
            if (active_ != gate_->epoch) throw std::runtime_error("Microphone permission changed");
            open = gate_->open;
        }
        mic_ = open();
        if (!mic_) throw std::runtime_error("Missing voice microphone");
        mic_->Start(stop);
        echo_->Enable(true);
    }
    void Process(PcmBlock& block) {
        // Feed only the echo analyser with the local speaker mix. The send
        // signal always originates from the microphone, never from this mix.
        const webrtc::StreamConfig mono(48000, 1);
        auto reference = echo_->Take();
        RoomEchoReference::Mono input;
        for (size_t i = 0; i < input.size(); ++i) input[i] = int16_t((int(block[2*i]) + block[2*i+1]) / 2);
        if (processor_->ProcessReverseStream(reference.data(), mono, mono, reference.data()) != 0 ||
            processor_->set_stream_delay_ms(int(mic_->DelayMs())) != 0 ||
            processor_->ProcessStream(input.data(), mono, mono, input.data()) != 0)
            throw std::runtime_error("Voice processing failed");
        gate_->activity.Observe(input.data(), input.size(), active_);
        for (size_t i = 0; i < input.size(); ++i) block[2*i] = block[2*i+1] = input[i];
    }
public:
    VoiceCapture(std::shared_ptr<Gate> gate, std::shared_ptr<RoomEchoReference> echo)
        : gate_(std::move(gate)), echo_(std::move(echo)) {}
    ~VoiceCapture() override { Close(); }
    void Start() override { silence_.Start(); }
    bool Read(PcmBlock& block, std::stop_token stop) override {
        const auto epoch = gate_->epoch.load();
        if (active_ != epoch) {
            Close();
            active_ = epoch;
        }
        if (epoch & 1) {
            try {
                if (!mic_) Open(stop);
                // Consent applies to this endpoint. Drop an in-flight block if
                // Windows changed the default during activation or capture.
                if (!mic_->DeviceChanged() && mic_->Read(block, stop) && !mic_->DeviceChanged()) {
                    Process(block);
                    if (epoch != gate_->epoch) block.fill(0);
                    return !stop.stop_requested();
                }
                if (stop.stop_requested()) return false;
            } catch (...) {
            }
            auto expected = epoch;
            if (gate_->epoch.compare_exchange_strong(expected, epoch + 1))
                gate_->issue = mic_ && mic_->DeviceChanged() ? MicrophoneIssue::DeviceChanged : MicrophoneIssue::Unavailable;
            Close();
        }
        return silence_.Read(block, stop);
    }
    uint32_t DelayMs() const override { return mic_ ? mic_->DelayMs() : 0; }
};

class VoicePeer final : public webrtc::DataChannelObserver, public webrtc::AudioTrackSinkInterface {
    enum class Phase { Waiting, Creating, Gathering, Applying, Active, Failed };
    Phase phase_ = Phase::Waiting;
    const Seat remote_;
    const int64_t round_;
    Clock::time_point healthySince_{};
    bool canRetry_;
    const bool offerer_;
    MediaPeer peer_;
    webrtc::scoped_refptr<webrtc::DataChannelInterface> control_;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio_;
    std::future<NegotiationResult> operation_;
    Clock::time_point started_ = Clock::now(), gatherUntil_;
    VoiceActivity activity_;
    bool muted_ = true;
    std::optional<bool> sent_;
    int volume_ = -1;

    void OnStateChange() override {}
    void OnMessage(const webrtc::DataBuffer& buffer) override {
        if (buffer.binary && buffer.data.size() == 1) muted_ = buffer.data.cdata<uint8_t>()[0] != 1;
    }
    void OnData(const void* data, int bits, int, size_t channels, size_t frames) override {
        if (bits != 16 || !data || !frames || !channels) return;
        activity_.Observe(static_cast<const int16_t*>(data), frames * channels);
    }
    void Create() {
        operation_ = peer_.Negotiation().CreateLocal(remote_, offerer_);
        phase_ = Phase::Creating;
    }
    void ApplyVolume(int volume) {
        if (audio_ && volume_ != volume) {
            audio_->GetSource()->SetVolume(volume / 100.0);
            volume_ = volume;
        }
    }
    void Fail() {
        phase_ = Phase::Failed;
        peer_.Close();
    }

public:
    VoicePeer(MediaEngine& engine, const webrtc::scoped_refptr<webrtc::AudioTrackInterface>& track, Seat self,
              Seat remote, bool stun, int64_t round)
        : remote_(remote), round_(round), canRetry_(round == 0), offerer_(self < remote),
          peer_(engine, remote, nullptr, {}, RoomIceConfiguration({}, stun)) {
        if (!peer_.connection->AddTrack(track, {"voice"}).ok()) throw std::runtime_error("Voice track failed");
        // Negotiated, direct one-byte microphone state. No worker messages on
        // mute, speaking, or push-to-talk. This channel has no input handler.
        webrtc::DataChannelInit init;
        init.negotiated = true;
        init.id = 0;
        auto result = peer_.connection->CreateDataChannelOrError("voice-state", &init);
        if (!result.ok()) throw std::runtime_error("Voice channel failed");
        control_ = result.MoveValue();
        if (offerer_) Create();
        control_->RegisterObserver(this);
    }
    ~VoicePeer() override {
        control_->UnregisterObserver();
        if (audio_) audio_->RemoveSink(this);
        peer_.Close();
    }
    int64_t Round() const { return round_; }
    void Tick(int volume, bool mic, const std::string& incoming, VoiceSession::Status& status) {
        const auto now = Clock::now();
        auto& report = status.peers[remote_];
        ApplyVolume(volume);
        if (phase_ == Phase::Waiting && !incoming.empty()) {
            operation_ = peer_.Negotiation().ApplyRemote(remote_, !offerer_, incoming);
            phase_ = Phase::Applying;
        }
        if (operation_.valid() && operation_.wait_for(0ms) == std::future_status::ready) {
            if (operation_.get().error != NegotiationError::None)
                Fail();
            else if (phase_ == Phase::Creating) {
                phase_ = Phase::Gathering;
                gatherUntil_ = now + 2500ms;
            } else if (phase_ == Phase::Applying) {
                for (auto& receiver : peer_.connection->GetReceivers()) {
                    auto track = receiver->track();
                    if (track && track->kind() == webrtc::MediaStreamTrackInterface::kAudioKind) {
                        audio_ = static_cast<webrtc::AudioTrackInterface*>(track.get());
                        audio_->AddSink(this);
                        ApplyVolume(volume);
                        break;
                    }
                }
                if (!audio_)
                    Fail();
                else if (offerer_)
                    phase_ = Phase::Active;
                else
                    Create();
            }
        }
        // Gather into one description per side rather than relaying each ICE
        // candidate individually. Bound the wait for unreachable STUN servers.
        if (phase_ == Phase::Gathering &&
            (now >= gatherUntil_ ||
             peer_.connection->ice_gathering_state() == webrtc::PeerConnectionInterface::kIceGatheringComplete)) {
            std::string sdp;
            auto* local = peer_.connection->local_description();
            if (!local || !local->ToString(&sdp) || sdp.size() > 20000)
                Fail();
            else {
                status.outgoing.emplace(remote_, std::move(sdp));
                phase_ = offerer_ ? Phase::Waiting : Phase::Active;
            }
        }
        using State = webrtc::PeerConnectionInterface::PeerConnectionState;
        const auto state = peer_.connection->peer_connection_state();
        report.connected = state == State::kConnected && phase_ == Phase::Active;
        if (report.connected) {
            started_ = now;
            if (healthySince_ == Clock::time_point{}) healthySince_ = now;
            if (now - healthySince_ >= 30s) canRetry_ = true;
        } else {
            healthySince_ = {};
            if (phase_ != Phase::Failed && (state == State::kFailed || now - started_ > 20s)) Fail();
        }
        report.round = round_;
        report.canRetry = canRetry_;
        report.failed = phase_ == Phase::Failed;
        if (control_->state() == webrtc::DataChannelInterface::kOpen && sent_ != mic) {
            const uint8_t value = mic;
            if (control_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(&value, 1), true))) sent_ = mic;
        }
        report.muted = muted_;
        report.speaking = report.connected && !muted_ && volume && activity_.Speaking(now);
    }
};
} // namespace

struct VoiceSession::State {
    const Seat self;
    const bool stun;
    std::unique_ptr<webrtc::Thread> thread = webrtc::Thread::Create();
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    std::mutex mutex;
    Volumes wanted;
    std::map<Seat, int64_t> rounds;
    std::map<Seat, std::string> incoming;
    Status latest;
    // Only the WebRTC signaling thread may own or use the following objects.
    std::unique_ptr<MediaEngine> engine;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> track;
    std::map<Seat, std::unique_ptr<VoicePeer>> peers;
    std::shared_ptr<PlaybackControl> playback;
    bool stopping = false;

    State(Seat id, PcmEndpointFactories devices, std::shared_ptr<RoomEchoReference> echo, bool useStun) : self(id), stun(useStun) {
        if (self <= 0 || !thread->Start()) throw std::runtime_error("Voice startup failed");
        if (!echo) echo = std::make_shared<RoomEchoReference>();
        gate->open = std::move(devices.capture);
        playback = std::make_shared<PlaybackControl>(PlaybackSelection{}, std::move(devices.playout), [echo](const PcmBlock& block) {
            echo->Push(RoomEchoReference::Source::Voice, block);
        });
        thread->PostTask([this, echo = std::move(echo)] {
            try {
                PcmEndpointFactories endpoints;
                endpoints.playout = [p = playback] { return std::make_unique<ControlledPcmPlayout>(p); };
                endpoints.capture = [g = gate, echo] {
                    return std::make_unique<VoiceCapture>(g, echo);
                };
                engine = std::make_unique<MediaEngine>(
                    CreatePcmAudioDeviceModule(endpoints, std::make_shared<PcmAudioDiagnostics>()), nullptr, nullptr);
                track = engine->CreateAudioTrack();
                track->set_enabled(false);
                Tick();
            } catch (...) {
                std::lock_guard lock(mutex);
                latest.failed = true;
            }
        });
    }
    ~State() {
        gate->epoch = 0;
        thread->BlockingCall([this] {
            stopping = true;
            peers.clear();
            track = nullptr;
            engine.reset();
        });
        thread->Stop();
    }
    void Tick() {
        if (stopping) return;
        try {
            Volumes volumes;
            std::map<Seat, int64_t> attempts;
            std::map<Seat, std::string> received;
            {
                std::lock_guard lock(mutex);
                volumes = wanted;
                attempts = rounds;
                received.swap(incoming);
            }
            std::erase_if(peers, [&](auto& entry) { return !volumes.contains(entry.first); });
            const bool mic = gate->epoch.load() & 1;
            if (track->enabled() != mic) track->set_enabled(mic);
            Status result;
            for (auto [seat, volume] : volumes) {
                auto& peer = peers[seat];
                if (peer && peer->Round() != attempts[seat]) peer.reset();
                if (!peer) peer = std::make_unique<VoicePeer>(*engine, track, self, seat, stun, attempts[seat]);
                peer->Tick(volume, mic, received[seat], result);
            }
            result.playbackFailed = playback->Status().health.state == AudioEndpointState::Failed;
            {
                std::lock_guard lock(mutex);
                result.outgoing.merge(latest.outgoing);
                // A retry can arrive while the signaling thread is building
                // an offer. Never publish that retired description or status.
                std::erase_if(result.peers, [&](const auto& item) {
                    return !wanted.contains(item.first) || item.second.round != rounds.at(item.first);
                });
                std::erase_if(result.outgoing, [&](const auto& item) { return !result.peers.contains(item.first); });
                latest = std::move(result);
            }
            thread->PostDelayedTask([this] { Tick(); }, webrtc::TimeDelta::Millis(40));
        } catch (...) {
            gate->epoch = 0;
            peers.clear();
            std::lock_guard lock(mutex);
            latest.failed = true;
        }
    }
};

VoiceSession::VoiceSession(Seat id, PcmEndpointFactories devices, std::shared_ptr<RoomEchoReference> echo, bool useStun)
    : state_(std::make_unique<State>(id, std::move(devices), std::move(echo), useStun)) {}
VoiceSession::~VoiceSession() = default;
void VoiceSession::SetInputDevice(decltype(PcmEndpointFactories::capture) open) {
    std::lock_guard lock(state_->gate->mutex);
    SetMicrophone(false);
    state_->gate->open = std::move(open);
}
void VoiceSession::SetOutputDevice(decltype(PcmEndpointFactories::playout) open) {
    state_->playback->RouteVoice(std::move(open));
}
void VoiceSession::SetMicrophone(bool enabled) {
    auto& epoch = state_->gate->epoch;
    auto previous = epoch.load();
    while (bool(previous & 1) != enabled && !epoch.compare_exchange_weak(previous, previous + 1)) {
    }
}
void VoiceSession::SetPeers(Volumes volumes) {
    if (volumes.size() >= VoiceCapacity) throw std::invalid_argument("Voice capacity exceeded");
    for (auto& [seat, volume] : volumes) {
        if (seat <= 0 || seat == state_->self) throw std::invalid_argument("Invalid voice seat");
        volume = std::clamp(volume, 0, MaxVolume);
    }
    std::lock_guard lock(state_->mutex);
    std::erase_if(state_->rounds, [&](const auto& item) { return !volumes.contains(item.first); });
    for (const auto& [seat, gain] : volumes) state_->rounds.try_emplace(seat, 0);
    state_->wanted = std::move(volumes);
}
void VoiceSession::Restart(Seat remote, int64_t round) {
    std::lock_guard lock(state_->mutex);
    auto it = state_->rounds.find(remote);
    if (it == state_->rounds.end() || round <= it->second) return;
    it->second = round;
    state_->incoming.erase(remote);
    state_->latest.outgoing.erase(remote);
    state_->latest.peers.erase(remote);
}
void VoiceSession::Receive(Seat from, std::string sdp, int64_t round) {
    // Only accept this protocol's single audio track and state channel.
    if (sdp.empty() || sdp.size() > 20000 || sdp.find(char(0)) != std::string::npos) return;
    const auto audio = sdp.find("\nm=");
    const auto data = sdp.find("\nm=", audio + 1);
    if (audio == std::string::npos || data == std::string::npos || sdp.compare(audio, 9, "\nm=audio ") ||
        sdp.compare(data, 15, "\nm=application ") || sdp.find("\nm=", data + 1) != std::string::npos ||
        sdp.find("a=fingerprint:") == std::string::npos)
        return;
    std::lock_guard lock(state_->mutex);
    if (state_->wanted.contains(from) && state_->rounds.at(from) == round)
        state_->incoming.try_emplace(from, std::move(sdp));
}
VoiceSession::Status VoiceSession::Poll() {
    std::lock_guard lock(state_->mutex);
    auto result = state_->latest;
    state_->latest.outgoing.clear();
    result.localSpeaking = state_->gate->activity.Speaking(Clock::now(), state_->gate->epoch.load());
    result.microphoneIssue = state_->gate->issue.exchange(MicrophoneIssue::None);
    return result;
}
} // namespace screenshare::media

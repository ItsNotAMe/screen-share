#pragma once
#include "media/audio/PcmAudioEndpoint.h"
#include "media/audio/NoiseSuppression.h"
#include <map>
#include <optional>
#include <string>

namespace screenshare::media {
inline constexpr int VoiceCapacity = 8;
// One explicitly joined voice seat, independent of both screen media roles.
// The room service allocates a new seat for each join. Never reuse a peer
// connection, description or microphone permission across seats.
class VoiceSession final {
public:
    using Seat = int64_t;
    static constexpr int MaxVolume = 200; // Per listener, 100 is unity gain.
    using Volumes = std::map<Seat, int>;
    enum class MicrophoneIssue { None, Unavailable, DeviceChanged };
    struct Peer {
        bool connected = false, failed = false, muted = true, speaking = false;
        int64_t round = 0;
        bool canRetry = false;
        bool operator==(const Peer&) const = default;
    };
    struct Status {
        bool failed = false, playbackFailed = false;
        bool localSpeaking = false;
        MicrophoneIssue microphoneIssue = MicrophoneIssue::None;
        std::map<Seat, Peer> peers;
        std::map<Seat, std::string> outgoing;
    };
    VoiceSession(Seat self, PcmEndpointFactories devices, std::shared_ptr<class RoomEchoReference> echo, bool useStun);
    ~VoiceSession();
    void SetMicrophone(bool enabled);
    void SetNoiseSuppression(NoiseSuppression);
    void SetInputDevice(decltype(PcmEndpointFactories::capture));
    void SetOutputDevice(decltype(PcmEndpointFactories::playout));
    void SetPeers(Volumes);
    void Receive(Seat from, std::string sdp, int64_t round = 0);
    void Restart(Seat remote, int64_t round);
    Status Poll();

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace screenshare::media

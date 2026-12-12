#pragma once
#include "media/audio/PcmAudioEndpoint.h"
#include "media/audio/NoiseSuppression.h"
#include <atomic>
#include <thread>

namespace screenshare::media {
// Live local monitor. The worker owns both endpoints and keeps only the
// current packet. Destruction stops capture and playback together.
class MicrophoneTest final {
public:
    enum class Phase { Starting, Monitoring, Done, InputError, OutputError };
    explicit MicrophoneTest(PcmEndpointFactories, std::shared_ptr<class RoomEchoReference> = {},
                            NoiseSuppression = NoiseSuppression::Low);
    void SetNoiseSuppression(NoiseSuppression level) { suppression_ = level; }
    Phase Stop() {
        worker_.request_stop();
        if (worker_.joinable()) worker_.join();
        return phase();
    }
    Phase phase() const { return phase_.load(); }
    int takePeak() { return peak_.exchange(0); }
private:
    Phase run(std::stop_token, const PcmEndpointFactories&, RoomEchoReference&);
    std::atomic<Phase> phase_{Phase::Starting};
    std::atomic<int> peak_{0};
    std::atomic<NoiseSuppression> suppression_;
    std::jthread worker_;
};
}

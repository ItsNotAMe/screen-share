#pragma once
#include "media/audio/PcmAudioEndpoint.h"
#include <atomic>
#include <thread>

namespace screenshare::media {
// One local recording followed by one playback. The worker owns all PCM and
// both endpoints. Destruction cancels either phase and releases its device.
class MicrophoneTest final {
public:
    enum class Phase { Starting, Recording, Playing, Done, NoSignal, InputError, OutputError };
    static constexpr int Seconds = 5;
    explicit MicrophoneTest(PcmEndpointFactories, std::shared_ptr<class RoomEchoReference> = {});
    Phase phase() const { return phase_.load(); }
    int remaining() const { return Seconds - blocks_.load() / 100; }
    int takePeak() { return peak_.exchange(0); }
private:
    Phase run(std::stop_token, const PcmEndpointFactories&, RoomEchoReference*);
    std::atomic<Phase> phase_{Phase::Starting};
    std::atomic<int> blocks_{0}, peak_{0};
    std::jthread worker_;
};
}

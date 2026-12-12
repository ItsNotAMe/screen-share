#pragma once
#include "PcmAudioEndpoint.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

namespace screenshare::media {
// One room's speaker references. Independent 10 ms render clocks can drift.
// Bound the history, never wait for a missing source or delay real playback.
class RoomEchoReference {
public:
    using Mono = std::array<int16_t, 480>;
    enum class Source { Voice, Watched, Shared };

    void Enable(bool enabled) {
        std::lock_guard lock(mutex_);
        voice_ = enabled;
        Reset();
    }
    // A pending room mute may close its capture after monitoring has begun.
    // Keep the test's echo reference active through that handoff.
    void EnableMonitor(bool enabled) {
        std::lock_guard lock(mutex_);
        monitor_ = enabled;
        Reset();
    }
private:
    void Reset() {
        for (auto& input : inputs_) input.begin = input.count = 0;
        enabled_ = voice_ || monitor_;
    }
    bool voice_ = false, monitor_ = false;
public:
    void Push(Source source, const PcmBlock& block) {
        if (!enabled_) return;
        std::lock_guard lock(mutex_);
        if (!enabled_) return;
        auto& input = inputs_[size_t(source)];
        if (input.count == capacity) input.Pop();
        auto& slot = input.frames[(input.begin + input.count++) % capacity];
        slot.time = Clock::now();
        for (size_t i = 0; i < slot.samples.size(); ++i)
            slot.samples[i] = int16_t((int(block[2*i]) + block[2*i+1]) / 2);
    }
    Mono Take() {
        std::array<int, 480> mix{};
        const auto now = Clock::now();
        {
            std::lock_guard lock(mutex_);
            for (auto& input : inputs_) {
                while (input.count) {
                    const auto& slot = input.frames[input.begin];
                    input.Pop();
                    if (now - slot.time > std::chrono::milliseconds(40)) continue;
                    for (size_t i = 0; i < mix.size(); ++i) mix[i] += slot.samples[i];
                    break;
                }
            }
        }
        Mono result;
        for (size_t i = 0; i < mix.size(); ++i) result[i] = int16_t(std::clamp(mix[i], -32768, 32767));
        return result;
    }
private:
    using Clock = std::chrono::steady_clock;
    static constexpr size_t capacity = 4;
    struct Frame { Clock::time_point time; Mono samples; };
    struct Input {
        Frame frames[capacity];
        size_t begin = 0, count = 0;
        void Pop() { begin = (begin + 1) % capacity; --count; }
    };
    Input inputs_[3];
    std::mutex mutex_;
    std::atomic<bool> enabled_{false};
};
} // namespace screenshare::media

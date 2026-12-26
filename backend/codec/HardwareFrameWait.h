#pragma once
#include "codec/H264StreamEncoder.h"
#include "core/ShortWait.h"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace screenshare {
class HardwareFrameCancelled : public std::runtime_error {
public: HardwareFrameCancelled() : std::runtime_error("Hardware frame cancelled") {}
};
class HardwareFrameTimeout : public std::runtime_error {
public: HardwareFrameTimeout() : std::runtime_error("Hardware frame exceeded 500 ms output deadline") {}
};

// No internal input queue: one submission is outstanding during this operation.
// Poll must be nonblocking; callbacks make missing-output/cancellation testable
// without depending on a broken GPU driver. MF calls themselves cannot be preempted.
template<class Poll, class Submit, class Cancelled>
EncodedPacket WaitForHardwareFrame(int64_t timestamp, Poll poll, Submit submit, Cancelled cancelled) {
    thread_local ShortWait timer;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    bool submitted = false;
    // After ProcessInput succeeds the asynchronous transform may still be
    // using the texture. Retire that one submission before Release flushes
    // and shuts down the encoder. Never submit or publish during retirement.
    const auto cancel = [&](bool outstanding) {
        if (outstanding) {
            const auto until = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
            try {
                while (std::chrono::steady_clock::now() < until && poll().empty()) timer.Wait();
            } catch (const std::exception&) {
                // A retiring encoder cannot retry. Keep cancellation distinct
                // from a live failure that quarantines hardware for all viewers.
            }
        }
        throw HardwareFrameCancelled();
    };
    for (;;) {
        if (cancelled()) cancel(submitted);
        if (std::chrono::steady_clock::now() >= deadline) throw HardwareFrameTimeout();
        auto packets = poll();
        if (cancelled()) cancel(submitted && packets.empty());
        if (std::chrono::steady_clock::now() >= deadline) throw HardwareFrameTimeout();
        if (!packets.empty()) {
            if (!submitted || packets.size() != 1 || packets.front().timestamp100ns != timestamp)
                throw std::runtime_error("Hardware output lost submission association");
            return std::move(packets.front());
        }
        if (!submitted) submitted = submit();
        timer.Wait();
    }
}
}

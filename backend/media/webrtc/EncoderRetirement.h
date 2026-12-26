#pragma once
#include "rtc_base/thread.h"
#include <memory>
#include <mutex>
#include <vector>

namespace screenshare::media {
// PeerConnection::Close waits for the encoder on the same WebRTC worker
// that paces every viewer's packets. Keep retiring codec threads alive across that
// call so slow transform shutdown only holds up the signaling owner.
class EncoderRetirement final {
public:
    template<class Close>
    void DuringClose(Close close) noexcept {
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
        }
        close();
        std::vector<std::shared_ptr<webrtc::Thread>> workers;
        {
            std::lock_guard lock(mutex_);
            closing_ = false;
            workers.swap(workers_);
        }
        // Fence the posted destruction before the last owner stops the thread.
        for (const auto& worker : workers) worker->BlockingCall([] {});
    }

    // Called on the codec thread. A concurrent resize can release another
    // transform too. Its next InitEncode runs after destruction on this queue.
    template<class Transform>
    bool Defer(const std::shared_ptr<webrtc::Thread>& worker, std::unique_ptr<Transform>& transform) {
        std::lock_guard lock(mutex_);
        if (!closing_ || !transform) return false;
        workers_.push_back(worker);
        worker->PostTask([owned = std::move(transform)]() mutable { owned.reset(); });
        return true;
    }
private:
    std::mutex mutex_;
    bool closing_ = false;
    std::vector<std::shared_ptr<webrtc::Thread>> workers_;
};
}

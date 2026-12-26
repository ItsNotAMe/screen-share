#pragma once
#include "api/task_queue/default_task_queue_factory.h"
#include "rtc_base/thread.h"

namespace screenshare::media {
// The Windows default queue waits for its first message loop iteration.
// During negotiation that blocks the worker pacing all existing viewers.
// Thread is also a WebRTC TaskQueueBase, but accepts work immediately after
// Start and runs it in order when the new encoder thread gets CPU time.
class EncoderTaskQueueFactory final : public webrtc::TaskQueueFactory {
public:
    using Queue = std::unique_ptr<webrtc::TaskQueueBase, webrtc::TaskQueueDeleter>;
    Queue CreateTaskQueue(absl::string_view name, Priority priority) const override {
        // Only the two send queues from the pinned SDK at their default
        // priority. Preserve the SDK's scheduling for all other requests.
        if (priority == Priority::kNormal && (name == "AudioEncoderQueue" || name == "VideoEncoderQueue")) {
            auto thread = webrtc::Thread::Create();
            thread->SetName(name, nullptr);
            if (thread->Start()) return Queue(thread.release());
        }
        return fallback_->CreateTaskQueue(name, priority);
    }
private:
    const std::unique_ptr<webrtc::TaskQueueFactory> fallback_ = webrtc::CreateDefaultTaskQueueFactory();
};
}

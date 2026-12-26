#pragma once
#include "api/task_queue/default_task_queue_factory.h"
#include "rtc_base/thread.h"
#include <Windows.h>

namespace screenshare::media {
// The Windows default queue waits for a callback on its new thread. During
// negotiation this blocks the media worker. Thread accepts work immediately
// after Start and runs it in order once the new thread gets CPU time.
class ScreenTaskQueueFactory final : public webrtc::TaskQueueFactory {
public:
    using Queue = std::unique_ptr<webrtc::TaskQueueBase, webrtc::TaskQueueDeleter>;
    Queue CreateTaskQueue(absl::string_view name, Priority priority) const override {
        // The pinned voice engine creates this queue for optional echo
        // diagnostics before the first peer can negotiate, even for video.
        const bool diagnostics = priority == Priority::kLow && name == "rtc-low-prio";
        const bool encoder = priority == Priority::kNormal &&
            (name == "AudioEncoderQueue" || name == "VideoEncoderQueue");
        if (encoder || diagnostics) {
            auto thread = webrtc::Thread::Create();
            thread->SetName(name, nullptr);
            if (thread->Start()) {
                // Ordered before any SDK task. Match the Windows kLow mapping.
                if (diagnostics) thread->PostTask([] {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                });
                return Queue(thread.release());
            }
        }
        return fallback_->CreateTaskQueue(name, priority);
    }
private:
    const std::unique_ptr<webrtc::TaskQueueFactory> fallback_ = webrtc::CreateDefaultTaskQueueFactory();
};
}

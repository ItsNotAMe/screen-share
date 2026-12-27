#pragma once
#include "api/video/video_frame.h"
#include "api/video/video_sink_interface.h"
#include "render/Nv12VideoFrame.h"
#include "api/video/nv12_buffer.h"
#include "media/webrtc/D3dVideoFrameBuffer.h"
#include "media/webrtc/MappedVideoBuffer.h"
#include "media/webrtc/HdrAv1.h"
#include "libyuv/planar_functions.h"
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <chrono>
#include <algorithm>

class RetainedRoomGpuFrame final : public screenshare::NativeNv12Frame {
public:
    explicit RetainedRoomGpuFrame(webrtc::scoped_refptr<screenshare::media::D3dVideoFrameBuffer> buffer,
        std::shared_ptr<std::atomic<uint64_t>> readbacks = {})
        : buffer_(std::move(buffer)), frame_(buffer_->RetainedNv12()), readbacks_(std::move(readbacks)) {}
    ID3D11Texture2D* texture() const override { return frame_.nv12Texture.Get(); }
    // Optional room artwork. Only map the downscaled texture, keeping the
    // full-size frame available to the presenter without a CPU readback.
    webrtc::scoped_refptr<webrtc::NV12BufferInterface> thumbnail(int width,int height) const {
        auto scaledBuffer=buffer_->Scale(width,height,0,0,width,height);
        return scaledBuffer ? scaledBuffer->ToNv12() : nullptr;
    }
    std::span<const uint8_t> pixels() const override {
        std::call_once(readback_, [&] {
            auto nv12 = buffer_->ToNv12();
            if (!nv12) throw std::runtime_error("GPU preview readback failed");
            pixels_.resize(size_t(buffer_->width()) * buffer_->height() * 3 / 2);
            if (libyuv::NV12Copy(nv12->DataY(), nv12->StrideY(), nv12->DataUV(), nv12->StrideUV(),
                pixels_.data(), buffer_->width(), pixels_.data() + size_t(buffer_->width()) * buffer_->height(),
                buffer_->width(), buffer_->width(), buffer_->height())) throw std::runtime_error("GPU preview packing failed");
            if (readbacks_) ++*readbacks_;
        });
        return pixels_;
    }
private:
    webrtc::scoped_refptr<screenshare::media::D3dVideoFrameBuffer> buffer_;
    screenshare::CapturedFrame frame_;
    std::shared_ptr<std::atomic<uint64_t>> readbacks_;
    mutable std::once_flag readback_;
    mutable std::vector<uint8_t> pixels_;
};

// Decoder callbacks never render or wait for the window thread. Retain at most
// one frame; conversion happens only when the presentation owner consumes it.
class LatestRoomVideoFrame final : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
public:
    // Runs under the queue lock so Stop() also fences the receiver's lifetime.
    // Only post a wakeup here. Never consume the frame synchronously.
    explicit LatestRoomVideoFrame(std::function<void()> postReady = {}) : postReady_(std::move(postReady)) {}
    struct Statistics { uint64_t received = 0, replaced = 0, delivered = 0, retained = 0, converted = 0, repacked = 0, rejectedAfterStop = 0,
        gpuRetained = 0, gpuReadbacks = 0, discardedOnStop = 0, expired = 0, failed = 0, inFlight = 0, pending = 0;
        std::optional<uint64_t> pendingAgeUs, lastWaitUs;
        uint64_t maxWaitUs = 0;
    };
    void OnFrame(const webrtc::VideoFrame& frame) override {
        std::lock_guard lock(mutex_);
        if (stopped_) { ++stats_.rejectedAfterStop; return; }
        ++stats_.received;
        const bool replacing = pending_.has_value();
        if (replacing) ++stats_.replaced;
        pending_ = frame;
        pendingAt_ = std::chrono::steady_clock::now();
        // A queued wakeup will consume the newest frame, including replacements.
        if (!replacing && postReady_) postReady_();
    }
    Statistics statistics() const {
        std::lock_guard lock(mutex_);
        auto result = stats_; result.gpuReadbacks = *readbacks_;
        result.pending = pending_ ? 1 : 0;
        if (pending_) result.pendingAgeUs = Age(pendingAt_);
        return result;
    }
    void Stop() {
        std::lock_guard lock(mutex_); stopped_ = true;
        if (pending_) ++stats_.discardedOnStop;
        pending_.reset();
    }
    std::optional<screenshare::Nv12VideoFrame> Take() {
        std::optional<webrtc::VideoFrame> frame;
        std::chrono::steady_clock::time_point receivedAt;
        {
            std::lock_guard lock(mutex_); frame.swap(pending_);
            if (!frame) return {};
            receivedAt = pendingAt_;
            const auto wait = std::chrono::steady_clock::now() - receivedAt;
            stats_.lastWaitUs = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(wait).count());
            stats_.maxWaitUs = std::max(stats_.maxWaitUs, *stats_.lastWaitUs);
            if (wait >= screenshare::kVideoFrameFreshnessTimeout) { ++stats_.expired; return {}; }
            ++stats_.inFlight;
        }
        // Keep ownership accounting exact even when validation/conversion throws.
        struct Completion {
            LatestRoomVideoFrame& owner;
            bool success = false;
            ~Completion() {
                std::lock_guard lock(owner.mutex_);
                --owner.stats_.inFlight;
                if (success) ++owner.stats_.delivered;
                else ++owner.stats_.failed;
            }
        } completion{*this};
        const int width = frame->width(), height = frame->height();
        if (width < 2 || height < 2 || width > 3840 || height > 2160 || width % 2 || height % 2 ||
            frame->rotation() != webrtc::kVideoRotation_0 || frame->timestamp_us() > std::numeric_limits<int64_t>::max() / 10 ||
            frame->timestamp_us() < std::numeric_limits<int64_t>::min() / 10)
            throw std::runtime_error("Unsupported preview dimensions");
        screenshare::Nv12VideoFrame result;
        result.width = result.codedWidth = width; result.height = result.codedHeight = height;
        result.timestamp100ns = frame->timestamp_us() * 10;
        result.inputMapping = screenshare::media::Mapping(frame->video_frame_buffer());
        result.receivedAt = receivedAt;
        auto buffer = screenshare::media::Unwrap(frame->video_frame_buffer());
        if (auto* hdr = dynamic_cast<screenshare::media::HdrPicture*>(buffer.get())) {
            result.hdrP010 = true;
            if (hdr->native) {
                result.native = hdr->native;
                std::lock_guard lock(mutex_);
                ++stats_.retained;
                ++stats_.gpuRetained;
                completion.success = true;
                return result;
            }
            result.retainedBytes = size_t(width)*height*3;
            auto owner = std::make_shared<webrtc::scoped_refptr<webrtc::VideoFrameBuffer>>(std::move(buffer));
            result.retainedPixels = std::shared_ptr<const uint8_t>(std::move(owner),
                reinterpret_cast<const uint8_t*>(hdr->pixels.get()));
            std::lock_guard lock(mutex_);
            ++stats_.retained;
            completion.success = true;
            return result;
        }
        if (auto* gpu = dynamic_cast<screenshare::media::D3dVideoFrameBuffer*>(buffer.get())) {
            result.native = std::make_shared<RetainedRoomGpuFrame>(webrtc::scoped_refptr<screenshare::media::D3dVideoFrameBuffer>(gpu), readbacks_);
            { std::lock_guard lock(mutex_); ++stats_.retained; ++stats_.gpuRetained; }
            completion.success = true;
            return result;
        }
        webrtc::scoped_refptr<webrtc::NV12Buffer> converted;
        const webrtc::NV12BufferInterface* pixels = nullptr;
        bool conversion = false, repack = false;
        if (buffer->type() == webrtc::VideoFrameBuffer::Type::kNV12) pixels = buffer->GetNV12();
        else {
            auto planar = buffer->ToI420();
            if (!planar) throw std::runtime_error("Preview conversion failed");
            converted = webrtc::NV12Buffer::Copy(*planar); buffer = converted; pixels = converted.get(); conversion = true;
        }
        if (!pixels || pixels->width() != width || pixels->height() != height || pixels->StrideY() < width || pixels->StrideUV() < width ||
            !pixels->DataY() || !pixels->DataUV()) throw std::runtime_error("Invalid preview planes");
        const auto size = static_cast<size_t>(width) * height * 3 / 2;
        if (pixels->StrideY() == width && pixels->StrideUV() == width && pixels->DataUV() == pixels->DataY() + size_t(width) * height) {
            auto owner = std::make_shared<webrtc::scoped_refptr<webrtc::VideoFrameBuffer>>(std::move(buffer));
            result.retainedPixels = std::shared_ptr<const uint8_t>(std::move(owner), pixels->DataY()); result.retainedBytes = size;
        } else {
            result.nv12.resize(size); repack = true;
            if (libyuv::NV12Copy(pixels->DataY(), pixels->StrideY(), pixels->DataUV(), pixels->StrideUV(), result.nv12.data(), width,
                result.nv12.data() + size_t(width) * height, width, width, height)) throw std::runtime_error("Preview packing failed");
        }
        { std::lock_guard lock(mutex_); stats_.retained += !conversion && !repack; stats_.converted += conversion; stats_.repacked += repack; }
        completion.success = true;
        return result;
    }
private:
    static uint64_t Age(std::chrono::steady_clock::time_point began) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - began).count());
    }
    mutable std::mutex mutex_;
    const std::function<void()> postReady_;
    std::optional<webrtc::VideoFrame> pending_;
    std::chrono::steady_clock::time_point pendingAt_;
    Statistics stats_;
    const std::shared_ptr<std::atomic<uint64_t>> readbacks_ = std::make_shared<std::atomic<uint64_t>>(0);
    bool stopped_ = false;
};

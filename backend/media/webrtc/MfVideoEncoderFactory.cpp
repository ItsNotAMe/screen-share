#include "HdrAv1.h"
#include "media/webrtc/MfVideoEncoderFactory.h"
#include "media/webrtc/EncoderRetirement.h"
#include "media/CodecDiagnostics.h"
#include "media/StreamPreferences.h"
#include "media/webrtc/MfHardwareSession.h"
#include "codec/HardwareFrameWait.h"
#include "media/webrtc/MappedVideoBuffer.h"
#include "codec/InputMappingSei.h"
#include "codec/H264StreamEncoder.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/thread.h"
#include "rtc_base/logging.h"
#include "libyuv/convert_from.h"
#include "libyuv/planar_functions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <variant>

namespace screenshare::media {
namespace {
struct RetiredVideoFrame {};
struct UnreadableEncoderInput {};
struct LateEncodedFrame { int64_t elapsedMilliseconds; };
class MfVideoEncoder final : public webrtc::VideoEncoder {
public:
    explicit MfVideoEncoder(std::shared_ptr<MfHardwareSession> hardware, int level, std::shared_ptr<DiagnosticHistory> diagnostics,
                            std::shared_ptr<EncoderRetirement> retirement)
        : worker_(webrtc::Thread::Create()), retirement_(std::move(retirement)), hardware_(std::move(hardware)),
          hardwareDevice_(hardware_ ? hardware_->device : nullptr), diagnostics_(std::move(diagnostics)), level_(level) {
        worker_->SetName("MF encoder", nullptr);
        if (!worker_->Start()) throw std::runtime_error("MF encoder worker startup failed");
    }
    ~MfVideoEncoder() override { Release(); }
    int InitEncode(const webrtc::VideoCodec* codec, const Settings& settings) override {
        if (!codec || codec->codecType != webrtc::kVideoCodecH264 ||
            codec->width < 16 || codec->height < 16 || codec->width > (level_ >= 52 ? 3840 : 1920) || codec->height > (level_ >= 52 ? 2160 : 1080) ||
            codec->width % 2 || codec->height % 2 || codec->maxFramerate == 0 || codec->maxFramerate > kMaxEncodedFps ||
            codec->numberOfSimulcastStreams > 1 || codec->startBitrate > 40'000 || settings.number_of_cores < 1)
            return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
        CancelPending();
        return worker_->BlockingCall([&] {
            SetHardwareActive(false);
            encoder_.reset();
            config_ = {};
            fixedFps_.reset();
            config_.width = codec->width;
            config_.height = codec->height;
            config_.fps = codec->maxFramerate;
            maximumFps_ = codec->maxFramerate;
            config_.bitrate = codec->startBitrate * 1000;
            config_.levelIdc = config_.width > 1920 || config_.height > 1080 ? level_ : 42;
            // Automatic threading preserves interactive encode-time headroom.
            // A small slice pool saves CPU but increases frame latency; keep
            // that tradeoff explicit for low-level callers rather than default.
            try {
                encoder_ = std::make_unique<H264StreamEncoder>();
                if (config_.bitrate) StartTransform();
                std::lock_guard lock(mutex_);
                failed_ = false;
                initialized_ = true;
                suspended_ = config_.bitrate == 0;
                keyframe_ = true;
                return WEBRTC_VIDEO_CODEC_OK;
            } catch (const std::exception& error) { CodecFailure(diagnostics_, "encoder-configure-failed", error); encoder_.reset(); return WEBRTC_VIDEO_CODEC_ERROR; }
        });
    }
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* callback) override {
        worker_->BlockingCall([&] { callback_ = callback; });
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t Release() override {
        // WebRTC normally releases before destroying the adapter. A second
        // barrier would wait for the teardown we just moved off its worker.
        if (!encoder_ && !callback_) return WEBRTC_VIDEO_CODEC_OK;
        CancelPending();
        worker_->BlockingCall([&] {
            callback_ = nullptr;
            SetHardwareActive(false);
            if (!retirement_ || !retirement_->Defer(worker_, encoder_)) encoder_.reset();
        });
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t Encode(const webrtc::VideoFrame& frame, const std::vector<webrtc::VideoFrameType>* types) override {
        std::optional<uint32_t> dropped;
        {
            std::lock_guard lock(mutex_);
            if (!initialized_ || !callback_) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
            if (failed_) return WEBRTC_VIDEO_CODEC_ERROR;
            if (frame.width() != config_.width || frame.height() != config_.height)
                return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
            if (types && std::find(types->begin(), types->end(), webrtc::VideoFrameType::kVideoFrameKey) != types->end())
                keyframe_ = true;
            if (suspended_) dropped = frame.rtp_timestamp();
            else {
                if (pending_) dropped = pending_->rtp_timestamp();
                pending_ = frame;
                if (!scheduled_) {
                    scheduled_ = true;
                    const auto generation = generation_;
                    worker_->PostTask([this, generation] { Process(generation); });
                }
            }
        }
        if (dropped) callback_->OnFrameDropped(*dropped, 0, true);
        return WEBRTC_VIDEO_CODEC_OK;
    }
    void SetRates(const RateControlParameters& rates) override {
        const auto bitrate = rates.bitrate.get_sum_bps();
        // Barrier orders the new assignment after the active frame. Zero is a
        // suspension, never a substitute positive bitrate floor.
        worker_->BlockingCall([&] {
            std::optional<uint32_t> dropped;
            {
                std::lock_guard lock(mutex_);
                if (!initialized_) return;
                suspended_ = bitrate == 0;
                if (suspended_ && pending_) { dropped = pending_->rtp_timestamp(); pending_.reset(); }
            }
            if (dropped && callback_) callback_->OnFrameDropped(*dropped, 0, true);
            if (!bitrate) return;
            try {
                // WebRTC permits an unavailable FPS target. Still apply the
                // bitrate (including resume), using InitEncode's FPS as required
                // by RateControlParameters. Clamp before integer conversion.
                const double targetFps = std::isfinite(rates.framerate_fps) && rates.framerate_fps > 0
                    ? rates.framerate_fps : double(maximumFps_);
                const int requestedFps = static_cast<int>(std::round(std::clamp(targetFps, 1.0, double(kMaxEncodedFps))));
                // This is WebRTC's measured input cadence, not a new user FPS
                // setting. Restarting MF on 54/55 FPS jitter discards rate-control
                // history and emits unnecessary IDRs. Real cadence changes still
                // reconfigure; capture/WebRTC continue to enforce the user cap.
                // Opening hardware distorts the first cadence estimates even
                // after the initial IDR. Ignore modest jitter for half a
                // second's worth of output. Accept large changes (60 to 30)
                // after the first frame and always apply bitrate changes.
                const int delta = std::abs(requestedFps - config_.fps);
                const bool starting = hardwareActive_ && (startupFrames_ == 0 ||
                    (startupFrames_ * 2 < config_.fps && delta * 4 < config_.fps));
                // WebRTC measures recent input, which can dip when peers join.
                // A fixed-rate room supplies the actual setting with each frame.
                // Keep applying bitrate changes without reopening the transform.
                const int fps = fixedFps_.value_or(!starting && delta >= std::max(3, config_.fps / 10)
                    ? requestedFps : config_.fps);
                const bool restart = !encoder_->isRunning() || fps != config_.fps;
                config_.fps = fps;
                config_.bitrate = bitrate;
                if (restart) { StartTransform(); std::lock_guard lock(mutex_); keyframe_ = true; }
                else if (!encoder_->TryUpdateBitrate(bitrate)) throw std::runtime_error("MF rejected assigned bitrate");
            } catch (const std::exception& error) {
                CodecFailure(diagnostics_, "encoder-rate-update-failed", error);
                if (hardwareActive_) {
                    try { SoftwareFallback(error.what()); } catch (const std::exception& failure) { Fail(failure.what()); }
                } else Fail(error.what());
            }
        });
    }
    EncoderInfo GetEncoderInfo() const override {
        EncoderInfo info;
        info.implementation_name = hardwareActive_ ? "Media Foundation H264 hardware (D3D11/NV12)" :
            "Media Foundation H264 software (CPU I420/NV12)";
        info.is_hardware_accelerated = hardwareActive_;
        info.supports_native_handle = true;
        info.has_trusted_rate_controller = false;
        info.requested_resolution_alignment = 2;
        return info;
    }
private:
    // Only called on the dedicated encoder worker. When a normal-priority
    // worker is starved, even a 1 ms output poll can miss several frames.
    // Give the short hardware handoff one priority step, never software
    // encoding. Leave existing non-default priorities alone.
    void SetHardwareActive(bool active) {
        const auto thread = GetCurrentThread();
        if (active && !raisedPriority_ && GetThreadPriority(thread) == THREAD_PRIORITY_NORMAL)
            raisedPriority_ = SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL) != FALSE;
        if (!active && raisedPriority_ && SetThreadPriority(thread, THREAD_PRIORITY_NORMAL))
            raisedPriority_ = false;
        hardwareActive_ = active;
    }
    bool Cancelled(uint64_t generation) {
        std::lock_guard lock(mutex_);
        return generation != generation_;
    }
    bool HardwareDeviceRetired() const noexcept {
        return hardwareDevice_ == hardware_->device ? hardware_->DeviceRetired() : hardwareDevice_->retired();
    }
    EncodedPacket HardwarePacket(const CapturedFrame& raw, uint64_t generation) {
        const int64_t timestamp = ++hardwareSampleId_ * 10'000'000 / config_.fps;
        return WaitForHardwareFrame(timestamp,
            [&] {
                if (HardwareDeviceRetired()) throw std::runtime_error("Encoder graphics device retired");
                return hardware_->PollOutput(*encoder_);
            },
            [&] { return encoder_->TrySubmitHardwareFrame(raw, timestamp); },
            [&] { return Cancelled(generation); });
    }
    void SoftwareFallback(const char* reason) {
        if (diagnostics_) diagnostics_->Event("encoder-software-fallback");
        RTC_LOG(LS_WARNING) << "MF hardware quarantined for this session: " << reason;
        if (hardware_) { hardware_->quarantined = true; ++hardware_->softwareFallbacks; }
        SetHardwareActive(false);
        config_.backend = H264StreamEncoderBackend::Software;
        config_.externalHardwareScheduling = false;
        config_.d3dDevice.Reset();
        encoder_->Start(config_);
        std::lock_guard lock(mutex_);
        keyframe_ = true;
    }
    void StartTransform() {
        startupFrames_ = 0;
        uint64_t generation;
        { std::lock_guard lock(mutex_); generation = generation_; }
        SetHardwareActive(false);
        config_.backend = H264StreamEncoderBackend::Software;
        config_.externalHardwareScheduling = false;
        config_.d3dDevice.Reset();
        if (hardwareDevice_ && !HardwareDeviceRetired() && !hardware_->quarantined) {
            try {
                config_.backend = H264StreamEncoderBackend::Hardware;
                config_.externalHardwareScheduling = true;
                config_.d3dDevice = hardwareDevice_->device();
                encoder_->Start(config_);
                // Probe actual configured size, two rate assignments and keyframes
                // before reporting hardware capability. Synthetic input only.
                CapturedFrame probe;
                probe.width = config_.width; probe.height = config_.height;
                probe.nv12Pixels.assign(size_t(probe.width) * probe.height * 3 / 2, std::byte{128});
                for (auto rate : {std::max(1u, config_.bitrate / 2), config_.bitrate}) {
                    if (!encoder_->TryUpdateBitrate(rate) || !encoder_->RequestKeyframe())
                        throw std::runtime_error("Hardware rate/keyframe probe rejected");
                    if (!HardwarePacket(probe, generation).isKeyframe) throw std::runtime_error("Hardware keyframe probe failed");
                }
                SetHardwareActive(true);
                if (diagnostics_) diagnostics_->Event("encoder-hardware-ready", config_.width, config_.height);
                return;
            } catch (const HardwareFrameCancelled&) { throw; }
            catch (const std::exception& error) { CodecFailure(diagnostics_, "encoder-hardware-failed", error); SoftwareFallback(error.what()); return; }
        }
        encoder_->Start(config_);
        if (diagnostics_) {
            diagnostics_->Event("encoder-software-ready", config_.width, config_.height);
            diagnostics_->Event("encoder-software-workers", encoder_->softwareWorkerThreads());
        }
    }
    CapturedFrame PackNv12(webrtc::VideoFrameBuffer& input) {
        CapturedFrame raw;
        raw.width = raw.sourceWidth = config_.width;
        raw.height = raw.sourceHeight = config_.height;
        raw.nv12Pixels.resize(size_t(raw.width) * raw.height * 3 / 2);
        auto* y = reinterpret_cast<uint8_t*>(raw.nv12Pixels.data());
        if (input.type() == webrtc::VideoFrameBuffer::Type::kNV12) {
            const auto* pixels = input.GetNV12();
            if (libyuv::NV12Copy(pixels->DataY(), pixels->StrideY(), pixels->DataUV(), pixels->StrideUV(),
                y, raw.width, y + raw.width * raw.height, raw.width, raw.width, raw.height) != 0)
                throw std::runtime_error("NV12 packing failed");
        } else {
            auto pixels = input.ToI420();
            if (!pixels) throw std::runtime_error("I420 frame unavailable");
            if (libyuv::I420ToNV12(pixels->DataY(), pixels->StrideY(), pixels->DataU(), pixels->StrideU(),
                pixels->DataV(), pixels->StrideV(), y, raw.width, y + raw.width * raw.height,
                raw.width, raw.width, raw.height) != 0) throw std::runtime_error("NV12 conversion failed");
        }
        return raw;
    }
    struct BorrowedNv12 {
        webrtc::scoped_refptr<webrtc::VideoFrameBuffer> owner;
        Nv12FrameView planes;
    };
    std::variant<CapturedFrame, BorrowedNv12> PrepareInput(const webrtc::VideoFrame& frame, uint64_t generation) {
        try {
            auto input = Unwrap(frame.video_frame_buffer());
            if (auto* native = dynamic_cast<D3dVideoFrameBuffer*>(input.get())) {
                if (hardwareActive_) {
                    auto raw = native->RetainedNv12();
                    if (raw.d3dDevice.Get() == config_.d3dDevice.Get()) return raw;
                }
                input = native->ToNv12();
                if (!input) throw std::runtime_error("NV12 frame unavailable");
            }
            if (!hardwareActive_ && input->type() == webrtc::VideoFrameBuffer::Type::kNV12) {
                const auto* pixels = input->GetNV12();
                if (pixels->StrideY() < config_.width || pixels->StrideUV() < config_.width)
                    throw std::runtime_error("NV12 input stride is too small");
                const Nv12FrameView planes{config_.width, config_.height,
                    {pixels->DataY(), size_t(pixels->StrideY()) * (config_.height - 1) + config_.width},
                    {pixels->DataUV(), size_t(pixels->StrideUV()) * (config_.height / 2 - 1) + config_.width},
                    pixels->StrideY(), pixels->StrideUV()};
                return BorrowedNv12{std::move(input), planes};
            }
            return PackNv12(*input);
        } catch (const std::exception& error) {
            if (Cancelled(generation)) throw HardwareFrameCancelled();
            if (IsRetiredFrame(frame)) throw RetiredVideoFrame{};
            CodecFailure(diagnostics_, "encoder-input-unavailable", error);
            throw UnreadableEncoderInput{};
        }
    }
    EncodedPacket EncodePacket(const webrtc::VideoFrame& frame, bool keyframe, uint64_t generation) {
        const auto start = std::chrono::steady_clock::now();
        if (Cancelled(generation)) throw HardwareFrameCancelled();
        if (IsRetiredFrame(frame)) throw RetiredVideoFrame{};
        // Reading/converting pixels can fail before any MF operation owns this
        // frame. A failed read leaves the transform and its references intact.
        auto input = PrepareInput(frame, generation);
        if (Cancelled(generation)) throw HardwareFrameCancelled();
        if (IsRetiredFrame(frame)) throw RetiredVideoFrame{};
        if (keyframe && !encoder_->RequestKeyframe()) throw std::runtime_error("MF keyframe request rejected");
        if (hardwareActive_) {
            const auto before = std::chrono::steady_clock::now();
            auto packet = HardwarePacket(std::get<CapturedFrame>(input), generation);
            ++hardware_->hardwareFrames;
            const uint64_t age = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - before).count();
            auto previous = hardware_->maxFrameMicroseconds.load();
            while (previous < age && !hardware_->maxFrameMicroseconds.compare_exchange_weak(previous, age)) {}
            return packet;
        }
        const auto* borrowed = std::get_if<BorrowedNv12>(&input);
        auto packets = borrowed ? encoder_->EncodeNv12(borrowed->planes) : encoder_->EncodeFrame(std::get<CapturedFrame>(input));
        if (packets.size() != 1) throw std::runtime_error("MF software retained output");
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (elapsed > std::chrono::milliseconds(500))
            throw LateEncodedFrame{std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()};
        return std::move(packets.front());
    }
    void CancelPending() {
        std::lock_guard lock(mutex_);
        ++generation_;
        pending_.reset();
        initialized_ = false;
        scheduled_ = false;
    }
    void Fail(const char* error) {
        if (diagnostics_) diagnostics_->Event("encoder-terminal-failure");
        RTC_LOG(LS_WARNING) << "MF encoder failed: " << error;
        std::lock_guard lock(mutex_);
        failed_ = true;
    }
    bool IsRetiredFrame(const webrtc::VideoFrame& frame) {
        const auto* native = dynamic_cast<D3dVideoFrameBuffer*>(Unwrap(frame.video_frame_buffer()).get());
        return native && native->retired();
    }
    bool RebindHardwareInput(const webrtc::VideoFrame& frame, uint64_t generation) {
        if (!hardwareActive_ || hardware_->quarantined) return false;
        const auto buffer = Unwrap(frame.video_frame_buffer());
        const auto* native = dynamic_cast<D3dVideoFrameBuffer*>(buffer.get());
        if (!native || native->deviceOwner() == hardwareDevice_ || native->retired()) return false;
        if (Cancelled(generation)) throw HardwareFrameCancelled();
        // A committed source switch produces frames on another device. Bind
        // the transform there to keep GPU input and start a fresh reference chain.
        hardwareDevice_ = native->deviceOwner();
        return true;
    }
    void Process(uint64_t generation) {
        std::optional<webrtc::VideoFrame> frame;
        bool keyframe;
        bool failed;
        {
            std::lock_guard lock(mutex_);
            if (generation != generation_) return;
            frame.swap(pending_);
            keyframe = keyframe_;
            keyframe_ = false;
            failed = failed_;
        }
        if (frame) {
            try {
                if (failed) throw std::runtime_error("Encoder requires reinitialization");
                if (hardwareActive_ && HardwareDeviceRetired()) SoftwareFallback("Capture device retired");
                const auto* metadata = dynamic_cast<MappedVideoBuffer*>(frame->video_frame_buffer().get());
                fixedFps_ = metadata ? metadata->fixedFps : std::nullopt;
                // A real FPS change and a device switch on the same frame
                // require only one new transform and one fresh keyframe.
                if (RebindHardwareInput(*frame, generation) || (fixedFps_ && *fixedFps_ != config_.fps)) {
                    if (Cancelled(generation)) throw HardwareFrameCancelled();
                    config_.fps = fixedFps_.value_or(config_.fps);
                    StartTransform();
                    keyframe = true;
                }
                EncodedPacket packet;
                try { packet = EncodePacket(*frame, keyframe, generation); }
                catch (const HardwareFrameCancelled&) { throw; }
                catch (const std::exception& error) {
                    CodecFailure(diagnostics_, "encoder-frame-fallback", error);
                    if (!hardwareActive_) throw;
                    SoftwareFallback(error.what());
                    packet = EncodePacket(*frame, true, generation);
                }
                if (Cancelled(generation)) throw HardwareFrameCancelled();
                if (IsRetiredFrame(*frame)) throw RetiredVideoFrame{};
                webrtc::EncodedImage image;
                if (metadata && metadata->preset) {
                    // Best-effort RTP playout request, not a deadline guarantee.
                    // Quality explicitly restores the upstream adaptive range;
                    // omitting the extension would retain the previous request.
                    // A zero minimum enables zero render timestamps in the
                    // pinned SDK; switching from Quality then starves its
                    // monotonic prerender queue. Keep the smallest nonzero
                    // RTP delay so both presets use the same clock domain.
                    image.SetPlayoutDelay(*metadata->preset == StreamPreset::Gaming
                        ? webrtc::VideoPlayoutDelay(webrtc::TimeDelta::Millis(10), webrtc::TimeDelta::Millis(10))
                        : webrtc::VideoPlayoutDelay{});
                }
                input::InsertMappingSei(packet.bytes,Mapping(frame->video_frame_buffer()));
                image.SetEncodedData(webrtc::EncodedImageBuffer::Create(
                    reinterpret_cast<const uint8_t*>(packet.bytes.data()), packet.bytes.size()));
                image.SetRtpTimestamp(frame->rtp_timestamp());
                image.ntp_time_ms_ = frame->ntp_time_ms();
                image.capture_time_ms_ = frame->timestamp_us() / 1000;
                image._encodedWidth = config_.width;
                image._encodedHeight = config_.height;
                image._frameType = packet.isKeyframe ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta;
                webrtc::CodecSpecificInfo info{};
                info.codecType = webrtc::kVideoCodecH264;
                info.codecSpecific.H264.packetization_mode = webrtc::H264PacketizationMode::NonInterleaved;
                if (startupFrames_ < config_.fps) ++startupFrames_;
                if (callback_) callback_->OnEncodedImage(image, &info);
            } catch (const UnreadableEncoderInput&) {
                bool current;
                {
                    std::lock_guard lock(mutex_);
                    current = generation == generation_;
                    if (current && keyframe) keyframe_ = true;
                }
                if (current && callback_) callback_->OnFrameDropped(frame->rtp_timestamp(), 0, true);
            } catch (const LateEncodedFrame& late) {
                // The transform produced valid output; temporary scheduling or
                // readback delay must not poison future encoding. Drop stale
                // output and replace its missing reference chain with an IDR.
                bool current;
                {
                    std::lock_guard lock(mutex_);
                    current = generation == generation_;
                    if (current) keyframe_ = true;
                }
                if (current) {
                    if (diagnostics_) diagnostics_->Event("encoder-late-frame-dropped", late.elapsedMilliseconds);
                    if (callback_) callback_->OnFrameDropped(frame->rtp_timestamp(), 0, true);
                }
            } catch (const RetiredVideoFrame&) {
                // Keep the encoder alive for fresh input from capture recovery.
                // Its first output must replace the receiver's old references.
                { std::lock_guard lock(mutex_); keyframe_ = true; }
                if (callback_) callback_->OnFrameDropped(frame->rtp_timestamp(), 0, true);
            } catch (const HardwareFrameCancelled&) {
                // Release/reset owns retirement. Never quarantine a cancelled GPU.
            } catch (const std::exception& error) {
                CodecFailure(diagnostics_, "encoder-frame-failed", error);
                if (IsRetiredFrame(*frame)) {
                    std::lock_guard lock(mutex_); keyframe_ = true;
                } else Fail(error.what());
                if (callback_) callback_->OnFrameDropped(frame->rtp_timestamp(), 0, true);
            }
        }
        std::lock_guard lock(mutex_);
        if (generation != generation_) return;
        if (pending_) worker_->PostTask([this, generation] { Process(generation); });
        else scheduled_ = false;
    }
    std::shared_ptr<webrtc::Thread> worker_;
    std::shared_ptr<EncoderRetirement> retirement_;
    std::shared_ptr<MfHardwareSession> hardware_;
    std::shared_ptr<D3dVideoDevice> hardwareDevice_;
    std::shared_ptr<DiagnosticHistory> diagnostics_;
    std::atomic<bool> hardwareActive_{false};
    bool raisedPriority_ = false;
    int startupFrames_ = 0;
    int64_t hardwareSampleId_ = 0;
    const int level_;
    int maximumFps_ = kMaxEncodedFps;
    std::optional<int> fixedFps_;
    std::unique_ptr<H264StreamEncoder> encoder_;
    H264StreamEncoderConfig config_;
    webrtc::EncodedImageCallback* callback_ = nullptr;
    std::mutex mutex_;
    std::optional<webrtc::VideoFrame> pending_;
    uint64_t generation_ = 0;
    bool initialized_ = false, scheduled_ = false, suspended_ = true, failed_ = false, keyframe_ = true;
};
}
std::vector<webrtc::SdpVideoFormat> MfVideoEncoderFactory::GetSupportedFormats() const {
    std::vector<webrtc::SdpVideoFormat> formats = {{"H264", {{"profile-level-id", "640034"}, {"level-asymmetry-allowed", "1"}, {"packetization-mode", "1"}}}};
    if (hdr_) formats.push_back(webrtc::SdpVideoFormat::AV1Profile0());
    return formats;
}
webrtc::VideoEncoderFactory::CodecSupport MfVideoEncoderFactory::QueryCodecSupport(
    const webrtc::SdpVideoFormat& format, std::optional<std::string> mode, std::optional<webrtc::Resolution> size) const {
    if (format.name == "AV1")
        return {hdr_ && format.IsCodecInList(GetSupportedFormats()) && (!mode || *mode == "L1T1") &&
            (!size || (size->width >= 16 && size->width <= 3840 && size->height >= 16 &&
                size->height <= 2160 && !(size->width % 2) && !(size->height % 2))), true};
    const auto level = format.parameters.find("profile-level-id");
    // IsCodecInList compares profiles, not levels. Until per-level MF limits are
    // implemented, only accept the explicit 1080p and UHD limits below.
    const bool highLevel = level != format.parameters.end() && level->second == "640034";
    const bool levelSupported = highLevel || (level != format.parameters.end() && level->second == "64002a");
    return {levelSupported && (!mode || *mode == "L1T1") && (!size || (size->width >= 16 && size->width <= (highLevel ? 3840 : 1920) &&
        size->height >= 16 && size->height <= (highLevel ? 2160 : 1080) && size->width % 2 == 0 && size->height % 2 == 0)) &&
        format.IsCodecInList(GetSupportedFormats()), false};
}
std::unique_ptr<webrtc::VideoEncoder> MfVideoEncoderFactory::Create(const webrtc::Environment&,
    const webrtc::SdpVideoFormat& format) {
    if (!QueryCodecSupport(format, std::nullopt, std::nullopt).is_supported) return nullptr;
    if (format.name == "AV1") return CreateHdrEncoder();
    return std::make_unique<MfVideoEncoder>(hardware_,format.parameters.at("profile-level-id")=="640034"?52:42, diagnostics_, retirement_);
}
}

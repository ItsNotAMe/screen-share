#pragma once

// Internal WebRTC integration header; not part of the portable session API.
#include "api/video_codecs/video_decoder_factory.h"
#include <functional>
#include <atomic>
#include "media/DiagnosticHistory.h"

namespace screenshare::media {
class D3dVideoDevice;
struct ViewerQuality;
class MfVideoDecoderFactory final : public webrtc::VideoDecoderFactory {
public:
    using DeviceFactory = std::function<std::shared_ptr<D3dVideoDevice>()>;
    // Start the first device while a hardware viewer negotiates its connection.
    static DeviceFactory PrepareViewerDevice(DeviceFactory create = {});
    explicit MfVideoDecoderFactory(bool preferHardware = false, DeviceFactory deviceFactory = {}, std::shared_ptr<DiagnosticHistory> diagnostics = {})
        : preferHardware_(preferHardware), deviceFactory_(std::move(deviceFactory)), diagnostics_(std::move(diagnostics)) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override;
    CodecSupport QueryCodecSupport(const webrtc::SdpVideoFormat&, bool,
        std::optional<webrtc::Resolution>) const override;
    std::unique_ptr<webrtc::VideoDecoder> Create(const webrtc::Environment&,
        const webrtc::SdpVideoFormat&) override;
    void EnableHdr(std::shared_ptr<ViewerQuality> viewer) { hdr_ = true; viewer_ = std::move(viewer); }
private:
    bool hdr_ = false;
    std::shared_ptr<ViewerQuality> viewer_;
    bool preferHardware_;
    DeviceFactory deviceFactory_;
    std::shared_ptr<DiagnosticHistory> diagnostics_;
    std::shared_ptr<std::atomic<bool>> hardwareQuarantined_ = std::make_shared<std::atomic<bool>>(false);
};
} // namespace screenshare::media

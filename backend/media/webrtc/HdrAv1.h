#pragma once
#include "api/video_codecs/video_encoder.h"
#include "api/video_codecs/video_decoder.h"
#include "media/ViewerQuality.h"
#include <memory>

namespace screenshare::media {
// P010 in limited-range BT.2020 PQ. Never reinterpret this storage as NV12.
class HdrPicture : public webrtc::VideoFrameBuffer {
public:
    HdrPicture(int w,int h) : pixels(std::make_unique_for_overwrite<uint16_t[]>(size_t(w)*h*3/2)), w_(w), h_(h) {}
    int width() const override { return w_; }
    int height() const override { return h_; }
    Type type() const override { return Type::kNative; }
    webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override { return nullptr; }
    std::unique_ptr<uint16_t[]> pixels;
private:
    int w_, h_;
};
bool HasAv1Driver();
std::unique_ptr<webrtc::VideoEncoder> CreateHdrEncoder();
std::unique_ptr<webrtc::VideoDecoder> CreateHdrDecoder(std::shared_ptr<ViewerQuality>);
}

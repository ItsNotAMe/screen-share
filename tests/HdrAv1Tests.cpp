#include "HdrFixture.h"
#include <iostream>
#include "QuietTestDesktop.h"
#include "render/HdrDisplay.h"
#include "render/FramePresentationBackend.h"
#include "../frontend/shared/LatestRoomVideoFrame.h"
using namespace screenshare;
using namespace screenshare::media;
namespace {
void Expect(bool ok,const char* message) { if (!ok) throw std::runtime_error(message); }
struct Roundtrip final : webrtc::EncodedImageCallback, webrtc::DecodedImageCallback {
    webrtc::EncodedImage encoded;
    webrtc::scoped_refptr<webrtc::VideoFrameBuffer> decoded;
    Result OnEncodedImage(const webrtc::EncodedImage& image,const webrtc::CodecSpecificInfo*) override {
        encoded = image;
        return Result(Result::OK);
    }
    void OnFrameDropped(uint32_t,int,bool) override {}
    int32_t Decoded(webrtc::VideoFrame& frame) override { decoded=frame.video_frame_buffer(); return 0; }
};
void Present(const webrtc::scoped_refptr<webrtc::VideoFrameBuffer>& decoded) {
    LatestRoomVideoFrame latest;
    latest.OnFrame(webrtc::VideoFrame::Builder().set_video_frame_buffer(decoded).build());
    const auto frame = latest.Take();
    Expect(frame && frame->hdrP010 && frame->inputMapping.generation==42,"HDR UI handoff");
    HWND window=CreateWindowW(L"STATIC",L"HDR test",WS_POPUP | WS_VISIBLE,50,50,640,360,
        nullptr,nullptr,GetModuleHandle(nullptr),nullptr);
    Expect(window && HdrDisplay{}.Active(window),"No active HDR monitor");
    FramePresentationSession session;
    std::vector<uint8_t> sdr(640*360*3/2,128);
    for (bool hdr : {false,true,false,true}) {
        const auto bytes = hdr ? frame->pixels() : std::span<const uint8_t>(sdr);
        session.Present(window,640,360,true,true,{640,360,bytes.data(),bytes.size(),nullptr,hdr});
        const auto stats=session.statistics();
        std::cout << "HDR=" << hdr << " result " << PresentationOutcomeName(stats.outcome)
                  << " errors " << stats.errors << " last " << std::hex << stats.lastError << std::dec << std::endl;
        Expect(!stats.errors && !stats.terminal && stats.hardwareAccelerated,"swap chain transition");
    }
    session.Release();
    DestroyWindow(window);
}
void Run(int w,int h,int count,bool display=false) {
    auto device = std::make_shared<D3dVideoDevice>();
    auto raw = HdrFixture(device,w,h);
    const input::FrameMapping mapping{42,uint16_t(w),uint16_t(h),0,0,uint16_t(w),uint16_t(h)};
    auto buffer=WithMapping(device->RetainCapture(raw),mapping);
    Roundtrip sink;
    auto encoder=CreateHdrEncoder();
    auto decoder=CreateHdrDecoder({});
    webrtc::VideoCodec codec{};
    codec.codecType=webrtc::kVideoCodecAV1; codec.width=w; codec.height=h; codec.maxFramerate=60;
    codec.startBitrate=16000;
    Expect(!encoder->InitEncode(&codec,{webrtc::VideoEncoder::Capabilities(false),8,1200}),"init");
    encoder->RegisterEncodeCompleteCallback(&sink);
    webrtc::VideoDecoder::Settings settings;
    settings.set_codec_type(webrtc::kVideoCodecAV1);
    Expect(decoder->Configure(settings),"configure");
    decoder->RegisterDecodeCompleteCallback(&sink);
    using Clock=std::chrono::steady_clock;
    double encode=0,decode=0;
    for(int i=0;i<=count;++i) {
        auto frame=webrtc::VideoFrame::Builder().set_rtp_timestamp(1234+1500*i).set_video_frame_buffer(buffer).build();
        if (i==4) {
            webrtc::VideoBitrateAllocation allocation;
            allocation.SetBitrate(0,0,8'000'000);
            encoder->SetRates({allocation,60.});
        }
        auto a=Clock::now();
        Expect(!encoder->Encode(frame,nullptr) && sink.encoded.RtpTimestamp()==frame.rtp_timestamp(),"encode");
        auto b=Clock::now();
        Expect(!decoder->Decode(sink.encoded,0),"decode");
        auto c=Clock::now();
        if(i) {
            encode+=std::chrono::duration<double,std::milli>(b-a).count();
            decode+=std::chrono::duration<double,std::milli>(c-b).count();
        }
        auto* pixels=dynamic_cast<HdrPicture*>(Unwrap(sink.decoded).get());
        Expect(pixels && pixels->width()==w && pixels->height()==h,"10-bit output");
        const int white=pixels->pixels[w/4]>>6, highlight=pixels->pixels[3*w/4]>>6;
        if(!i) std::cout << w << "x" << h << " PQ " << white << " " << highlight << std::endl;
        Expect(abs(white-588)<10 && abs(highlight-719)<10,"HDR brightness");
        Expect(Mapping(sink.decoded)==mapping,"input mapping");
    }
    if (display) Present(sink.decoded);
    std::cout << "mean encode " << encode/count << " ms decode " << decode/count << " ms\n";
}
}
int main(int argc,char** argv) {
    const bool display=argc>1 && std::string_view(argv[1])=="--display";
    if (display) {
        SetEnvironmentVariableW(L"SCREENSHARE_VISIBLE_TESTS",L"0");
        if (auto result=quiet_test::RunOnPrivateDesktop()) return *result;
    }
    try {
        Run(640,360,10,display);
        if (argc>1 && !display) { Run(1920,1080,100); Run(3840,2160,100); }
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}

#include "HdrFixture.h"
#include <iostream>
#include <thread>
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
        const auto* gpu = hdr ? frame->native.get() : nullptr;
        const auto bytes = !hdr ? std::span<const uint8_t>(sdr) : gpu ? std::span<const uint8_t>{} : frame->pixels();
        session.Present(window,640,360,true,true,{640,360,bytes.data(),bytes.size(),
            gpu ? gpu->texture() : nullptr,hdr,gpu ? gpu->chromaTexture() : nullptr});
        const auto stats=session.statistics();
        std::cout << "HDR=" << hdr << " result " << PresentationOutcomeName(stats.outcome)
                  << " errors " << stats.errors << " last " << std::hex << stats.lastError << std::dec << std::endl;
        Expect(!stats.errors && !stats.terminal && stats.hardwareAccelerated,"swap chain transition");
    }
    session.Release();
    DestroyWindow(window);
}
double CpuSeconds() {
    FILETIME created{},exited{},kernel{},user{};
    Expect(GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user),"process CPU time");
    auto seconds=[](FILETIME t){ return double((uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime)*1e-7; };
    return seconds(kernel)+seconds(user);
}

void CheckFallback(const std::vector<webrtc::EncodedImage>& clip,const webrtc::VideoDecoder::Settings& settings) {
    struct Fault final : HdrHardwareDecoder {
        std::unique_ptr<HdrHardwareDecoder> device = OpenNvHdrDecoder();
        bool decoded = false;
        webrtc::scoped_refptr<HdrPicture> Decode(const webrtc::EncodedImage& image) override {
            if (decoded) throw std::runtime_error("Simulated device loss");
            decoded = true;
            return device->Decode(image);
        }
    };
    Roundtrip sink;
    auto state = std::make_shared<ViewerQuality>();
    auto decoder = CreateHdrDecoder(state,[]() -> std::unique_ptr<HdrHardwareDecoder> {
        return std::make_unique<Fault>();
    });
    Expect(decoder->Configure(settings),"hardware configure");
    decoder->RegisterDecodeCompleteCallback(&sink);
    Expect(!decoder->Decode(clip.front(),0),"first GPU frame");
    const auto retained = Unwrap(sink.decoded);
    auto* gpu = dynamic_cast<HdrPicture*>(retained.get());
    Expect(gpu && gpu->native && decoder->GetDecoderInfo().is_hardware_accelerated,"hardware active");
    sink.decoded = nullptr;
    for (int i=1; i<=4; ++i) Expect(decoder->Decode(clip[i],0)<0 && !sink.decoded,"request keyframe");
    Expect(!decoder->GetDecoderInfo().is_hardware_accelerated && !state->hdrFailed,"stay in HDR");
    Expect(!decoder->Decode(clip.front(),0) && Mapping(sink.decoded).generation==1,"resume software");
    auto* cpu = dynamic_cast<HdrPicture*>(Unwrap(sink.decoded).get());
    Expect(cpu && !cpu->native && cpu->pixels,"dav1d output");
    // The last published textures must still be readable after driver teardown.
    const auto bytes = gpu->native->pixels();
    const auto* data = reinterpret_cast<const uint16_t*>(bytes.data());
    Expect(bytes.size()==size_t(cpu->width())*cpu->height()*3,"packed HDR readback");
    for (size_t i=0;i<bytes.size()/2;++i)
        Expect((data[i]>>6)==(cpu->pixels[i]>>6),"hardware/software luma and chroma match");
    Expect(!decoder->Decode(clip[1],0) && Mapping(sink.decoded).generation==2,"resume delta");
    auto unsupported=CreateHdrDecoder(state,[]() -> std::unique_ptr<HdrHardwareDecoder> {
        throw std::runtime_error("Simulated unavailable GPU");
    });
    Expect(unsupported->Configure(settings),"software fallback configure");
    unsupported->RegisterDecodeCompleteCallback(&sink);
    Expect(!unsupported->Decode(clip.front(),0) && !unsupported->GetDecoderInfo().is_hardware_accelerated &&
           !state->hdrFailed,"unsupported GPU retains HDR");
}

// Encode once, then replay exactly the same moving HDR clip through both
// paths. Exclude the encoder, first 20 frames, presentation and any readbacks.
void Compare(int w,int h) {
    constexpr int warmup=20, frames=240;
    std::vector<webrtc::EncodedImage> clip;
    webrtc::VideoDecoder::Settings settings;
    settings.set_codec_type(webrtc::kVideoCodecAV1);
    {
        auto device=std::make_shared<D3dVideoDevice>();
        auto raw=HdrFixture(device,w,h);
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        device->device()->GetImmediateContext(&context);
        Roundtrip sink;
        auto encoder=CreateHdrEncoder();
        webrtc::VideoCodec codec{};
        codec.codecType=webrtc::kVideoCodecAV1; codec.width=w; codec.height=h;
        codec.maxFramerate=60; codec.startBitrate=16000;
        Expect(!encoder->InitEncode(&codec,{webrtc::VideoEncoder::Capabilities(false),8,1200}),"encoder");
        encoder->RegisterEncodeCompleteCallback(&sink);
        std::vector<DirectX::PackedVector::XMHALF4> stripe(w*64);
        for(int i=0;i<w*64;++i) {
            const float v=float(i%512)/80;
            stripe[i]={v,v*.6f,.2f,1.f};
        }
        for(int i=0;i<warmup+frames;++i) {
            const UINT y=(i*32)%(h-64);
            D3D11_BOX box{0,y,0,UINT(w),y+64,1};
            context->UpdateSubresource(raw.hdrTexture.Get(),0,&box,stripe.data(),w*8,0);
            input::FrameMapping mapping{uint64_t(i+1),uint16_t(w),uint16_t(h),0,0,uint16_t(w),uint16_t(h)};
            auto frame=webrtc::VideoFrame::Builder().set_rtp_timestamp(1234+1500*i)
                .set_video_frame_buffer(WithMapping(device->RetainCapture(raw),mapping)).build();
            Expect(!encoder->Encode(frame,nullptr) && sink.encoded.RtpTimestamp()==frame.rtp_timestamp(),"clip");
            clip.push_back(sink.encoded);
        }
    }
    using Clock=std::chrono::steady_clock;
    CheckFallback(clip,settings);
    for(int round=0; round<3; ++round) for(bool hardware : {round%2!=0,round%2==0}) {
        Roundtrip sink;
        auto decoder=CreateHdrDecoder({},hardware ? OpenNvHdrDecoder : nullptr);
        Expect(decoder->Configure(settings),"decoder");
        decoder->RegisterDecodeCompleteCallback(&sink);
        for(bool paced : {true,false}) {
            double cpu=0,busy=0;
            Clock::time_point start;
            for(int i=0; i<warmup+frames; ++i) {
                if(i==warmup) { start=Clock::now(); cpu=CpuSeconds(); }
                const auto before=Clock::now();
                Expect(!decoder->Decode(clip[i],0),"replay");
                if (i>=warmup) busy+=std::chrono::duration<double>(Clock::now()-before).count();
                Expect(Mapping(sink.decoded).generation==i+1,"frame association");
                auto* picture=dynamic_cast<HdrPicture*>(Unwrap(sink.decoded).get());
                Expect(picture && bool(picture->native)==hardware,"expected requested decoder");
                if (paced && i>=warmup) std::this_thread::sleep_until(start+std::chrono::microseconds(1000000LL*(i+1-warmup)/60));
            }
            const double elapsed=std::chrono::duration<double>(Clock::now()-start).count();
            cpu=CpuSeconds()-cpu;
            std::cout<<h<<"p "<<(hardware?"NVDEC":"dav1d")<<(paced?" paced ":" uncapped ")
                     <<frames/elapsed<<" FPS CPU "<<cpu*100/elapsed/GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)
                     <<"% CPU-ms "<<cpu*1000/frames<<" decode-ms "<<busy*1000/frames<<std::endl;
        }
    }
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
        auto* data=pixels->native ? reinterpret_cast<const uint16_t*>(pixels->native->pixels().data()) : pixels->pixels.get();
        if (!i) std::cout << decoder->GetDecoderInfo().implementation_name << std::endl;
        const int white=data[w/4]>>6, highlight=data[3*w/4]>>6;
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
        if (argc>1 && std::string_view(argv[1])=="--compare") {
            Compare(1920,1080);
            Compare(3840,2160);
            return 0;
        }
        Run(640,360,10,display);
        if (argc>1 && !display) { Run(1920,1080,100); Run(3840,2160,100); }
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}

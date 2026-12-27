#include "HdrAv1.h"
#include "D3dVideoFrameBuffer.h"
#include "MappedVideoBuffer.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "third_party/dav1d/libdav1d/include/dav1d/dav1d.h"
#include "libyuv/convert.h"
#include <d3dcompiler.h>
#include <d3d10.h>
#include "../../../third_party/nvcodec/nvEncodeAPI.h"
#include <algorithm>
#include <cstring>
#include <source_location>
#include "rtc_base/logging.h"

namespace screenshare::media {
namespace {
using Microsoft::WRL::ComPtr;
using FrameType = webrtc::VideoFrameType;

auto Driver() {
    // Load only the system driver. Creating the API table here would disturb
    // other NVENC clients even for SDR-only sessions.
    static const auto create = [] {
        const auto dll = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        using Create = decltype(&NvEncodeAPICreateInstance);
        return dll ? reinterpret_cast<Create>(GetProcAddress(dll,"NvEncodeAPICreateInstance")) : nullptr;
    }();
    return create;
}

void Check(HRESULT result) {
    if (FAILED(result)) throw std::runtime_error("HDR GPU conversion unavailable");
}
void Check(NVENCSTATUS status, std::source_location location=std::source_location::current()) {
    if (status != NV_ENC_SUCCESS) throw std::runtime_error("NVENC error " + std::to_string(status) + " at " + std::to_string(location.line()));
}

// One pass per plane, directly to the registered P010 surface. scRGB is
// absolute (1 = 80 nits); PQ duplication already carries BT.2020 primaries.
constexpr char shader[] = R"(
struct Vertex { float4 position:SV_Position; float2 uv:TEXCOORD0; };
Vertex vs(uint id:SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2,-2) + float2(-1,1),0,1);
    return v;
}
Texture2D<float4> source : register(t0);
SamplerState samp : register(s0);
cbuffer Params : register(b0) { uint mode; float2 stepUv; float unused; };
float3 pq(float2 uv) {
    float3 rgb = source.SampleLevel(samp, uv, 0).rgb;
    if (mode == 1) return rgb;
    if (mode == 2) return saturate((rgb * 1023 - 64) / 876);
    float3 wide = mul(float3x3(0.627404,0.329283,0.043313,
                               0.069097,0.919540,0.011363,
                               0.016391,0.088013,0.895596), rgb);
    float3 v = pow(saturate(wide * 0.008), 2610.0 / 16384.0);
    return pow((0.8359375 + 18.8515625*v) / (1 + 18.6875*v), 78.84375);
}
float luma(float3 p) { return dot(p, float3(.2627,.678,.0593)); }
float yMain(Vertex v):SV_Target {
    return round(64 + 876*luma(pq(v.uv))) * (64.0/65535);
}
float2 uvMain(Vertex v):SV_Target {
    float3 p = (pq(v.uv-stepUv)+pq(v.uv+stepUv)+pq(v.uv+float2(stepUv.x,-stepUv.y))+
                pq(v.uv+float2(-stepUv.x,stepUv.y)))*.25;
    return round(512 + 448*(p.br-luma(p))/float2(.9407,.7373)) * (64.0/65535);
}
)";
ComPtr<ID3DBlob> Compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code;
    Check(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, entry, target,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr));
    return code;
}

class P010Converter {
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D10Multithread> protection;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps[2];
    ComPtr<ID3D11RenderTargetView> targets[2];
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> constants;
public:
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> texture;
    P010Converter(ID3D11Device* d, UINT width, UINT height) : device(d) {
        d->GetImmediateContext(&context);
        Check(device.As(&protection));
        D3D11_TEXTURE2D_DESC desc{width,height,1,1,DXGI_FORMAT_P010,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
        Check(d->CreateTexture2D(&desc,nullptr,&texture));
        static const auto vertex = Compile("vs","vs_4_0");
        static const ComPtr<ID3DBlob> pixels[]{Compile("yMain","ps_4_0"),Compile("uvMain","ps_4_0")};
        Check(d->CreateVertexShader(vertex->GetBufferPointer(),vertex->GetBufferSize(),nullptr,&vs));
        for (int i=0;i<2;++i) {
            Check(d->CreatePixelShader(pixels[i]->GetBufferPointer(),pixels[i]->GetBufferSize(),nullptr,&ps[i]));
            D3D11_RENDER_TARGET_VIEW_DESC view{i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM,
                D3D11_RTV_DIMENSION_TEXTURE2D};
            Check(d->CreateRenderTargetView(texture.Get(),&view,&targets[i]));
        }
        D3D11_SAMPLER_DESC filter{};
        filter.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        filter.AddressU = filter.AddressV = filter.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        Check(d->CreateSamplerState(&filter,&sampler));
        D3D11_BUFFER_DESC params{16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
        Check(d->CreateBuffer(&params,nullptr,&constants));
    }
    void Render(D3dVideoFrameBuffer& buffer) {
        auto* input = buffer.HdrTexture();
        D3D11_TEXTURE2D_DESC desc{};
        input->GetDesc(&desc);
        ComPtr<ID3D11ShaderResourceView> view;
        Check(device->CreateShaderResourceView(input,nullptr,&view));
        auto [left,top,w,h] = buffer.hdrRect();
        const UINT mode = desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? (buffer.studioPq()?2:1) : 0;
        struct { UINT mode; float x,y,pad; } params{mode,.5f/w,.5f/h,0};
        protection->Enter();
        context->UpdateSubresource(constants.Get(),0,nullptr,&params,0,0);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(),nullptr,0);
        context->PSSetSamplers(0,1,sampler.GetAddressOf());
        context->PSSetShaderResources(0,1,view.GetAddressOf());
        context->PSSetConstantBuffers(0,1,constants.GetAddressOf());
        for (int i=0;i<2;++i) {
            const float black = (i ? 512.f : 64.f)*64/65535;
            const float clear[]{black,black,0,1};
            if (w!=buffer.width() || h!=buffer.height()) context->ClearRenderTargetView(targets[i].Get(),clear);
            D3D11_VIEWPORT rect{float(left>>i),float(top>>i),float(w>>i),float(h>>i),0,1};
            context->RSSetViewports(1,&rect);
            context->OMSetRenderTargets(1,targets[i].GetAddressOf(),nullptr);
            context->PSSetShader(ps[i].Get(),nullptr,0);
            context->Draw(3,0);
        }
        ID3D11ShaderResourceView* empty = nullptr;
        context->PSSetShaderResources(0,1,&empty);
        context->OMSetRenderTargets(0,nullptr,nullptr);
        protection->Leave();
    }
};

// Per-picture T.35 data, in network byte order. The mapping belongs to this
// picture, including during source changes and delayed/reordered delivery.
using Metadata = std::array<uint8_t,26>;
Metadata Pack(input::FrameMapping m) {
    Metadata data{0xb5,'S','S','M','A',1};
    size_t i = 6;
    for (int shift=56;shift>=0;shift-=8) data[i++] = uint8_t(m.generation >> shift);
    for (auto x : {m.width,m.height,m.left,m.top,m.imageWidth,m.imageHeight}) {
        data[i++] = uint8_t(x>>8);
        data[i++] = uint8_t(x);
    }
    return data;
}
input::FrameMapping ReadMapping(const uint8_t* p) {
    input::FrameMapping m;
    for (int n=0;n<8;++n) m.generation = (m.generation<<8) | *p++;
    for (auto* x : {&m.width,&m.height,&m.left,&m.top,&m.imageWidth,&m.imageHeight}) {
        *x = uint16_t(p[0]*256+p[1]);
        p+=2;
    }
    return m.Valid() ? m : input::FrameMapping{};
}
input::FrameMapping Unpack(const Dav1dPicture& picture) {
    for (size_t i=0;i<picture.n_itut_t35;++i) {
        const auto& t = picture.itut_t35[i];
        if (t.country_code==0xb5 && t.payload_size==Metadata{}.size()-1 && !memcmp(t.payload,"SSMA\1",5))
            return ReadMapping(t.payload+5);
    }
    return {};
}

// NVDEC supplies pixels, not the frame's T.35 payload. Walk the bounded,
// length-delimited OBUs produced by WebRTC. Never search compressed tile data
// for a marker, nor carry forward control coordinates from an earlier picture.
struct HdrPacket {
    input::FrameMapping mapping;
    bool sequence = false;
    bool Parse(std::span<const uint8_t> bytes) {
        for (unsigned i=0; !bytes.empty() && i<256; ++i) {
            const uint8_t header = bytes[0];
            const unsigned type = (header>>3)&15;
            size_t pos = 1 + ((header>>2)&1);
            if ((header&0x81) || !(header&2)) return false;
            uint64_t size = 0;
            for (unsigned shift=0;;shift+=7) {
                if (pos>=bytes.size() || shift>=56) return false;
                const auto value = bytes[pos++];
                size |= uint64_t(value&127)<<shift;
                if (!(value&128)) break;
            }
            if (size>bytes.size()-pos) return false;
            if (type==1) {
                Dav1dSequenceHeader seq{};
                if (sequence || dav1d_parse_sequence_header(&seq,bytes.data(),pos+size)<0 ||
                    seq.hbd!=1 || seq.layout!=DAV1D_PIXEL_LAYOUT_I420 || seq.pri!=9 || seq.trc!=16 ||
                    seq.mtrx!=9 || seq.color_range || seq.max_width>3840 || seq.max_height>2160)
                    return false;
                sequence = true;
            } else if (type==5 && size==Metadata{}.size()+2 &&
                       !memcmp(bytes.data()+pos,"\4\xb5SSMA\1",7) && bytes[pos+size-1]==0x80) {
                mapping = ReadMapping(bytes.data()+pos+7);
            }
            bytes = bytes.subspan(pos+size);
        }
        return bytes.empty();
    }
};

class EncodeSession {
    NV_ENCODE_API_FUNCTION_LIST api{NV_ENCODE_API_FUNCTION_LIST_VER};
    void* session = nullptr;
    NV_ENC_INITIALIZE_PARAMS init{NV_ENC_INITIALIZE_PARAMS_VER};
    NV_ENC_CONFIG config{NV_ENC_CONFIG_VER};
    NV_ENC_REGISTER_RESOURCE resource{NV_ENC_REGISTER_RESOURCE_VER};
    NV_ENC_CREATE_BITSTREAM_BUFFER output{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
    uint32_t frameNumber = 0;
    std::unique_ptr<P010Converter> converter;
public:
    ~EncodeSession() {
        if (!session) return;
        if (resource.registeredResource) api.nvEncUnregisterResource(session,resource.registeredResource);
        if (output.bitstreamBuffer) api.nvEncDestroyBitstreamBuffer(session,output.bitstreamBuffer);
        api.nvEncDestroyEncoder(session);
    }
    bool Matches(ID3D11Device* device,int width,int height) const {
        return converter && converter->device.Get()==device && init.encodeWidth==width && init.encodeHeight==height;
    }
    void Start(ID3D11Device* device,UINT width,UINT height,UINT fps,UINT rate) {
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
        open.apiVersion = NVENCAPI_VERSION;
        open.device = device;
        open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        // Some drivers remember the last API version process-wide. Media
        // Foundation can open H.264 sessions with a different version in
        // between HDR viewers. Refresh immediately before each open.
        Check(Driver()(&api));
        auto status = api.nvEncOpenEncodeSessionEx(&open,&session);
        if (status == NV_ENC_ERR_INVALID_VERSION && !session) {
            Check(Driver()(&api));
            status = api.nvEncOpenEncodeSessionEx(&open,&session);
        }
        Check(status);
        init.encodeGUID = NV_ENC_CODEC_AV1_GUID;
        init.presetGUID = NV_ENC_PRESET_P3_GUID;
        init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        NV_ENC_PRESET_CONFIG preset{NV_ENC_PRESET_CONFIG_VER};
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        Check(api.nvEncGetEncodePresetConfigEx(session,init.encodeGUID,init.presetGUID,init.tuningInfo,&preset));
        config = preset.presetCfg;
        config.profileGUID = NV_ENC_AV1_PROFILE_MAIN_GUID;
        config.frameIntervalP = 1;
        config.gopLength = NVENC_INFINITE_GOPLENGTH;
        config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config.rcParams.enableLookahead = 0;
        config.rcParams.zeroReorderDelay = 1;
        config.rcParams.averageBitRate = config.rcParams.maxBitRate = rate;
        auto& av = config.encodeCodecConfig.av1Config;
        av.repeatSeqHdr = 1;
        av.chromaFormatIDC = 1;
        av.inputBitDepth = av.outputBitDepth = NV_ENC_BIT_DEPTH_10;
        av.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT2020;
        av.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SMPTE2084;
        av.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT2020_NCL;
        init.encodeWidth = init.darWidth = width;
        init.encodeHeight = init.darHeight = height;
        init.frameRateNum = fps;
        init.frameRateDen = 1;
        init.enablePTD = 1;
        init.encodeConfig = &config;
        Check(api.nvEncInitializeEncoder(session,&init));
        converter = std::make_unique<P010Converter>(device,width,height);
        resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        resource.width = width;
        resource.height = height;
        resource.resourceToRegister = converter->texture.Get();
        resource.bufferFormat = NV_ENC_BUFFER_FORMAT_YUV420_10BIT;
        Check(api.nvEncRegisterResource(session,&resource));
        Check(api.nvEncCreateBitstreamBuffer(session,&output));
    }
    void Encode(D3dVideoFrameBuffer& buffer, bool key, UINT rate, webrtc::EncodedImage& image,
                input::FrameMapping mapping) {
        if (rate != config.rcParams.averageBitRate) {
            config.rcParams.averageBitRate = config.rcParams.maxBitRate = rate;
            NV_ENC_RECONFIGURE_PARAMS params{NV_ENC_RECONFIGURE_PARAMS_VER};
            params.reInitEncodeParams = init;
            Check(api.nvEncReconfigureEncoder(session,&params));
        }
        converter->Render(buffer);
        NV_ENC_MAP_INPUT_RESOURCE map{NV_ENC_MAP_INPUT_RESOURCE_VER};
        map.registeredResource = resource.registeredResource;
        Check(api.nvEncMapInputResource(session,&map));
        struct Unmap {
            EncodeSession& self; void* ptr;
            ~Unmap() { self.api.nvEncUnmapInputResource(self.session,ptr); }
        } release{*this,map.mappedResource};
        NV_ENC_PIC_PARAMS pic{NV_ENC_PIC_PARAMS_VER};
        pic.inputBuffer = map.mappedResource;
        pic.bufferFmt = map.mappedBufferFmt;
        pic.inputWidth = init.encodeWidth;
        pic.inputHeight = init.encodeHeight;
        pic.outputBitstream = output.bitstreamBuffer;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.inputTimeStamp = frameNumber++;
        if (key || frameNumber==1) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR;
        auto data = Pack(mapping);
        NV_ENC_AV1_OBU_PAYLOAD payload{UINT(data.size()),4,data.data()};
        if (mapping.Valid()) {
            pic.codecPicParams.av1PicParams.obuPayloadArrayCnt = 1;
            pic.codecPicParams.av1PicParams.obuPayloadArray = &payload;
        }
        Check(api.nvEncEncodePicture(session,&pic));
        NV_ENC_LOCK_BITSTREAM lock{NV_ENC_LOCK_BITSTREAM_VER};
        lock.outputBitstream = output.bitstreamBuffer;
        Check(api.nvEncLockBitstream(session,&lock));
        struct Unlock {
            EncodeSession& self;
            ~Unlock() { self.api.nvEncUnlockBitstream(self.session,self.output.bitstreamBuffer); }
        } unlock{*this};
        image.SetEncodedData(webrtc::EncodedImageBuffer::Create(
            static_cast<uint8_t*>(lock.bitstreamBufferPtr),lock.bitstreamSizeInBytes));
        image._frameType = lock.pictureType==NV_ENC_PIC_TYPE_IDR || lock.pictureType==NV_ENC_PIC_TYPE_I ?
            FrameType::kVideoFrameKey : FrameType::kVideoFrameDelta;
    }
};

class HdrEncoder final : public webrtc::VideoEncoder {
    std::unique_ptr<EncodeSession> session;
    webrtc::EncodedImageCallback* callback = nullptr;
    UINT fps = 0, rate = 0;
public:
    int InitEncode(const webrtc::VideoCodec* codec, const Settings&) override {
        if (!codec || codec->codecType!=webrtc::kVideoCodecAV1 || !Driver()) return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
        session.reset();
        fps = std::clamp<UINT>(codec->maxFramerate,1,120);
        rate = codec->startBitrate * 1000;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* sink) override {
        callback = sink;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t Release() override {
        session.reset();
        callback = nullptr;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    void SetRates(const RateControlParameters& rates) override { rate = rates.bitrate.get_sum_bps(); }
    EncoderInfo GetEncoderInfo() const override {
        EncoderInfo info;
        info.implementation_name = "NVENC AV1 HDR10";
        info.supports_native_handle = true;
        info.is_hardware_accelerated = true;
        info.requested_resolution_alignment = 2;
        return info;
    }
    int32_t Encode(const webrtc::VideoFrame& frame, const std::vector<FrameType>* types) override {
        if (!callback || !fps) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        const auto* mapped = dynamic_cast<MappedVideoBuffer*>(frame.video_frame_buffer().get());
        if (mapped && mapped->hdrFailed && *mapped->hdrFailed) {
            callback->OnFrameDropped(frame.rtp_timestamp(),0,true);
            return WEBRTC_VIDEO_CODEC_OK;
        }
        const auto raw = Unwrap(frame.video_frame_buffer());
        auto* gpu = dynamic_cast<D3dVideoFrameBuffer*>(raw.get());
        if (!rate || !gpu || !gpu->HdrTexture() || gpu->retired()) {
            callback->OnFrameDropped(frame.rtp_timestamp(),0,true);
            return WEBRTC_VIDEO_CODEC_OK;
        }
        try {
            auto* device = gpu->deviceOwner()->device();
            if (!session || !session->Matches(device,frame.width(),frame.height())) {
                session = std::make_unique<EncodeSession>();
                session->Start(device,frame.width(),frame.height(),fps,rate);
            }
            webrtc::EncodedImage image;
            session->Encode(*gpu,types && !types->empty() && types->front()==FrameType::kVideoFrameKey,
                            rate,image,Mapping(frame.video_frame_buffer()));
            image.SetRtpTimestamp(frame.rtp_timestamp());
            image.ntp_time_ms_ = frame.ntp_time_ms();
            image.capture_time_ms_ = frame.timestamp_us()/1000;
            image._encodedWidth = frame.width();
            image._encodedHeight = frame.height();
            webrtc::CodecSpecificInfo info{};
            info.codecType = webrtc::kVideoCodecAV1;
            callback->OnEncodedImage(image,&info);
        } catch (const std::exception& e) {
            RTC_LOG(LS_WARNING) << "Switching viewer to SDR: " << e.what();
            session.reset();
            if (mapped && mapped->hdrFailed) *mapped->hdrFailed = true;
            callback->OnFrameDropped(frame.rtp_timestamp(),0,true);
            return WEBRTC_VIDEO_CODEC_ERROR;
        }
        return WEBRTC_VIDEO_CODEC_OK;
    }
};

class HdrDecoder final : public webrtc::VideoDecoder {
    Dav1dContext* decoder = nullptr;
    std::unique_ptr<HdrHardwareDecoder> gpu;
    HdrDecoderFactory openHardware;
    std::atomic<bool> hardwareActive{false};
    bool needsKeyframe = false;
    webrtc::DecodedImageCallback* sink = nullptr;
    std::shared_ptr<ViewerQuality> quality;
    unsigned failures = 0;
    using Clock = std::chrono::steady_clock;
    Clock::time_point observed{};
    Clock::duration busy{};
    void ObserveDecode(Clock::time_point start) {
        // Avoid a growing decode queue on machines that cannot sustain this
        // AV1 stream. Ignore startup and individual spikes. The H.264 path
        // can use the hardware decoder even when AV1 decoding is CPU-bound.
        if (!quality) return;
        const auto now = Clock::now();
        if (observed==Clock::time_point{}) { observed=now; return; }
        busy += now-start;
        const auto elapsed = now-observed;
        if (elapsed<std::chrono::seconds(3)) return;
        if (busy>elapsed*9/10) quality->hdrFailed=true;
        observed=now;
        busy={};
    }
    int Error() {
        if (++failures >= 3 && quality) quality->hdrFailed = true;
        return WEBRTC_VIDEO_CODEC_ERROR;
    }
public:
    HdrDecoder(std::shared_ptr<ViewerQuality> state, HdrDecoderFactory open) : openHardware(open), quality(std::move(state)) {}
    ~HdrDecoder() override { Release(); }
    bool Configure(const Settings& settings) override {
        if (decoder) dav1d_close(&decoder);
        if (settings.codec_type()!=webrtc::kVideoCodecAV1) return false;
        gpu.reset();
        hardwareActive = false;
        needsKeyframe = false;
        if (openHardware) {
            try { gpu = openHardware(); hardwareActive = bool(gpu); }
            catch (const std::exception& e) {
                RTC_LOG(LS_INFO) << "Using dav1d for HDR: " << e.what();
            }
        }
        Dav1dSettings config;
        dav1d_default_settings(&config);
        config.max_frame_delay = 1;
        config.n_threads = 4;
        config.frame_size_limit = 3840*2160;
        config.apply_grain = 0;
        config.logger.callback = nullptr;
        failures = 0;
        observed={}; busy={};
        if (dav1d_open(&decoder,&config)==0) return true;
        if (quality) quality->hdrFailed = true;
        return false;
    }
    int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback* callback) override {
        sink = callback;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t Release() override {
        if (decoder) dav1d_close(&decoder);
        gpu.reset();
        hardwareActive = false;
        sink = nullptr;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    DecoderInfo GetDecoderInfo() const override { return hardwareActive ? DecoderInfo{"NVDEC AV1 HDR10",true} : DecoderInfo{"dav1d AV1 HDR10",false}; }
    int32_t Decode(const webrtc::EncodedImage& image, int64_t) override {
        if (!decoder || !sink) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        if (!image.size() || image.size()>16*1024*1024) return Error();
        const auto start=Clock::now();
        if (gpu) {
            HdrPacket packet;
            if (!packet.Parse({image.data(),image.size()})) return Error();
            webrtc::scoped_refptr<HdrPicture> picture;
            try {
                picture = gpu->Decode(image);
            } catch (const std::exception& e) {
                RTC_LOG(LS_WARNING) << "Switching AV1 HDR playback to dav1d: " << e.what();
                gpu.reset();
                hardwareActive = false;
                openHardware = nullptr;
                needsKeyframe = !packet.sequence;
                observed={}; busy={};
            }
            if (picture) {
                auto frame = webrtc::VideoFrame::Builder().set_video_frame_buffer(WithMapping(picture,packet.mapping))
                    .set_rtp_timestamp(image.RtpTimestamp()).set_ntp_time_ms(image.ntp_time_ms_).build();
                failures = 0;
                ObserveDecode(start);
                sink->Decoded(frame);
                return WEBRTC_VIDEO_CODEC_OK;
            }
        }
        // The software decoder has no GPU reference pictures. Request a
        // keyframe instead of treating dependent frames as repeated failures.
        if (needsKeyframe && image._frameType!=FrameType::kVideoFrameKey) return WEBRTC_VIDEO_CODEC_ERROR;
        needsKeyframe = false;
        Dav1dData data{};
        uint8_t* bytes = dav1d_data_create(&data,image.size());
        if (!bytes) return Error();
        memcpy(bytes,image.data(),image.size());
        data.m.timestamp = image.RtpTimestamp();
        const int sent = dav1d_send_data(decoder,&data);
        dav1d_data_unref(&data);
        if (sent<0) { dav1d_flush(decoder); return Error(); }
        Dav1dPicture p{};
        if (dav1d_get_picture(decoder,&p)<0) return Error();
        struct ReturnPicture {
            Dav1dPicture* p;
            ~ReturnPicture() { dav1d_picture_unref(p); }
        } release{&p};
        const int w=p.p.w, h=p.p.h;
        if (p.m.timestamp!=image.RtpTimestamp() || p.p.bpc!=10 || p.p.layout!=DAV1D_PIXEL_LAYOUT_I420 ||
            !p.seq_hdr || p.seq_hdr->pri!=9 || p.seq_hdr->trc!=16 || p.seq_hdr->mtrx!=9 || p.seq_hdr->color_range ||
            w<2 || h<2 || w>3840 || h>2160 || w%2 || h%2) return Error();
        auto buffer = webrtc::make_ref_counted<HdrPicture>(w,h);
        auto* dst = buffer->pixels.get();
        if (libyuv::I010ToP010(static_cast<uint16_t*>(p.data[0]),int(p.stride[0]/2),
            static_cast<uint16_t*>(p.data[1]),int(p.stride[1]/2),
            static_cast<uint16_t*>(p.data[2]),int(p.stride[1]/2),dst,w,dst+w*h,w,w,h)) return Error();
        auto frame = webrtc::VideoFrame::Builder().set_video_frame_buffer(WithMapping(buffer,Unpack(p)))
            .set_rtp_timestamp(image.RtpTimestamp()).set_ntp_time_ms(image.ntp_time_ms_).build();
        failures = 0;
        ObserveDecode(start);
        sink->Decoded(frame);
        return WEBRTC_VIDEO_CODEC_OK;
    }
};
}
bool HasAv1Driver() { return Driver()!=nullptr; }
std::unique_ptr<webrtc::VideoEncoder> CreateHdrEncoder() { return std::make_unique<HdrEncoder>(); }
std::unique_ptr<webrtc::VideoDecoder> CreateHdrDecoder(std::shared_ptr<ViewerQuality> state, HdrDecoderFactory open) {
    return std::make_unique<HdrDecoder>(std::move(state),open);
}
}

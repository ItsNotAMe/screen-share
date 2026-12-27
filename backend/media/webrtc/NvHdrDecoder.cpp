#include "HdrAv1.h"
#include "D3dVideoFrameBuffer.h"
#include "api/make_ref_counted.h"
#include "../../../third_party/nvcodec/dynlink_cuda.h"
#include "../../../third_party/nvcodec/dynlink_nvcuvid.h"
#include <mutex>
#include <stdexcept>
#include <string>

namespace screenshare::media {
namespace {
using Microsoft::WRL::ComPtr;
void Check(CUresult status) {
    if (status != CUDA_SUCCESS)
        throw std::runtime_error("NVDEC driver error " + std::to_string(int(status)));
}
void Check(HRESULT status) {
    if (FAILED(status)) throw std::runtime_error("HDR decoder texture operation failed");
}

struct Module {
    HMODULE handle;
    explicit Module(const wchar_t* name) : handle(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        if (!handle) throw std::runtime_error("NVIDIA video driver unavailable");
    }
    ~Module() { FreeLibrary(handle); }
    template<class T> T* Load(const char* symbol) const {
        auto* entry = GetProcAddress(handle, symbol);
        if (!entry) throw std::runtime_error(std::string("Missing driver function ") + symbol);
        return reinterpret_cast<T*>(entry);
    }
};

struct Driver {
    Module cuda{L"nvcuda.dll"}, video{L"nvcuvid.dll"};
#define LOAD(lib, name) t##name* name = lib.Load<t##name>(#name)
    LOAD(cuda, cuInit);
    LOAD(cuda, cuD3D11GetDevices);
    LOAD(cuda, cuCtxCreate_v2);
    LOAD(cuda, cuCtxDestroy_v2);
    LOAD(cuda, cuCtxPushCurrent_v2);
    LOAD(cuda, cuCtxPopCurrent_v2);
    LOAD(cuda, cuGraphicsD3D11RegisterResource);
    LOAD(cuda, cuGraphicsUnregisterResource);
    LOAD(cuda, cuGraphicsMapResources);
    LOAD(cuda, cuGraphicsUnmapResources);
    LOAD(cuda, cuGraphicsSubResourceGetMappedArray);
    LOAD(cuda, cuMemcpy2D_v2);
    LOAD(video, cuvidGetDecoderCaps);
    LOAD(video, cuvidCreateVideoParser);
    LOAD(video, cuvidDestroyVideoParser);
    LOAD(video, cuvidParseVideoData);
    LOAD(video, cuvidCreateDecoder);
    LOAD(video, cuvidDestroyDecoder);
    LOAD(video, cuvidDecodePicture);
    LOAD(video, cuvidMapVideoFrame64);
    LOAD(video, cuvidUnmapVideoFrame64);
#undef LOAD
};

struct ContextScope {
    Driver& api;
    ContextScope(Driver& driver, CUcontext context) : api(driver) {
        Check(api.cuCtxPushCurrent_v2(context));
    }
    ~ContextScope() { CUcontext previous{}; api.cuCtxPopCurrent_v2(&previous); }
};

// The renderer retains the last frame for redraws. Never publish CUDA's
// reusable interop targets directly, even when WebRTC releases the picture.
class Planes final : public NativeNv12Frame {
    ComPtr<ID3D11Texture2D> planes_[2];
    mutable std::once_flag once_;
    mutable std::vector<uint8_t> bytes_;
public:
    Planes(ID3D11Device* device, const ComPtr<ID3D11Texture2D> (&source)[2]) {
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        for (int i=0; i<2; ++i) {
            D3D11_TEXTURE2D_DESC desc{};
            source[i]->GetDesc(&desc);
            Check(device->CreateTexture2D(&desc,nullptr,&planes_[i]));
            context->CopyResource(planes_[i].Get(),source[i].Get());
        }
        Check(device->GetDeviceRemovedReason());
    }
    ID3D11Texture2D* texture() const override { return planes_[0].Get(); }
    ID3D11Texture2D* chromaTexture() const override { return planes_[1].Get(); }
    std::span<const uint8_t> pixels() const override {
        // Optional thumbnail or test readback, never on the playback path.
        std::call_once(once_,[&] {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            texture()->GetDevice(&device);
            device->GetImmediateContext(&context);
            D3D11_TEXTURE2D_DESC desc{};
            texture()->GetDesc(&desc);
            const size_t pitch = desc.Width*2;
            bytes_.resize(pitch*desc.Height*3/2);
            auto* dest = bytes_.data();
            for (const auto& plane : planes_) {
                plane->GetDesc(&desc);
                desc.Usage = D3D11_USAGE_STAGING;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                desc.BindFlags = 0;
                ComPtr<ID3D11Texture2D> staging;
                Check(device->CreateTexture2D(&desc,nullptr,&staging));
                context->CopyResource(staging.Get(),plane.Get());
                D3D11_MAPPED_SUBRESOURCE mapped{};
                Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
                for (UINT y=0; y<desc.Height; ++y, dest+=pitch)
                    memcpy(dest,static_cast<uint8_t*>(mapped.pData)+y*mapped.RowPitch,pitch);
                context->Unmap(staging.Get(),0);
            }
        });
        return bytes_;
    }
};

class Decoder final : public HdrHardwareDecoder {
    Driver api;
    std::shared_ptr<D3dVideoDevice> gpu;
    CUcontext context = nullptr;
    CUvideoparser parser = nullptr;
    CUvideodecoder decoder = nullptr;
    ComPtr<ID3D11Texture2D> targets[2];
    CUgraphicsResource resources[2]{};
    CUVIDDECODECAPS caps{};
    unsigned width = 0, height = 0;
    int index = -1;
    CUvideotimestamp timestamp = 0;
    bool submitted = false;

    void CloseSequence() noexcept {
        for (int i=0; i<2; ++i) {
            if (resources[i]) api.cuGraphicsUnregisterResource(resources[i]);
            resources[i] = nullptr;
            targets[i].Reset();
        }
        if (decoder) api.cuvidDestroyDecoder(decoder);
        decoder = nullptr;
    }
    int Sequence(const CUVIDEOFORMAT& format) {
        const auto w = format.coded_width, h = format.coded_height;
        const auto count = format.min_num_decode_surfaces;
        const auto& area = format.display_area;
        if (format.codec != cudaVideoCodec_AV1 || format.chroma_format != cudaVideoChromaFormat_420 ||
            format.bit_depth_luma_minus8 != 2 || format.bit_depth_chroma_minus8 != 2 ||
            w<2 || h<2 || w>3840 || h>2160 || w%2 || h%2 || w>caps.nMaxWidth || h>caps.nMaxHeight ||
            area.left || area.top || area.right!=int(w) || area.bottom!=int(h) || count<2 || count>16)
            return 0;
        CloseSequence();
        width = w;
        height = h;
        CUVIDDECODECREATEINFO config{};
        config.CodecType = format.codec;
        config.ChromaFormat = format.chroma_format;
        config.bitDepthMinus8 = 2;
        config.ulWidth = config.ulTargetWidth = width;
        config.ulHeight = config.ulTargetHeight = height;
        config.ulNumDecodeSurfaces = count;
        config.ulNumOutputSurfaces = 1;
        config.OutputFormat = cudaVideoSurfaceFormat_P016;
        config.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
        Check(api.cuvidCreateDecoder(&decoder,&config));
        for (int i=0; i<2; ++i) {
            D3D11_TEXTURE2D_DESC desc{width>>i,height>>i,1,1,
                i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM,
                {1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
            Check(gpu->device()->CreateTexture2D(&desc,nullptr,&targets[i]));
            Check(api.cuGraphicsD3D11RegisterResource(&resources[i],targets[i].Get(),0));
        }
        return count;
    }

    webrtc::scoped_refptr<HdrPicture> Output() {
        CUVIDPROCPARAMS params{};
        params.progressive_frame = 1;
        CUdeviceptr address{};
        unsigned pitch{};
        Check(api.cuvidMapVideoFrame64(decoder,index,&address,&pitch,&params));
        struct Release {
            Decoder& self;
            CUdeviceptr address;
            bool mapped = false;
            ~Release() {
                if (mapped) self.api.cuGraphicsUnmapResources(2,self.resources,nullptr);
                self.api.cuvidUnmapVideoFrame64(self.decoder,address);
            }
        } release{*this,address};
        Check(api.cuGraphicsMapResources(2,resources,nullptr));
        release.mapped = true;
        for (int i=0; i<2; ++i) {
            CUDA_MEMCPY2D copy{};
            copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
            copy.srcDevice = address + size_t(i)*height*pitch;
            copy.srcPitch = pitch;
            copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
            Check(api.cuGraphicsSubResourceGetMappedArray(&copy.dstArray,resources[i],0,0));
            copy.WidthInBytes = width*2;
            copy.Height = height>>i;
            Check(api.cuMemcpy2D_v2(&copy));
        }
        release.mapped = false;
        Check(api.cuGraphicsUnmapResources(2,resources,nullptr));
        return webrtc::make_ref_counted<HdrPicture>(int(width),int(height),
            std::make_shared<Planes>(gpu->device(),targets));
    }
public:
    void Start() {
        Check(api.cuInit(0));
        gpu = std::make_shared<D3dVideoDevice>();
        CUdevice id{};
        unsigned count{};
        Check(api.cuD3D11GetDevices(&count,&id,1,gpu->device(),CU_D3D11_DEVICE_LIST_ALL));
        if (count!=1) throw std::runtime_error("No compatible NVDEC adapter");
        // Block while waiting for GPU completion instead of spinning on the viewer CPU.
        Check(api.cuCtxCreate_v2(&context,CU_CTX_SCHED_BLOCKING_SYNC,id));
        CUcontext current{};
        Check(api.cuCtxPopCurrent_v2(&current));
        ContextScope scope(api,context);
        caps.eCodecType = cudaVideoCodec_AV1;
        caps.eChromaFormat = cudaVideoChromaFormat_420;
        caps.nBitDepthMinus8 = 2;
        Check(api.cuvidGetDecoderCaps(&caps));
        if (!caps.bIsSupported || !(caps.nOutputFormatMask & (1u<<cudaVideoSurfaceFormat_P016)))
            throw std::runtime_error("Hardware AV1 10-bit unsupported");
        CUVIDPARSERPARAMS options{};
        options.CodecType = cudaVideoCodec_AV1;
        options.ulMaxNumDecodeSurfaces = 1;
        options.ulClockRate = 90000;
        options.pUserData = this;
        options.pfnSequenceCallback = [](void* ptr,CUVIDEOFORMAT* f) -> int {
            try { return static_cast<Decoder*>(ptr)->Sequence(*f); }
            catch (...) { return 0; }
        };
        options.pfnDecodePicture = [](void* ptr,CUVIDPICPARAMS* p) -> int {
            auto& self = *static_cast<Decoder*>(ptr);
            if (!self.decoder || self.submitted) return 0;
            self.submitted = true;
            return self.api.cuvidDecodePicture(self.decoder,p)==CUDA_SUCCESS;
        };
        options.pfnDisplayPicture = [](void* ptr,CUVIDPARSERDISPINFO* p) -> int {
            auto& self = *static_cast<Decoder*>(ptr);
            if (!p || self.index>=0 || p->timestamp!=self.timestamp) return 0;
            self.index = p->picture_index;
            return 1;
        };
        Check(api.cuvidCreateVideoParser(&parser,&options));
    }
    ~Decoder() override {
        if (!context) return;
        if (api.cuCtxPushCurrent_v2(context)==CUDA_SUCCESS) {
            if (parser) api.cuvidDestroyVideoParser(parser);
            CloseSequence();
            CUcontext current{};
            api.cuCtxPopCurrent_v2(&current);
        }
        api.cuCtxDestroy_v2(context);
    }
    webrtc::scoped_refptr<HdrPicture> Decode(const webrtc::EncodedImage& image) override {
        ContextScope scope(api,context);
        index = -1;
        submitted = false;
        CUVIDSOURCEDATAPACKET packet{};
        packet.flags = CUVID_PKT_TIMESTAMP | CUVID_PKT_ENDOFPICTURE;
        packet.payload = image.data();
        packet.payload_size = static_cast<unsigned>(image.size());
        packet.timestamp = timestamp = image.RtpTimestamp();
        Check(api.cuvidParseVideoData(parser,&packet));
        if (index<0 || !submitted) throw std::runtime_error("Missing low-delay NVDEC output");
        return Output();
    }
};
}
std::unique_ptr<HdrHardwareDecoder> OpenNvHdrDecoder() {
    auto decoder = std::make_unique<Decoder>();
    decoder->Start();
    return decoder;
}
}

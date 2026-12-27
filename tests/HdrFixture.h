#pragma once
#include "media/webrtc/HdrAv1.h"
#include "media/webrtc/MappedVideoBuffer.h"
#include "media/webrtc/D3dVideoFrameBuffer.h"
#include <DirectXPackedVector.h>

inline screenshare::CapturedFrame HdrFixture(const std::shared_ptr<screenshare::media::D3dVideoDevice>& device,int w,int h) {
    screenshare::CapturedFrame raw;
    raw.width=w; raw.height=h; raw.nv12OwnedAndComplete=true;
    raw.d3dDevice=device->device();
    D3D11_TEXTURE2D_DESC desc{UINT(w),UINT(h),1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    raw.nv12Texture = device->UploadNv12(w,h,std::vector<uint8_t>(w*h*3/2,128))->RetainedNv12().nv12Texture;
    desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    std::vector<DirectX::PackedVector::XMHALF4> data;
    data.reserve(w*h);
    for (int y=0;y<h;++y) for(int x=0;x<w;++x) {
        const float v=x<w/2 ? 3.f : 12.f;
        data.emplace_back(v,v,v,1.f);
    }
    D3D11_SUBRESOURCE_DATA source{data.data(),UINT(w*8),0};
    if (FAILED(raw.d3dDevice->CreateTexture2D(&desc,&source,&raw.hdrTexture))) throw std::runtime_error("scRGB texture");
    return raw;
}

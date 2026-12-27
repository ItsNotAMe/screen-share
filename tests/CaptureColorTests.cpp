#include "capture/DesktopCapturer.h"
#include "video/Nv12Convert.h"

#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>

namespace screenshare {
namespace {
using Rgb = std::array<int, 3>;
// Keep a whole 2x2 chroma block clear of resize filter taps at each boundary.
constexpr int patchWidth = 16;
constexpr Rgb samples[] = {{0,0,0}, {24,24,24}, {94,80,69}, {128,128,128},
    {220,220,220}, {231,221,211}, {245,233,135}, {50,140,232}, {255,255,255}};

float Linear(int code)
{
    const float v = code / 255.f;
    return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f);
}

void Check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}
}

// Run the real capture conversion and NV12 passes without capturing any windows.
struct CaptureColorTest {
    DesktopCapturer capture;
    CaptureColorTest()
    {
        capture.config_.includeNv12 = true;
        D3D_FEATURE_LEVEL feature{};
        for (auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            if (SUCCEEDED(D3D11CreateDevice(nullptr, driver, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                    &capture.device_, &feature, &capture.context_))) return;
        }
        throw std::runtime_error("No D3D11 test device");
    }

    template<typename Pixel>
    CapturedFrame Convert(DXGI_FORMAT format, const std::vector<Pixel>& row)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(row.size());
        desc.Height = 8;
        desc.Format = format;
        desc.SampleDesc.Count = desc.MipLevels = desc.ArraySize = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<Pixel> data;
        for (UINT i = 0; i < desc.Height; ++i) data.insert(data.end(), row.begin(), row.end());
        D3D11_SUBRESOURCE_DATA input{data.data(), UINT(sizeof(Pixel) * row.size()), 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Check(SUCCEEDED(capture.device_->CreateTexture2D(&desc, &input, &texture)), "test texture");
        return capture.ReadTextureFrame(texture.Get(), desc, 0).value();
    }

    CapturedFrame ScRgb(float white)
    {
        std::vector<DirectX::PackedVector::XMHALF4> row;
        for (const auto& rgb : samples) {
            const float scale = white / 80;
            row.insert(row.end(), patchWidth, {Linear(rgb[0])*scale, Linear(rgb[1])*scale, Linear(rgb[2])*scale, 1.f});
        }
        return Convert(DXGI_FORMAT_R16G16B16A16_FLOAT, row);
    }

    static void Verify(const CapturedFrame& frame)
    {
        const auto video = ConvertNv12ToBgra(frame.nv12Pixels.data(), frame.nv12Pixels.size(),
            frame.width, frame.height);
        int worst = 0, videoError = 0;
        for (size_t i = 0; i < std::size(samples); ++i) {
            const size_t x = (2*i+1) * frame.width / (2*std::size(samples));
            for (size_t c = 0; c < 3; ++c) {
                const size_t index = 4*x + 2-c;
                const int value = int(frame.pixels[index]);
                worst = std::max(worst, std::abs(value - samples[i][c]));
                videoError = std::max(videoError, std::abs(video[index] - value));
            }
        }
        std::cout << " max preview error " << worst << ", NV12 round-trip error " << videoError << '\n';
        Check(worst <= 1, "SDR reference changed");
        Check(videoError <= 3, "NV12 levels changed");
    }

    void Run()
    {
        // Probe the actual monitor when one exists, then inject independent
        // levels so an SDR-only or headless machine covers the HDR paths too.
        capture.DetectOutputColorSpaceForMonitor(MonitorFromPoint({0,0}, MONITOR_DEFAULTTOPRIMARY));
        if (capture.whiteLevel_.SDRWhiteLevel) {
            const float white = capture.whiteLevel_.SDRWhiteLevel * 80.f / 1000;
            std::cout << "Display " << white << " nits";
            Verify(ScRgb(white));
            capture.selectedDisplay_.Monitor = capture.colorMonitor_;
            capture.nextColorCheck_ = {};
            capture.whiteLevel_.SDRWhiteLevel = 1;
            capture.RefreshCaptureColor();
            Check(capture.whiteLevel_.SDRWhiteLevel > 1, "stale SDR white");
        }
        capture.outputHdrActive_ = true;
        for (unsigned level : {1000u, 2000u, 3000u, 4000u, 6000u, 0u}) {
            const float white = level ? level * 80.f / 1000 : 203.f;
            capture.whiteLevel_.SDRWhiteLevel = level;
            std::cout << "scRGB " << white << " nits";
            Verify(ScRgb(white));
        }
        capture.SetTargetSize(patchWidth * std::size(samples) / 2, 4);
        capture.whiteLevel_.SDRWhiteLevel = 3000;
        std::cout << "Scaled HDR";
        Verify(ScRgb(240));
        capture.outputHdrActive_ = false;
        capture.outputColorSpace_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        std::vector<uint32_t> sdr;
        for (const auto& rgb : samples)
            sdr.insert(sdr.end(), patchWidth, 0xff000000u | (rgb[0]<<16) | (rgb[1]<<8) | rgb[2]);
        std::cout << "Scaled SDR";
        Verify(Convert(DXGI_FORMAT_B8G8R8A8_UNORM, sdr));
        capture.SetTargetSize(0, 0);
        std::cout << "Native SDR";
        Verify(Convert(DXGI_FORMAT_B8G8R8A8_UNORM, sdr));
    }
};
}

int main()
{
    try { screenshare::CaptureColorTest{}.Run(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

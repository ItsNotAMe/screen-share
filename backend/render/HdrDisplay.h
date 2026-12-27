#pragma once
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace screenshare {
// Follow the screen containing the actual video window (including PiP).
// Keep the DXGI snapshot until the display topology or HDR mode changes.
class HdrDisplay {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory_;
    HMONITOR monitor_ = nullptr;
    bool active_ = false;
public:
    bool Active(HWND window) {
        const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
        if (!monitor) return false;
        if (monitor == monitor_ && factory_ && factory_->IsCurrent()) return active_;
        monitor_ = monitor;
        active_ = false;
        factory_.Reset();
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory_)))) return false;
        for (UINT i=0;;++i) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory_->EnumAdapters1(i,&adapter))) return false;
            for (UINT j=0;;++j) {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(j,&output))) break;
                Microsoft::WRL::ComPtr<IDXGIOutput6> extended;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output.As(&extended)) || FAILED(extended->GetDesc1(&desc)) ||
                    desc.Monitor!=monitor) continue;
                active_ = desc.ColorSpace==DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                    desc.ColorSpace==DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020 ||
                    desc.ColorSpace==DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
                return active_;
            }
        }
    }
};
}

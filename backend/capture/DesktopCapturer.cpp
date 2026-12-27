#include "capture/DesktopCapturer.h"
#include "capture/LatestQueuedFrame.h"
#include "core/ShortWait.h"
#include <dwmapi.h>
#include "capture/WindowsCaptureDispatcher.h"
#include "capture/CaptureBackendPolicy.h"
#include "capture/DxgiCursor.h"

#include <Windows.h>
#include <d3dcompiler.h>
#include <d3d10.h>
#include <thread>
#include <dxgi1_6.h>
#include <inspectable.h>
#include <roapi.h>
#include <windows.graphics.capture.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

extern "C" HRESULT WINAPI CreateDirect3D11DeviceFromDXGIDevice(
    IDXGIDevice* dxgiDevice,
    IInspectable** graphicsDevice);

struct IDirect3DDxgiInterfaceAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID iid, void** object) = 0;
};

namespace screenshare {

namespace capture = winrt::Windows::Graphics::Capture;
namespace direct3d11 = winrt::Windows::Graphics::DirectX::Direct3D11;
namespace directx = winrt::Windows::Graphics::DirectX;
namespace metadata = winrt::Windows::Foundation::Metadata;
namespace graphics = winrt::Windows::Graphics;
namespace appcap = winrt::Windows::Security::Authorization::AppCapabilityAccess;

struct WindowsGraphicsCaptureState {
    capture::GraphicsCaptureItem item{nullptr};
    capture::Direct3D11CaptureFramePool framePool{nullptr};
    capture::GraphicsCaptureSession session{nullptr};
    direct3d11::IDirect3DDevice device{nullptr};
    graphics::SizeInt32 size{};
    std::shared_ptr<std::atomic<bool>> closed = std::make_shared<std::atomic<bool>>(false);
    capture::GraphicsCaptureItem::Closed_revoker closedRevoker;
    DWORD sourceProcess = 0, sourceThread = 0;
    void WatchClosure() {
        closedRevoker = item.Closed(winrt::auto_revoke, [flag = closed](auto&&, auto&&) { flag->store(true); });
    }
};

namespace {

void ThrowIfFailed(HRESULT hr, const char* operation)
{
    if (FAILED(hr)) {
        if (hr == E_ACCESSDENIED && std::string(operation).find("DuplicateOutput") != std::string::npos) {
            throw CaptureBackendError(hr,
                std::string(operation) +
                " failed: Access is denied. Desktop Duplication requires an interactive desktop session; "
                "close other screen-capture apps, avoid secure/admin desktops, or use the Windows Graphics Capture backend.");
        }

        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG)
            throw CaptureDeviceLostError(hr);
        throw CaptureBackendError(hr, std::string(operation) + " failed: " + HResultMessage(hr));
    }
}

std::wstring OutputDeviceName(const DXGI_OUTPUT_DESC& desc)
{
    return desc.DeviceName;
}

std::wstring AdapterName(const DXGI_ADAPTER_DESC1& desc)
{
    return desc.Description;
}

bool IsBgra8Format(DXGI_FORMAT format)
{
    return
        format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8X8_UNORM ||
        format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}

bool IsPlainBgra8Format(DXGI_FORMAT format)
{
    return
        format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        format == DXGI_FORMAT_B8G8R8X8_UNORM;
}

bool IsRgbUnormFormat(DXGI_FORMAT format)
{
    return
        format == DXGI_FORMAT_R10G10B10A2_UNORM;
}

bool IsSrgbFormat(DXGI_FORMAT format)
{
    return
        format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ||
        format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
}

bool IsScRgbFormat(DXGI_FORMAT format)
{
    return
        format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
        format == DXGI_FORMAT_R32G32B32A32_FLOAT ||
        format == DXGI_FORMAT_R11G11B10_FLOAT;
}

int PositiveEvenDimension(int value)
{
    return std::max(2, value & ~1);
}

bool IsHdrColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace)
{
    return
        colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
        colorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020 ||
        colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
}

bool IsPqP2020ColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace)
{
    return
        colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
        colorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
}

const char* AppCapabilityAccessStatusName(appcap::AppCapabilityAccessStatus status)
{
    switch (status) {
    case appcap::AppCapabilityAccessStatus::DeniedBySystem:
        return "DeniedBySystem";
    case appcap::AppCapabilityAccessStatus::NotDeclaredByApp:
        return "NotDeclaredByApp";
    case appcap::AppCapabilityAccessStatus::DeniedByUser:
        return "DeniedByUser";
    case appcap::AppCapabilityAccessStatus::UserPromptRequired:
        return "UserPromptRequired";
    case appcap::AppCapabilityAccessStatus::Allowed:
        return "Allowed";
    default:
        return "Unknown";
    }
}

std::wstring WindowTitle(HWND hwnd)
{
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) {
        return {};
    }

    std::wstring title(static_cast<size_t>(length), L'\0');
    const int copied = GetWindowTextW(hwnd, title.data(), length + 1);
    if (copied <= 0) {
        return {};
    }
    title.resize(static_cast<size_t>(copied));
    return title;
}

std::wstring ProcessNameForWindow(HWND hwnd)
{
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == 0) {
        return {};
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr) {
        return {};
    }

    std::wstring path(32768, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    std::wstring processName;
    if (QueryFullProcessImageNameW(process, 0, path.data(), &size) != 0 && size > 0) {
        path.resize(size);
        const size_t slash = path.find_last_of(L"\\/");
        processName = slash == std::wstring::npos ? path : path.substr(slash + 1);
    }

    CloseHandle(process);
    return processName;
}

bool IsWindowCaptureCandidate(HWND hwnd)
{
    if (hwnd == nullptr || IsWindow(hwnd) == 0 || IsWindowVisible(hwnd) == 0) {
        return false;
    }
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) {
        return false;
    }

    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == GetCurrentProcessId()) {
        return false;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) {
        return false;
    }

    RECT rect{};
    if (GetWindowRect(hwnd, &rect) == 0 || rect.right <= rect.left || rect.bottom <= rect.top) {
        return false;
    }

    return !WindowTitle(hwnd).empty();
}

int CompareOrdinalIgnoreCase(const std::wstring& lhs, const std::wstring& rhs)
{
    const int result = CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE);
    if (result == CSTR_LESS_THAN) {
        return -1;
    }
    if (result == CSTR_GREATER_THAN) {
        return 1;
    }
    return 0;
}

void ConfigureWindowsGraphicsCaptureBorder(capture::GraphicsCaptureSession const& session, bool borderRequired)
{
    if (!metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession",
            L"IsBorderRequired")) {
        if (!borderRequired) {
            std::cerr << "WGC borderless capture is not supported by this Windows version; keeping capture border.\n";
        }
        return;
    }

    if (borderRequired) {
        session.IsBorderRequired(true);
        return;
    }

    try {
        if (metadata::ApiInformation::IsMethodPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureAccess",
                L"RequestAccessAsync",
                1)) {
            const auto accessStatus =
                capture::GraphicsCaptureAccess::RequestAccessAsync(capture::GraphicsCaptureAccessKind::Borderless).get();
            if (accessStatus != appcap::AppCapabilityAccessStatus::Allowed) {
                std::cerr
                    << "WGC borderless access was not granted ("
                    << AppCapabilityAccessStatusName(accessStatus)
                    << "); Windows may keep the capture border.\n";
            }
        }

        session.IsBorderRequired(false);
    } catch (const winrt::hresult_error& error) {
        std::cerr
            << "WGC borderless capture request failed: "
            << Narrow(error.message().c_str())
            << "; keeping capture border.\n";
    }
}

// DXGI names the GDI source. Windows stores the SDR brightness on its target,
// whose ID need not match the source ID (or the DXGI output index).
DISPLAYCONFIG_SDR_WHITE_LEVEL FindWhiteLevel(const wchar_t* deviceName)
{
    constexpr UINT flags = QDC_ONLY_ACTIVE_PATHS;
    UINT paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(flags, &paths, &modes) != ERROR_SUCCESS) return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> pathInfo(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modeInfo(modes);
    if (QueryDisplayConfig(flags, &paths, pathInfo.data(), &modes, modeInfo.data(), nullptr) != ERROR_SUCCESS)
        return {};
    for (UINT i = 0; i < paths; ++i) {
        const auto& path = pathInfo[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
            path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            _wcsicmp(source.viewGdiDeviceName, deviceName) != 0) continue;

        DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
        level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level),
            path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS && level.SDRWhiteLevel)
            return level;
    }
    return {};
}

uint32_t ColorConversionMode(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE colorSpace, bool hdrToSdr, bool outputHdrActive)
{
    if (hdrToSdr && IsScRgbFormat(format)) {
        return 1;
    }
    if (hdrToSdr && IsPqP2020ColorSpace(colorSpace) && format == DXGI_FORMAT_R10G10B10A2_UNORM) {
        return 4;
    }
    if (hdrToSdr && outputHdrActive && IsRgbUnormFormat(format)) {
        return 3;
    }
    if (hdrToSdr && outputHdrActive && IsPlainBgra8Format(format)) {
        return 5;
    }
    if (IsSrgbFormat(format)) {
        return 2;
    }
    return 0;
}

struct ScaleConstants {
    uint32_t colorConversionMode = 0;
    float hdrSdrWhiteNits = 203.0f;
    float hdrSdrBgraExposure = 0.88f;
    float sharpResize = 0.0f;
    float sourceWidth = 1.0f;
    float sourceHeight = 1.0f;
    float outputWidth = 1.0f;
    float outputHeight = 1.0f;
    float resizeSharpness = 0.0f;
    uint32_t studioPq = 0;
    float padding1 = 0.0f;
    float padding2 = 0.0f;
};

static_assert((sizeof(ScaleConstants) % 16) == 0, "D3D constant buffers must be 16-byte aligned");

Microsoft::WRL::ComPtr<ID3DBlob> CompileShader(const char* source, const char* entryPoint, const char* target)
{
    Microsoft::WRL::ComPtr<ID3DBlob> shader;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;

    const HRESULT result = D3DCompile(
        source,
        std::strlen(source),
        nullptr,
        nullptr,
        nullptr,
        entryPoint,
        target,
        D3DCOMPILE_ENABLE_STRICTNESS,
        0,
        &shader,
        &errors);

    if (FAILED(result)) {
        std::string message = HResultMessage(result);
        if (errors) {
            message += ": ";
            message.append(
                static_cast<const char*>(errors->GetBufferPointer()),
                errors->GetBufferSize());
        }

        throw std::runtime_error("D3DCompile failed for " + std::string(entryPoint) + ": " + message);
    }

    return shader;
}

} // namespace

DesktopCapturer::DesktopCapturer()
{
}

DesktopCapturer::~DesktopCapturer()
{
    Stop();
}

std::vector<DisplayInfo> DesktopCapturer::EnumerateDisplays()
{
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    ThrowIfFailed(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    std::vector<DisplayInfo> displays;
    int displayIndex = 0;

    for (UINT adapterIndex = 0;; ++adapterIndex) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        HRESULT adapterResult = factory->EnumAdapters1(adapterIndex, &adapter);
        if (adapterResult == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        ThrowIfFailed(adapterResult, "IDXGIFactory1::EnumAdapters1");

        DXGI_ADAPTER_DESC1 adapterDesc{};
        ThrowIfFailed(adapter->GetDesc1(&adapterDesc), "IDXGIAdapter1::GetDesc1");

        for (UINT outputIndex = 0;; ++outputIndex) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            HRESULT outputResult = adapter->EnumOutputs(outputIndex, &output);
            if (outputResult == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            ThrowIfFailed(outputResult, "IDXGIAdapter1::EnumOutputs");

            DXGI_OUTPUT_DESC outputDesc{};
            ThrowIfFailed(output->GetDesc(&outputDesc), "IDXGIOutput::GetDesc");

            DisplayInfo info;
            info.index = displayIndex++;
            info.adapterName = AdapterName(adapterDesc);
            info.outputName = OutputDeviceName(outputDesc);
            info.left = outputDesc.DesktopCoordinates.left;
            info.top = outputDesc.DesktopCoordinates.top;
            info.right = outputDesc.DesktopCoordinates.right;
            info.bottom = outputDesc.DesktopCoordinates.bottom;
            info.attachedToDesktop = outputDesc.AttachedToDesktop != FALSE;
            displays.push_back(std::move(info));
        }
    }

    return displays;
}

std::vector<WindowCaptureInfo> DesktopCapturer::EnumerateWindows()
{
    std::vector<WindowCaptureInfo> windows;

    EnumWindows(
        [](HWND hwnd, LPARAM parameter) -> BOOL {
            auto* result = reinterpret_cast<std::vector<WindowCaptureInfo>*>(parameter);
            if (result == nullptr || !IsWindowCaptureCandidate(hwnd)) {
                return TRUE;
            }

            RECT rect{};
            if (GetWindowRect(hwnd, &rect) == 0) {
                return TRUE;
            }

            DWORD processId = 0;
            GetWindowThreadProcessId(hwnd, &processId);

            WindowCaptureInfo info;
            info.handle = reinterpret_cast<uint64_t>(hwnd);
            info.processId = processId;
            info.title = WindowTitle(hwnd);
            info.processName = ProcessNameForWindow(hwnd);
            info.left = rect.left;
            info.top = rect.top;
            info.right = rect.right;
            info.bottom = rect.bottom;
            result->push_back(std::move(info));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));

    std::sort(windows.begin(), windows.end(), [](const WindowCaptureInfo& lhs, const WindowCaptureInfo& rhs) {
        const std::wstring lhsGroup = lhs.processName.empty() ? lhs.title : lhs.processName;
        const std::wstring rhsGroup = rhs.processName.empty() ? rhs.title : rhs.processName;
        const int groupCompare = CompareOrdinalIgnoreCase(lhsGroup, rhsGroup);
        if (groupCompare != 0) {
            return groupCompare < 0;
        }
        return CompareOrdinalIgnoreCase(lhs.title, rhs.title) < 0;
    });

    return windows;
}

void DesktopCapturer::Start(const CaptureConfig& config)
{
    Stop();
    config_ = config;
    if (config.sourceType == CaptureSourceType::Window) {
        if (config.backend != CaptureBackend::WindowsGraphicsCapture) {
            throw std::invalid_argument("Window capture requires the Windows Graphics Capture backend");
        }
        CreateWindowsGraphicsCaptureForWindow(config.windowHandle);
    } else if (config.backend == CaptureBackend::WindowsGraphicsCapture) {
        SelectDisplay(config.displayIndex);
        StartDisplayCapture(config.allowDisplayFallback, [&] {
            try { CreateWindowsGraphicsCaptureForDisplay(config.displayIndex); }
            catch (const winrt::hresult_error& error) { throw CaptureBackendError(error.code(), "WGC display startup failed"); }
        }, [&] {
            // Retain the selected output through fallback; never enumerate again.
            const auto adapter = selectedAdapter_;
            const auto output = selectedOutput_;
            const auto description = selectedDisplay_;
            Stop(); // Also close any partially constructed WGC session/pool.
            selectedAdapter_ = adapter; selectedOutput_ = output; selectedDisplay_ = description;
            CreateSelectedDuplication();
            displayFallback_ = true;
            config_.backend = CaptureBackend::DesktopDuplication;
        });
    } else {
        CreateDuplicationForDisplay(config.displayIndex);
    }
    sourceState_ = CaptureSourceState::Active;
}

void DesktopCapturer::Stop()
{
    sourceState_ = CaptureSourceState::Stopped;
    if (wgc_) {
        WindowsCaptureDispatcher::Pump();
        if (config_.sourceType == CaptureSourceType::Window && !wgc_->closed->load()) {
            DWORD process = 0;
            const DWORD thread = GetWindowThreadProcessId(reinterpret_cast<HWND>(config_.windowHandle), &process);
            if (!thread || thread != wgc_->sourceThread || process != wgc_->sourceProcess)
                WindowsCaptureDispatcher::Wait([&] { return wgc_->closed->load(); },
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(250));
        }
        wgc_->closedRevoker.revoke();
        // Return queued frames and submit outstanding GPU commands before
        // stopping the producer. Dispose the pool after the session stops.
        try {
            if (wgc_->framePool) for (int i = 0; i < 2; ++i) {
                auto frame = wgc_->framePool.TryGetNextFrame();
                if (!frame) break;
                frame.Close();
            }
        } catch (const winrt::hresult_error&) {}
        if (context_) context_->Flush();
        try { if (wgc_->session) wgc_->session.Close(); } catch (const winrt::hresult_error&) {}
        try { if (wgc_->framePool) wgc_->framePool.Close(); } catch (const winrt::hresult_error&) {}
    }
    wgc_.reset();
    ResetGraphicsResources();
    selectedOutput_.Reset(); selectedAdapter_.Reset(); selectedDisplay_ = {};
    displayFallback_ = false;
    dispatcher_.reset();
    if (winrtInitialized_) {
        winrt::clear_factory_cache();
        RoUninitialize();
        winrtInitialized_ = false;
    }
}

void DesktopCapturer::ResetGraphicsResources()
{
    cursor_.reset();
    duplication_.Reset();
    sourceTexture_.Reset();
    sourceView_.Reset();
    scaledTexture_.Reset();
    scaledTarget_.Reset();
    stagingTexture_.Reset();
    scaleVertexShader_.Reset();
    scalePixelShader_.Reset();
    scaleSampler_.Reset();
    scaleConstants_.Reset();
    nv12InputTexture_.Reset();
    nv12InputView_.Reset();
    nv12Textures_.clear();
    nv12StagingTexture_.Reset();
    nv12VertexShader_.Reset();
    nv12LumaPixelShader_.Reset();
    nv12ChromaPixelShader_.Reset();
    nv12Completion_.Reset();
    context_.Reset();
    device_.Reset();
    std::memset(&sourceTextureDesc_, 0, sizeof(sourceTextureDesc_));
    std::memset(&scaledDesc_, 0, sizeof(scaledDesc_));
    std::memset(&stagingDesc_, 0, sizeof(stagingDesc_));
    std::memset(&nv12InputDesc_, 0, sizeof(nv12InputDesc_));
    std::memset(&nv12TextureDesc_, 0, sizeof(nv12TextureDesc_));
    std::memset(&nv12StagingDesc_, 0, sizeof(nv12StagingDesc_));
    nv12TextureCursor_ = 0;
    outputColorSpace_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    outputHdrActive_ = false;
    colorFactory_.Reset();
    colorMonitor_ = nullptr;
    whiteLevel_ = {};
    nextColorCheck_ = {};
    lastColorConversionMode_ = 0;
}

void DesktopCapturer::RebuildWindowDevice()
{
    if (!config_.ownedNv12 || config_.sourceType != CaptureSourceType::Window || !wgc_)
        throw std::logic_error("Device rebuild requires an active owned WGC window source");
    RebuildDevice();
}

void DesktopCapturer::RebuildDevice()
{
    if (!config_.ownedNv12) throw std::logic_error("Device rebuild requires owned frames");
    if (config_.sourceType == CaptureSourceType::Display) {
        ValidateSelectedDisplay();
        if (!wgc_) {
            ResetGraphicsResources();
            CreateSelectedDuplication();
            sourceState_ = CaptureSourceState::Active;
            return;
        }
    }
    if (!wgc_) throw std::logic_error("Capture source is not available for recovery");
    const auto validateSource = [&] {
        if (config_.sourceType == CaptureSourceType::Display) {
            ValidateSelectedDisplay();
            if (!wgc_->closed->load()) return;
            sourceState_ = CaptureSourceState::Closed;
            throw std::runtime_error("Selected display closed during recovery");
        }
        DWORD process = 0;
        const auto thread = GetWindowThreadProcessId(reinterpret_cast<HWND>(config_.windowHandle), &process);
        if (sourceState_ == CaptureSourceState::Closed || wgc_->closed->load() || !thread ||
            thread != wgc_->sourceThread || process != wgc_->sourceProcess) {
            sourceState_ = CaptureSourceState::Closed;
            throw std::runtime_error("Selected capture source closed during recovery");
        }
    };
    validateSource();
    // Keep item + closure subscription alive throughout. Creating a new item
    // from the numeric HWND here could accidentally select a replacement window.
    try {
        try {
            for (int i = 0; wgc_->framePool && i < 2; ++i) {
                auto frame = wgc_->framePool.TryGetNextFrame();
                if (!frame) break;
                frame.Close();
            }
        } catch (const winrt::hresult_error&) {}
        if (context_) context_->Flush();
        try { if (wgc_->session) wgc_->session.Close(); } catch (const winrt::hresult_error&) {}
        try { if (wgc_->framePool) wgc_->framePool.Close(); } catch (const winrt::hresult_error&) {}
        wgc_->session = nullptr; wgc_->framePool = nullptr; wgc_->device = nullptr;
        ResetGraphicsResources();
        CreateDevice(selectedAdapter_.Get());
        if (selectedOutput_) DetectOutputColorSpace(selectedOutput_.Get());
        else DetectOutputColorSpaceForMonitor(MonitorFromWindow(reinterpret_cast<HWND>(config_.windowHandle), MONITOR_DEFAULTTONEAREST));
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        ThrowIfFailed(device_.As(&dxgiDevice), "Recovery DXGI device");
        winrt::com_ptr<IInspectable> inspectable;
        ThrowIfFailed(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.put()), "Recovery WGC device");
        wgc_->device = inspectable.as<direct3d11::IDirect3DDevice>();
        validateSource();
        wgc_->size = wgc_->item.Size();
        if (wgc_->size.Width <= 0 || wgc_->size.Height <= 0) throw std::runtime_error("Recovery source has no capturable area");
        wgc_->framePool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(wgc_->device,
            outputHdrActive_ && config_.hdrToSdr ? directx::DirectXPixelFormat::R16G16B16A16Float :
                directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, wgc_->size);
        wgc_->session = wgc_->framePool.CreateCaptureSession(wgc_->item);
        ConfigureWindowsGraphicsCaptureBorder(wgc_->session, config_.wgcBorderRequired);
        wgc_->session.StartCapture();
        validateSource();
        sourceState_ = CaptureSourceState::Active;
    } catch (...) {
        const bool closed = sourceState_ == CaptureSourceState::Closed;
        Stop(); // Failed reconstruction is terminal; explicit Start is required.
        if (closed) sourceState_ = CaptureSourceState::Closed;
        throw;
    }
}

std::optional<CapturedFrame> DesktopCapturer::TryCaptureFrame(std::chrono::milliseconds timeout)
{
    if (wgc_) WindowsCaptureDispatcher::Pump();
    if (config_.ownedNv12 && selectedOutput_) ValidateSelectedDisplay();
    if (config_.ownedNv12 && device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (FAILED(reason)) throw CaptureDeviceLostError(reason);
    }
    if (wgc_ && config_.ownedNv12) {
        bool closed = sourceState_ == CaptureSourceState::Closed || wgc_->closed->load();
        if (config_.sourceType == CaptureSourceType::Window) {
            const auto window = reinterpret_cast<HWND>(config_.windowHandle);
            DWORD process = 0;
            const DWORD thread = GetWindowThreadProcessId(window, &process);
            closed |= !thread || process != wgc_->sourceProcess || thread != wgc_->sourceThread;
            if (!closed && IsIconic(window)) {
                sourceState_ = CaptureSourceState::Minimized;
                // Return queued frames; never republish the pre-minimize image.
                for (int i = 0; i < 2; ++i) {
                    try {
                        auto frame = wgc_->framePool.TryGetNextFrame();
                        if (!frame) break;
                        frame.Close();
                    } catch (const winrt::hresult_error& error) { ThrowIfFailed(error.code(), "Minimized capture drain"); throw; }
                }
                if (timeout.count() > 0) std::this_thread::sleep_for(std::min(timeout, std::chrono::milliseconds(10)));
                return std::nullopt;
            }
        }
        if (closed || sourceState_ == CaptureSourceState::Closed) {
            sourceState_ = CaptureSourceState::Closed;
            throw std::runtime_error("Selected capture source closed");
        }
        sourceState_ = CaptureSourceState::Active;
    }
    if (wgc_) {
        try {
            RefreshCaptureColor();
            return TryCaptureWindowsGraphicsFrame(timeout);
        }
        catch (const winrt::hresult_error& error) { ThrowIfFailed(error.code(), "WGC acquisition"); throw; }
    }

    if (!duplication_) {
        throw std::logic_error("DesktopCapturer::Start must be called before capturing frames");
    }

    RefreshCaptureColor();
    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    Microsoft::WRL::ComPtr<IDXGIResource> desktopResource;
    const HRESULT acquireResult = duplication_->AcquireNextFrame(
        static_cast<UINT>(timeout.count()),
        &frameInfo,
        &desktopResource);

    if (acquireResult == DXGI_ERROR_WAIT_TIMEOUT) {
        return std::nullopt;
    }

    if (acquireResult == DXGI_ERROR_ACCESS_LOST) {
        if (config_.ownedNv12) throw CaptureDeviceLostError(acquireResult);
        Stop();
        throw std::runtime_error("Display duplication access was lost. Restart capture after display changes.");
    }

    ThrowIfFailed(acquireResult, "IDXGIOutputDuplication::AcquireNextFrame");

    struct ReleaseFrameOnExit {
        IDXGIOutputDuplication* duplication = nullptr;
        ~ReleaseFrameOnExit()
        {
            if (duplication != nullptr) {
                duplication->ReleaseFrame();
            }
        }
    } releaseFrame{duplication_.Get()};

    Microsoft::WRL::ComPtr<ID3D11Texture2D> desktopTexture;
    ThrowIfFailed(desktopResource.As(&desktopTexture), "IDXGIResource::QueryInterface(ID3D11Texture2D)");

    D3D11_TEXTURE2D_DESC sourceDesc{};
    desktopTexture->GetDesc(&sourceDesc);

    if (!cursor_) cursor_ = std::make_unique<DxgiCursor>();
    cursor_->Update(duplication_.Get(), frameInfo);

    return ReadTextureFrame(desktopTexture.Get(), sourceDesc, frameInfo.LastPresentTime.QuadPart);
}

void DesktopCapturer::CreateDevice(IDXGIAdapter* adapter)
{
    static constexpr D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };

    D3D_FEATURE_LEVEL selectedFeatureLevel{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

#if defined(_DEBUG)
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    HRESULT result = D3D11CreateDevice(
        adapter,
        adapter == nullptr ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        featureLevels,
        ARRAYSIZE(featureLevels),
        D3D11_SDK_VERSION,
        &device_,
        &selectedFeatureLevel,
        &context_);

#if defined(_DEBUG)
    if (result == DXGI_ERROR_SDK_COMPONENT_MISSING) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        result = D3D11CreateDevice(
            adapter,
            adapter == nullptr ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            flags,
            featureLevels,
            ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION,
            &device_,
            &selectedFeatureLevel,
            &context_);
    }
#endif

    ThrowIfFailed(result, "D3D11CreateDevice");
    if (config_.ownedNv12) {
        Microsoft::WRL::ComPtr<ID3D10Multithread> protection;
        ThrowIfFailed(device_.As(&protection), "Capture device protection");
        protection->SetMultithreadProtected(TRUE);
    }
}

void DesktopCapturer::SelectDisplay(int displayIndex)
{
    if (selectedOutput_) return;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    ThrowIfFailed(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    int currentDisplay = 0;
    for (UINT adapterIndex = 0;; ++adapterIndex) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        const auto adapterResult = factory->EnumAdapters1(adapterIndex, &adapter);
        if (adapterResult == DXGI_ERROR_NOT_FOUND) break;
        ThrowIfFailed(adapterResult, "Enumerate capture adapter");
        for (UINT outputIndex = 0;; ++outputIndex) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            const auto outputResult = adapter->EnumOutputs(outputIndex, &output);
            if (outputResult == DXGI_ERROR_NOT_FOUND) break;
            ThrowIfFailed(outputResult, "Enumerate capture output");
            if (currentDisplay++ != displayIndex) continue;
            ThrowIfFailed(output->GetDesc(&selectedDisplay_), "Selected display description");
            if (!selectedDisplay_.AttachedToDesktop || !selectedDisplay_.Monitor)
                throw std::runtime_error("Selected display is not attached");
            selectedAdapter_ = adapter; selectedOutput_ = output;
            return;
        }
    }
    throw std::out_of_range("Display index was not found");
}

void DesktopCapturer::ValidateSelectedDisplay()
{
    DXGI_OUTPUT_DESC current{};
    if (!selectedOutput_ || FAILED(selectedOutput_->GetDesc(&current)) ||
        !current.AttachedToDesktop || current.Monitor != selectedDisplay_.Monitor ||
        std::wstring(current.DeviceName) != selectedDisplay_.DeviceName) {
        sourceState_ = CaptureSourceState::Closed;
        throw std::runtime_error("Selected display is no longer available");
    }
    // Desktop Duplication exposes an unrotated surface. Do not silently send a
    // sideways image or incorrect control coordinates until rotation is supported.
    if (config_.backend == CaptureBackend::DesktopDuplication &&
        current.Rotation != DXGI_MODE_ROTATION_IDENTITY && current.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
        throw std::runtime_error("Rotated display requires Windows Graphics Capture");
}

void DesktopCapturer::CreateDuplicationForDisplay(int displayIndex)
{
    SelectDisplay(displayIndex);
    CreateSelectedDuplication();
}

void DesktopCapturer::CreateSelectedDuplication()
{
    ValidateSelectedDisplay();
    DXGI_OUTPUT_DESC description{};
    ThrowIfFailed(selectedOutput_->GetDesc(&description), "Duplication display description");
    if (description.Rotation != DXGI_MODE_ROTATION_IDENTITY && description.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
        throw std::runtime_error("Rotated display requires Windows Graphics Capture");
    CreateDevice(selectedAdapter_.Get());
    DetectOutputColorSpace(selectedOutput_.Get());
    Microsoft::WRL::ComPtr<IDXGIOutput5> output5;
    if (SUCCEEDED(selectedOutput_.As(&output5))) {
        if (outputHdrActive_) {
            constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM,
                DXGI_FORMAT_B8G8R8A8_UNORM}; // DXGI requires the common desktop format in the list.
            const auto result = output5->DuplicateOutput1(device_.Get(), 0, ARRAYSIZE(formats), formats, &duplication_);
            if (SUCCEEDED(result)) {
                DXGI_OUTDUPL_DESC actual{}; duplication_->GetDesc(&actual);
                if (config_.ownedNv12 && actual.ModeDesc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
                    actual.ModeDesc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) {
                    duplication_.Reset();
                    throw CaptureBackendError(DXGI_ERROR_UNSUPPORTED, "HDR duplication did not preserve a native HDR format");
                }
                return;
            }
            if (config_.ownedNv12) ThrowIfFailed(result, "HDR display duplication");
        }
        constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        if (SUCCEEDED(output5->DuplicateOutput1(device_.Get(), 0, ARRAYSIZE(formats), formats, &duplication_))) return;
    }
    if (outputHdrActive_ && config_.ownedNv12)
        throw std::runtime_error("HDR display duplication requires native HDR format support");
    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    ThrowIfFailed(selectedOutput_.As(&output1), "Duplication interface");
    ThrowIfFailed(output1->DuplicateOutput(device_.Get(), &duplication_), "IDXGIOutput1::DuplicateOutput");
}

void DesktopCapturer::InitializeWinRt()
{
    // WGC may leave a background callback running after session/pool Close and
    // RoUninitialize. Our repeat proof caught execution in unloaded
    // GraphicsCapture.dll during D3D device destruction (see CHECKPOINT-A.md).
    // Pin only the system module once per process; session/device resources and
    // COM initialization are still released normally. No timing-based sleeps.
    static const bool modulePinned = [] {
        HMODULE module = LoadLibraryExW(L"GraphicsCapture.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), "Load system GraphicsCapture.dll");
        HMODULE pinned = nullptr;
        const BOOL ok = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(module), &pinned);
        const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        FreeLibrary(module); // Balance LoadLibraryEx; the OS pin lasts to exit.
        ThrowIfFailed(HRESULT_FROM_WIN32(error), "Pin system GraphicsCapture.dll");
        return true;
    }();
    static_cast<void>(modulePinned);
    const HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    if (SUCCEEDED(result)) {
        winrtInitialized_ = true;
        dispatcher_ = std::make_unique<WindowsCaptureDispatcher>();
        return;
    }
    if (result == RPC_E_CHANGED_MODE) {
        dispatcher_ = std::make_unique<WindowsCaptureDispatcher>();
        return;
    }

    ThrowIfFailed(result, "RoInitialize");
}

void DesktopCapturer::CreateWindowsGraphicsCaptureForDisplay(int displayIndex)
{
    SelectDisplay(displayIndex);
    ValidateSelectedDisplay();
    InitializeWinRt();
    const auto outputDesc = selectedDisplay_;
    CreateDevice(selectedAdapter_.Get());
    DetectOutputColorSpace(selectedOutput_.Get());
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    ThrowIfFailed(device_.As(&dxgiDevice), "ID3D11Device::QueryInterface(IDXGIDevice)");

    winrt::com_ptr<IInspectable> inspectableDevice;
    ThrowIfFailed(
        CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectableDevice.put()),
        "CreateDirect3D11DeviceFromDXGIDevice");

    const auto d3dDevice = inspectableDevice.as<direct3d11::IDirect3DDevice>();
    auto itemFactory = winrt::get_activation_factory<capture::GraphicsCaptureItem>();
    const auto itemInterop = itemFactory.as<IGraphicsCaptureItemInterop>();

    capture::GraphicsCaptureItem item{nullptr};
    ThrowIfFailed(
        itemInterop->CreateForMonitor(
            outputDesc.Monitor,
            winrt::guid_of<capture::IGraphicsCaptureItem>(),
            winrt::put_abi(item)),
        "IGraphicsCaptureItemInterop::CreateForMonitor");

    const graphics::SizeInt32 captureSize = item.Size();
    const directx::DirectXPixelFormat pixelFormat =
        outputHdrActive_ && config_.hdrToSdr
        ? directx::DirectXPixelFormat::R16G16B16A16Float
        : directx::DirectXPixelFormat::B8G8R8A8UIntNormalized;

    auto state = std::make_unique<WindowsGraphicsCaptureState>();
    state->item = item;
    state->WatchClosure();
    state->device = d3dDevice;
    state->size = captureSize;
    state->framePool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
        d3dDevice,
        pixelFormat,
        2,
        captureSize);
    state->session = state->framePool.CreateCaptureSession(item);
    ConfigureWindowsGraphicsCaptureBorder(state->session, config_.wgcBorderRequired);
    state->session.StartCapture();
    wgc_ = std::move(state);
    sourceState_ = CaptureSourceState::Active;
}

void DesktopCapturer::CreateWindowsGraphicsCaptureForWindow(uint64_t windowHandle)
{
    InitializeWinRt();

    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(windowHandle));
    if (hwnd == nullptr || IsWindow(hwnd) == 0) {
        throw std::invalid_argument("Window capture source is no longer available");
    }

    CreateDevice(nullptr);
    DetectOutputColorSpaceForMonitor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    ThrowIfFailed(device_.As(&dxgiDevice), "ID3D11Device::QueryInterface(IDXGIDevice)");

    winrt::com_ptr<IInspectable> inspectableDevice;
    ThrowIfFailed(
        CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectableDevice.put()),
        "CreateDirect3D11DeviceFromDXGIDevice");

    const auto d3dDevice = inspectableDevice.as<direct3d11::IDirect3DDevice>();
    auto itemFactory = winrt::get_activation_factory<capture::GraphicsCaptureItem>();
    const auto itemInterop = itemFactory.as<IGraphicsCaptureItemInterop>();

    capture::GraphicsCaptureItem item{nullptr};
    ThrowIfFailed(
        itemInterop->CreateForWindow(
            hwnd,
            winrt::guid_of<capture::IGraphicsCaptureItem>(),
            winrt::put_abi(item)),
        "IGraphicsCaptureItemInterop::CreateForWindow");

    const graphics::SizeInt32 captureSize = item.Size();
    if (captureSize.Width <= 0 || captureSize.Height <= 0) {
        throw std::runtime_error("Window capture source has no capturable area");
    }

    auto state = std::make_unique<WindowsGraphicsCaptureState>();
    state->item = item;
    state->sourceThread = GetWindowThreadProcessId(hwnd, &state->sourceProcess);
    state->WatchClosure();
    state->device = d3dDevice;
    state->size = captureSize;
    state->framePool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
        d3dDevice,
        outputHdrActive_ && config_.hdrToSdr
            ? directx::DirectXPixelFormat::R16G16B16A16Float
            : directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
        2,
        captureSize);
    state->session = state->framePool.CreateCaptureSession(item);
    ConfigureWindowsGraphicsCaptureBorder(state->session, config_.wgcBorderRequired);
    state->session.StartCapture();
    wgc_ = std::move(state);
    sourceState_ = CaptureSourceState::Active;
}

void DesktopCapturer::DetectOutputColorSpaceForMonitor(HMONITOR monitor)
{
    // Keep the previous conversion through transient topology changes, and
    // throttle retries even if the new monitor cannot yet be enumerated.
    colorMonitor_ = monitor;
    colorFactory_.Reset();
    nextColorCheck_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (monitor == nullptr) {
        return;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return;
    }

    for (UINT adapterIndex = 0;; ++adapterIndex) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        HRESULT adapterResult = factory->EnumAdapters1(adapterIndex, &adapter);
        if (adapterResult == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (FAILED(adapterResult)) break;

        for (UINT outputIndex = 0;; ++outputIndex) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            HRESULT outputResult = adapter->EnumOutputs(outputIndex, &output);
            if (outputResult == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (FAILED(outputResult)) break;

            DXGI_OUTPUT_DESC outputDesc{};
            if (FAILED(output->GetDesc(&outputDesc))) {
                continue;
            }
            if (outputDesc.Monitor == monitor) {
                DetectOutputColorSpace(output.Get());
                return;
            }
        }
    }
}

void DesktopCapturer::DetectOutputColorSpace(IDXGIOutput* output)
{
    Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
    if (output == nullptr || FAILED(output->QueryInterface(IID_PPV_ARGS(&output6)))) {
        return;
    }

    DXGI_OUTPUT_DESC1 outputDesc{};
    if (FAILED(output6->GetDesc1(&outputDesc))) {
        return;
    }

    outputColorSpace_ = outputDesc.ColorSpace;
    outputHdrActive_ = IsHdrColorSpace(outputDesc.ColorSpace);
    colorMonitor_ = outputDesc.Monitor;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    colorFactory_.Reset();
    if (SUCCEEDED(output->GetParent(IID_PPV_ARGS(&adapter))))
        adapter->GetParent(IID_PPV_ARGS(&colorFactory_));
    whiteLevel_ = outputHdrActive_ && config_.hdrToSdr
        ? FindWhiteLevel(outputDesc.DeviceName) : DISPLAYCONFIG_SDR_WHITE_LEVEL{};
    nextColorCheck_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
}

void DesktopCapturer::RefreshCaptureColor()
{
    if (!config_.hdrToSdr) return;
    const auto now = std::chrono::steady_clock::now();
    const HMONITOR monitor = config_.sourceType == CaptureSourceType::Window
        ? MonitorFromWindow(reinterpret_cast<HWND>(config_.windowHandle), MONITOR_DEFAULTTONEAREST)
        : selectedDisplay_.Monitor;
    if (monitor == colorMonitor_ && now < nextColorCheck_) return;
    nextColorCheck_ = now + std::chrono::seconds(1);

    // Refresh metadata only. Never retarget the pinned capture item or output.
    if (monitor != colorMonitor_ || !colorFactory_ || !colorFactory_->IsCurrent()) {
        const bool wasHdr = outputHdrActive_;
        DetectOutputColorSpaceForMonitor(monitor);
        if (wgc_ && wasHdr != outputHdrActive_) {
            wgc_->framePool.Recreate(wgc_->device, outputHdrActive_
                ? directx::DirectXPixelFormat::R16G16B16A16Float
                : directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, wgc_->size);
        }
    } else if (outputHdrActive_) {
        // The SDR brightness slider can change without invalidating DXGI.
        auto level = whiteLevel_;
        if (level.header.size && DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS && level.SDRWhiteLevel) {
            whiteLevel_ = level;
        } else {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(monitor, &info)) {
                level = FindWhiteLevel(info.szDevice);
                if (level.SDRWhiteLevel) whiteLevel_ = level;
            }
        }
    }
}

void DesktopCapturer::EnsureSourceTexture(const D3D11_TEXTURE2D_DESC& sourceDesc)
{
    if (sourceTexture_ &&
        sourceTextureDesc_.Width == sourceDesc.Width &&
        sourceTextureDesc_.Height == sourceDesc.Height &&
        sourceTextureDesc_.Format == sourceDesc.Format) {
        return;
    }

    sourceView_.Reset();
    sourceTexture_.Reset();

    sourceTextureDesc_ = sourceDesc;
    sourceTextureDesc_.Usage = D3D11_USAGE_DEFAULT;
    sourceTextureDesc_.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sourceTextureDesc_.CPUAccessFlags = 0;
    sourceTextureDesc_.MiscFlags = 0;
    sourceTextureDesc_.MipLevels = 1;
    sourceTextureDesc_.ArraySize = 1;
    sourceTextureDesc_.SampleDesc.Count = 1;
    sourceTextureDesc_.SampleDesc.Quality = 0;

    ThrowIfFailed(device_->CreateTexture2D(&sourceTextureDesc_, nullptr, &sourceTexture_), "ID3D11Device::CreateTexture2D(source)");

    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = sourceTextureDesc_.Format;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    viewDesc.Texture2D.MipLevels = 1;
    ThrowIfFailed(device_->CreateShaderResourceView(sourceTexture_.Get(), &viewDesc, &sourceView_), "ID3D11Device::CreateShaderResourceView");
}

void DesktopCapturer::EnsureScalePipeline()
{
    if (scaleVertexShader_ && scalePixelShader_ && scaleSampler_ && scaleConstants_) {
        return;
    }

    static constexpr const char* shaderSource = R"(
struct VertexOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VertexOut vs_main(uint vertexId : SV_VertexID)
{
    float2 positions[3] = {
        float2(-1.0, -1.0),
        float2(-1.0,  3.0),
        float2( 3.0, -1.0)
    };

    float2 uvs[3] = {
        float2(0.0, 1.0),
        float2(0.0, -1.0),
        float2(2.0, 1.0)
    };

    VertexOut output;
    output.position = float4(positions[vertexId], 0.0, 1.0);
    output.uv = uvs[vertexId];
    return output;
}

Texture2D desktopTexture : register(t0);
SamplerState linearSampler : register(s0);

cbuffer ColorConversion : register(b0)
{
    uint colorConversionMode;
    float hdrSdrWhiteNits;
    float hdrSdrBgraExposure;
    float sharpResize;
    float sourceWidth;
    float sourceHeight;
    float outputWidth;
    float outputHeight;
    float resizeSharpness;
    uint studioPq;
    float padding1;
    float padding2;
};

float3 LinearToSrgb(float3 linearRgb)
{
    linearRgb = max(linearRgb, 0.0);
    float3 low = linearRgb * 12.92;
    float3 high = 1.055 * pow(linearRgb, 1.0 / 2.4) - 0.055;
    return float3(
        linearRgb.r <= 0.0031308 ? low.r : high.r,
        linearRgb.g <= 0.0031308 ? low.g : high.g,
        linearRgb.b <= 0.0031308 ? low.b : high.b);
}

float3 SrgbToLinear(float3 srgb)
{
    srgb = saturate(srgb);
    float3 low = srgb / 12.92;
    float3 high = pow((srgb + 0.055) / 1.055, 2.4);
    return float3(
        srgb.r <= 0.04045 ? low.r : high.r,
        srgb.g <= 0.04045 ? low.g : high.g,
        srgb.b <= 0.04045 ? low.b : high.b);
}

float3 HdrToSdr(float3 relativeRgb)
{
    // Preserve SDR through code 249. Ease the peak towards white with a
    // continuous slope and one gain for all channels, so bright colors retain
    // their hue. No frame-dependent exposure changes on scene cuts.
    const float knee = 0.95;
    float peak = max(relativeRgb.r, max(relativeRgb.g, relativeRgb.b));
    if (peak > knee) {
        float mapped = 1.0 - (1.0 - knee) * rsqrt(1.0 + 2.0 * (peak - knee) / (1.0 - knee));
        relativeRgb *= mapped / peak;
    }
    return LinearToSrgb(relativeRgb);
}

float3 PqToNits(float3 pq)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;

    float3 p = pow(saturate(pq), 1.0 / m2);
    float3 numerator = max(p - c1, 0.0);
    float3 denominator = max(c2 - c3 * p, 0.000001);
    return 10000.0 * pow(numerator / denominator, 1.0 / m1);
}

float3 Rec2020ToRec709(float3 rec2020)
{
    return float3(
         1.6605 * rec2020.r - 0.5876 * rec2020.g - 0.0728 * rec2020.b,
        -0.1246 * rec2020.r + 1.1329 * rec2020.g - 0.0083 * rec2020.b,
        -0.0182 * rec2020.r - 0.1006 * rec2020.g + 1.1187 * rec2020.b);
}

float3 PqP2020ToSdr(float3 pqRec2020)
{
    if (studioPq != 0) pqRec2020 = (pqRec2020 * 1023.0 - 64.0) / 876.0;
    float3 nits2020 = PqToNits(pqRec2020);
    float3 nits709 = Rec2020ToRec709(nits2020);
    return HdrToSdr(nits709 / hdrSdrWhiteNits);
}

float3 HdrDesktopBgraToSdr(float3 sdrRgb)
{
    float exposure = max(hdrSdrBgraExposure, 0.01);
    float3 linearRgb = SrgbToLinear(sdrRgb);
    return LinearToSrgb(saturate(linearRgb * exposure));
}

float CatmullRomWeight(float x)
{
    x = abs(x);
    float a = lerp(-0.5, -0.9, saturate(resizeSharpness));
    if (x <= 1.0) {
        return ((a + 2.0) * x * x * x) - ((a + 3.0) * x * x) + 1.0;
    }
    if (x < 2.0) {
        return (a * x * x * x) - (5.0 * a * x * x) + (8.0 * a * x) - (4.0 * a);
    }
    return 0.0;
}

float4 SampleSharpResize(float2 uv)
{
    float2 sourceSize = max(float2(sourceWidth, sourceHeight), float2(1.0, 1.0));
    float2 sourcePosition = uv * sourceSize - 0.5;
    float2 basePosition = floor(sourcePosition);
    float2 fraction = sourcePosition - basePosition;
    int2 maxCoord = int2(sourceSize) - int2(1, 1);

    float4 color = 0.0;
    float totalWeight = 0.0;
    [unroll]
    for (int y = -1; y <= 2; ++y) {
        const float weightY = CatmullRomWeight(float(y) - fraction.y);
        [unroll]
        for (int x = -1; x <= 2; ++x) {
            const float weightX = CatmullRomWeight(float(x) - fraction.x);
            const float weight = weightX * weightY;
            const int2 coord = clamp(int2(basePosition) + int2(x, y), int2(0, 0), maxCoord);
            color += desktopTexture.Load(int3(coord, 0)) * weight;
            totalWeight += weight;
        }
    }

    return color / max(totalWeight, 0.000001);
}

float4 ps_main(VertexOut input) : SV_Target
{
    float4 color = sharpResize > 0.5
        ? SampleSharpResize(input.uv)
        : desktopTexture.Sample(linearSampler, input.uv);
    if (colorConversionMode == 1 || colorConversionMode == 3) {
        color.rgb = HdrToSdr(color.rgb * (80.0 / hdrSdrWhiteNits));
    } else if (colorConversionMode == 2) {
        color.rgb = LinearToSrgb(color.rgb);
    } else if (colorConversionMode == 4) {
        color.rgb = PqP2020ToSdr(color.rgb);
    } else if (colorConversionMode == 5) {
        color.rgb = HdrDesktopBgraToSdr(color.rgb);
    }
    return saturate(color);
}
)";

    const auto vertexShader = CompileShader(shaderSource, "vs_main", "vs_4_0");
    const auto pixelShader = CompileShader(shaderSource, "ps_main", "ps_4_0");

    ThrowIfFailed(
        device_->CreateVertexShader(vertexShader->GetBufferPointer(), vertexShader->GetBufferSize(), nullptr, &scaleVertexShader_),
        "ID3D11Device::CreateVertexShader");
    ThrowIfFailed(
        device_->CreatePixelShader(pixelShader->GetBufferPointer(), pixelShader->GetBufferSize(), nullptr, &scalePixelShader_),
        "ID3D11Device::CreatePixelShader");

    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDesc.MinLOD = 0.0f;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(device_->CreateSamplerState(&samplerDesc, &scaleSampler_), "ID3D11Device::CreateSamplerState");

    D3D11_BUFFER_DESC constantDesc{};
    constantDesc.ByteWidth = sizeof(ScaleConstants);
    constantDesc.Usage = D3D11_USAGE_DEFAULT;
    constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ThrowIfFailed(device_->CreateBuffer(&constantDesc, nullptr, &scaleConstants_), "ID3D11Device::CreateBuffer(scale constants)");
}

void DesktopCapturer::EnsureScaledTexture(const D3D11_TEXTURE2D_DESC& sourceDesc, int width, int height)
{
    if (scaledTexture_ &&
        scaledDesc_.Width == static_cast<UINT>(width) &&
        scaledDesc_.Height == static_cast<UINT>(height) &&
        scaledDesc_.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        return;
    }

    scaledTarget_.Reset();
    scaledTexture_.Reset();

    scaledDesc_ = sourceDesc;
    scaledDesc_.Width = static_cast<UINT>(width);
    scaledDesc_.Height = static_cast<UINT>(height);
    scaledDesc_.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scaledDesc_.Usage = D3D11_USAGE_DEFAULT;
    scaledDesc_.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    scaledDesc_.CPUAccessFlags = 0;
    scaledDesc_.MiscFlags = 0;
    scaledDesc_.MipLevels = 1;
    scaledDesc_.ArraySize = 1;
    scaledDesc_.SampleDesc.Count = 1;
    scaledDesc_.SampleDesc.Quality = 0;

    ThrowIfFailed(device_->CreateTexture2D(&scaledDesc_, nullptr, &scaledTexture_), "ID3D11Device::CreateTexture2D(scaled)");

    D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
    targetDesc.Format = scaledDesc_.Format;
    targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ThrowIfFailed(device_->CreateRenderTargetView(scaledTexture_.Get(), &targetDesc, &scaledTarget_), "ID3D11Device::CreateRenderTargetView");
}

void DesktopCapturer::EnsureStagingTexture(const D3D11_TEXTURE2D_DESC& outputDesc)
{
    if (stagingTexture_ &&
        stagingDesc_.Width == outputDesc.Width &&
        stagingDesc_.Height == outputDesc.Height &&
        stagingDesc_.Format == outputDesc.Format) {
        return;
    }

    stagingDesc_ = outputDesc;
    stagingDesc_.Usage = D3D11_USAGE_STAGING;
    stagingDesc_.BindFlags = 0;
    stagingDesc_.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc_.MiscFlags = 0;
    stagingDesc_.MipLevels = 1;
    stagingDesc_.ArraySize = 1;
    stagingDesc_.SampleDesc.Count = 1;
    stagingDesc_.SampleDesc.Quality = 0;

    ThrowIfFailed(device_->CreateTexture2D(&stagingDesc_, nullptr, &stagingTexture_), "ID3D11Device::CreateTexture2D");
}

void DesktopCapturer::EnsureNv12Pipeline()
{
    if (nv12VertexShader_ && nv12LumaPixelShader_ && nv12ChromaPixelShader_) {
        return;
    }

    static constexpr const char* shaderSource = R"(
struct VertexOut
{
    float4 position : SV_Position;
};

VertexOut vs_main(uint vertexId : SV_VertexID)
{
    float2 positions[3] = {
        float2(-1.0, -1.0),
        float2(-1.0,  3.0),
        float2( 3.0, -1.0)
    };

    VertexOut output;
    output.position = float4(positions[vertexId], 0.0, 1.0);
    return output;
}

Texture2D<float4> bgraTexture : register(t0);

float Bt709LimitedLuma(float3 rgb)
{
    return saturate((16.0 / 255.0) + dot(rgb, float3(47.0, 157.0, 16.0)) / 256.0);
}

float2 Bt709LimitedChroma(float3 rgb)
{
    // Keep both chroma rows zero-sum so equal RGB maps to exactly neutral UV.
    float u = (128.0 / 255.0) + dot(rgb, float3(-26.0, -86.0, 112.0)) / 256.0;
    float v = (128.0 / 255.0) + dot(rgb, float3(112.0, -102.0, -10.0)) / 256.0;
    return saturate(float2(u, v));
}

float4 ps_luma(VertexOut input) : SV_Target
{
    int2 pixel = int2(input.position.xy);
    float3 rgb = bgraTexture.Load(int3(pixel, 0)).rgb;
    return float4(Bt709LimitedLuma(rgb), 0.0, 0.0, 1.0);
}

float4 ps_chroma(VertexOut input) : SV_Target
{
    int2 pixel = int2(input.position.xy) * 2;
    float3 rgb =
        bgraTexture.Load(int3(pixel + int2(0, 0), 0)).rgb +
        bgraTexture.Load(int3(pixel + int2(1, 0), 0)).rgb +
        bgraTexture.Load(int3(pixel + int2(0, 1), 0)).rgb +
        bgraTexture.Load(int3(pixel + int2(1, 1), 0)).rgb;
    rgb *= 0.25;
    return float4(Bt709LimitedChroma(rgb), 0.0, 1.0);
}
)";

    const auto vertexShader = CompileShader(shaderSource, "vs_main", "vs_4_0");
    const auto lumaShader = CompileShader(shaderSource, "ps_luma", "ps_4_0");
    const auto chromaShader = CompileShader(shaderSource, "ps_chroma", "ps_4_0");

    ThrowIfFailed(
        device_->CreateVertexShader(vertexShader->GetBufferPointer(), vertexShader->GetBufferSize(), nullptr, &nv12VertexShader_),
        "ID3D11Device::CreateVertexShader(NV12)");
    ThrowIfFailed(
        device_->CreatePixelShader(lumaShader->GetBufferPointer(), lumaShader->GetBufferSize(), nullptr, &nv12LumaPixelShader_),
        "ID3D11Device::CreatePixelShader(NV12 luma)");
    ThrowIfFailed(
        device_->CreatePixelShader(chromaShader->GetBufferPointer(), chromaShader->GetBufferSize(), nullptr, &nv12ChromaPixelShader_),
        "ID3D11Device::CreatePixelShader(NV12 chroma)");
}

void DesktopCapturer::EnsureNv12InputTexture(const D3D11_TEXTURE2D_DESC& bgraDesc)
{
    if (nv12InputTexture_ &&
        nv12InputDesc_.Width == bgraDesc.Width &&
        nv12InputDesc_.Height == bgraDesc.Height &&
        nv12InputDesc_.Format == bgraDesc.Format) {
        return;
    }

    nv12InputView_.Reset();
    nv12InputTexture_.Reset();

    nv12InputDesc_ = bgraDesc;
    nv12InputDesc_.Usage = D3D11_USAGE_DEFAULT;
    nv12InputDesc_.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    nv12InputDesc_.CPUAccessFlags = 0;
    nv12InputDesc_.MiscFlags = 0;
    nv12InputDesc_.MipLevels = 1;
    nv12InputDesc_.ArraySize = 1;
    nv12InputDesc_.SampleDesc.Count = 1;
    nv12InputDesc_.SampleDesc.Quality = 0;

    ThrowIfFailed(
        device_->CreateTexture2D(&nv12InputDesc_, nullptr, &nv12InputTexture_),
        "ID3D11Device::CreateTexture2D(NV12 input)");

    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = nv12InputDesc_.Format;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    viewDesc.Texture2D.MipLevels = 1;
    ThrowIfFailed(
        device_->CreateShaderResourceView(nv12InputTexture_.Get(), &viewDesc, &nv12InputView_),
        "ID3D11Device::CreateShaderResourceView(NV12 input)");
}

void DesktopCapturer::EnsureNv12Textures(int width, int height)
{
    if (width <= 0 || height <= 0 || (width % 2) != 0 || (height % 2) != 0) {
        throw std::runtime_error("GPU NV12 conversion requires positive even output dimensions");
    }

    if (!nv12Textures_.empty() &&
        nv12TextureDesc_.Width == static_cast<UINT>(width) &&
        nv12TextureDesc_.Height == static_cast<UINT>(height) &&
        nv12TextureDesc_.Format == DXGI_FORMAT_NV12) {
        return;
    }

    nv12Textures_.clear();
    nv12StagingTexture_.Reset();
    nv12TextureCursor_ = 0;

    nv12TextureDesc_ = {};
    nv12TextureDesc_.Width = static_cast<UINT>(width);
    nv12TextureDesc_.Height = static_cast<UINT>(height);
    nv12TextureDesc_.MipLevels = 1;
    nv12TextureDesc_.ArraySize = 1;
    nv12TextureDesc_.Format = DXGI_FORMAT_NV12;
    nv12TextureDesc_.SampleDesc.Count = 1;
    nv12TextureDesc_.Usage = D3D11_USAGE_DEFAULT;
    nv12TextureDesc_.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    D3D11_RENDER_TARGET_VIEW_DESC lumaTargetDesc{};
    lumaTargetDesc.Format = DXGI_FORMAT_R8_UNORM;
    lumaTargetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

    D3D11_RENDER_TARGET_VIEW_DESC chromaTargetDesc{};
    chromaTargetDesc.Format = DXGI_FORMAT_R8G8_UNORM;
    chromaTargetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

    const size_t texturePoolSize = config_.ownedNv12 ? 1 : 48;
    nv12Textures_.resize(texturePoolSize);
    for (auto& textureSet : nv12Textures_) {
        ThrowIfFailed(
            device_->CreateTexture2D(&nv12TextureDesc_, nullptr, &textureSet.texture),
            "ID3D11Device::CreateTexture2D(NV12)");
        ThrowIfFailed(
            device_->CreateRenderTargetView(textureSet.texture.Get(), &lumaTargetDesc, &textureSet.lumaTarget),
            "ID3D11Device::CreateRenderTargetView(NV12 luma plane)");
        ThrowIfFailed(
            device_->CreateRenderTargetView(textureSet.texture.Get(), &chromaTargetDesc, &textureSet.chromaTarget),
            "ID3D11Device::CreateRenderTargetView(NV12 chroma plane)");
    }

    nv12StagingDesc_ = nv12TextureDesc_;
    nv12StagingDesc_.Usage = D3D11_USAGE_STAGING;
    nv12StagingDesc_.BindFlags = 0;
    nv12StagingDesc_.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ThrowIfFailed(
        device_->CreateTexture2D(&nv12StagingDesc_, nullptr, &nv12StagingTexture_),
        "ID3D11Device::CreateTexture2D(NV12 staging)");
}

Microsoft::WRL::ComPtr<ID3D11Query> DesktopCapturer::GenerateNv12Frame(
    ID3D11Texture2D* bgraTexture, const D3D11_TEXTURE2D_DESC& bgraDesc, CapturedFrame& frame)
{
    if (!config_.includeNv12) {
        return {};
    }

    const int width = static_cast<int>(bgraDesc.Width);
    const int height = static_cast<int>(bgraDesc.Height);
    EnsureNv12Pipeline();
    EnsureNv12InputTexture(bgraDesc);
    EnsureNv12Textures(width, height);

    if (nv12Textures_.empty()) {
        throw std::runtime_error("GPU NV12 texture pool is not available");
    }
    auto& textureSet = nv12Textures_[nv12TextureCursor_];
    nv12TextureCursor_ = (nv12TextureCursor_ + 1) % nv12Textures_.size();

    context_->CopyResource(nv12InputTexture_.Get(), bgraTexture);

    D3D11_VIEWPORT lumaViewport{};
    lumaViewport.Width = static_cast<float>(width);
    lumaViewport.Height = static_cast<float>(height);
    lumaViewport.MinDepth = 0.0f;
    lumaViewport.MaxDepth = 1.0f;

    D3D11_VIEWPORT chromaViewport{};
    chromaViewport.Width = static_cast<float>(width / 2);
    chromaViewport.Height = static_cast<float>(height / 2);
    chromaViewport.MinDepth = 0.0f;
    chromaViewport.MaxDepth = 1.0f;

    ID3D11ShaderResourceView* shaderResources[] = {nv12InputView_.Get()};
    ID3D11RenderTargetView* lumaTargets[] = {textureSet.lumaTarget.Get()};
    ID3D11RenderTargetView* chromaTargets[] = {textureSet.chromaTarget.Get()};

    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(nv12VertexShader_.Get(), nullptr, 0);
    context_->PSSetShaderResources(0, 1, shaderResources);

    context_->RSSetViewports(1, &lumaViewport);
    context_->OMSetRenderTargets(1, lumaTargets, nullptr);
    context_->PSSetShader(nv12LumaPixelShader_.Get(), nullptr, 0);
    context_->Draw(3, 0);

    context_->RSSetViewports(1, &chromaViewport);
    context_->OMSetRenderTargets(1, chromaTargets, nullptr);
    context_->PSSetShader(nv12ChromaPixelShader_.Get(), nullptr, 0);
    context_->Draw(3, 0);

    ID3D11ShaderResourceView* nullShaderResources[] = {nullptr};
    ID3D11RenderTargetView* nullRenderTargets[] = {nullptr};
    context_->PSSetShaderResources(0, 1, nullShaderResources);
    context_->OMSetRenderTargets(1, nullRenderTargets, nullptr);

    frame.d3dDevice = device_;
    frame.nv12Texture = textureSet.texture;
    frame.nv12TextureSubresource = 0;
    frame.nv12GeneratedOnGpu = true;

    if (config_.ownedNv12) {
        // The conversion target may be reused; the published snapshot may not.
        auto description = nv12TextureDesc_;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> snapshot;
        ThrowIfFailed(device_->CreateTexture2D(&description, nullptr, &snapshot), "Owned NV12 texture");
        context_->CopyResource(snapshot.Get(), textureSet.texture.Get());
        // Cache only a completed query. Failure or timeout discards this one
        // so the next frame can never observe a previous submission's result.
        auto completion = std::move(nv12Completion_);
        if (!completion) {
            D3D11_QUERY_DESC queryDescription{D3D11_QUERY_EVENT, 0};
            ThrowIfFailed(device_->CreateQuery(&queryDescription, &completion), "Capture completion query");
        }
        context_->End(completion.Get());
        context_->Flush();
        frame.nv12Texture = std::move(snapshot);
        return completion;
    }

    if (!config_.includeNv12Readback) context_->Flush();
    return {};
}

void DesktopCapturer::CompleteNv12Frame(Microsoft::WRL::ComPtr<ID3D11Query> completion, CapturedFrame& frame)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    for (;;) {
        BOOL complete = FALSE;
        const auto status = context_->GetData(completion.Get(), &complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        ThrowIfFailed(status, "Capture GPU completion");
        if (status == S_OK && complete) break;
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (FAILED(reason)) throw CaptureDeviceLostError(reason);
        // Never publish an unfinished texture. A busy game can exceed this
        // frame's budget without losing the source or graphics device.
        if (std::chrono::steady_clock::now() >= deadline) throw CaptureGpuTimeoutError();
        thread_local ShortWait completionWait;
        completionWait.Wait();
    }
    nv12Completion_ = std::move(completion);
    frame.nv12OwnedAndComplete = true;
}

void DesktopCapturer::ReadNv12Pixels(CapturedFrame& frame)
{
    const int width = frame.width, height = frame.height;
    context_->CopyResource(nv12StagingTexture_.Get(), frame.nv12Texture.Get());

    frame.nv12Pixels.resize(static_cast<size_t>(width) * height * 3 / 2);
    auto* nv12 = reinterpret_cast<uint8_t*>(frame.nv12Pixels.data());

    D3D11_MAPPED_SUBRESOURCE mappedNv12{};
    ThrowIfFailed(context_->Map(nv12StagingTexture_.Get(), 0, D3D11_MAP_READ, 0, &mappedNv12), "ID3D11DeviceContext::Map(NV12)");
    const auto* lumaSource = static_cast<const uint8_t*>(mappedNv12.pData);
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            nv12 + static_cast<size_t>(width) * y,
            lumaSource + static_cast<size_t>(mappedNv12.RowPitch) * y,
            static_cast<size_t>(width));
    }

    const auto* chromaSource = lumaSource + static_cast<size_t>(mappedNv12.RowPitch) * height;
    auto* chromaDestination = nv12 + static_cast<size_t>(width) * height;
    for (int y = 0; y < height / 2; ++y) {
        std::memcpy(
            chromaDestination + static_cast<size_t>(width) * y,
            chromaSource + static_cast<size_t>(mappedNv12.RowPitch) * y,
            static_cast<size_t>(width));
    }
    context_->Unmap(nv12StagingTexture_.Get(), 0);
}

std::optional<CapturedFrame> DesktopCapturer::ReadTextureFrame(
    ID3D11Texture2D* sourceTexture,
    const D3D11_TEXTURE2D_DESC& sourceDesc,
    int64_t presentTimeQpc)
{
    // Keep complete shader-state sequences together when MF/readback share
    // this immediate context. The lock is recursive with D3D protection.
    Microsoft::WRL::ComPtr<ID3D10Multithread> protection;
    if (config_.ownedNv12) {
        ThrowIfFailed(device_.As(&protection), "Capture context protection");
        protection->Enter();
    }
    struct Unlock {
        ID3D10Multithread* value;
        void Release() { if (auto* lock = std::exchange(value, nullptr)) lock->Leave(); }
        ~Unlock() { Release(); }
    } unlock{protection.Get()};
    ID3D11Texture2D* outputTexture = ScaleFrameIfNeeded(sourceTexture, sourceDesc);
    if (cursor_) outputTexture = cursor_->Composite(device_.Get(), context_.Get(), outputTexture, sourceDesc.Width, sourceDesc.Height);

    D3D11_TEXTURE2D_DESC outputDesc{};
    outputTexture->GetDesc(&outputDesc);

    CapturedFrame frame;
    frame.sourceWidth = static_cast<int>(sourceDesc.Width);
    frame.sourceHeight = static_cast<int>(sourceDesc.Height);
    frame.width = static_cast<int>(outputDesc.Width);
    frame.height = static_cast<int>(outputDesc.Height);
    frame.sourceFormat = sourceDesc.Format;
    frame.format = outputDesc.Format;
    frame.displayColorSpace = outputColorSpace_;
    frame.displayHdrActive = outputHdrActive_;
    frame.colorConversionMode = lastColorConversionMode_;
    frame.lastPresentTimeQpc = presentTimeQpc;
    // Snapshot before the capture pool reuses this surface. The same fence as
    // NV12 covers both copies. Failure only removes the optional HDR layer.
    if (config_.ownedNv12 && outputHdrActive_ && config_.hdrDemand && config_.hdrDemand->load() &&
        (sourceDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || lastColorConversionMode_ == 4)) {
        auto desc = sourceTextureDesc_;
        if (SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &frame.hdrTexture)))
            context_->CopyResource(frame.hdrTexture.Get(), sourceTexture_.Get());
    }

    if (auto completion = GenerateNv12Frame(outputTexture, outputDesc, frame)) {
        // The submitted snapshot is private until its fence completes. Let
        // encoders and scalers submit work while capture waits for the GPU.
        if (!config_.includeNv12Readback && !config_.includeBgraReadback) unlock.Release();
        CompleteNv12Frame(std::move(completion), frame);
    }
    if (frame.nv12GeneratedOnGpu && config_.includeNv12Readback) ReadNv12Pixels(frame);

    if (!config_.includeBgraReadback) {
        frame.rowPitch = static_cast<uint32_t>(frame.width) * 4;
        return frame;
    }

    EnsureStagingTexture(outputDesc);
    context_->CopyResource(stagingTexture_.Get(), outputTexture);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    ThrowIfFailed(context_->Map(stagingTexture_.Get(), 0, D3D11_MAP_READ, 0, &mapped), "ID3D11DeviceContext::Map");

    frame.rowPitch = mapped.RowPitch;
    const size_t totalBytes = static_cast<size_t>(mapped.RowPitch) * outputDesc.Height;
    frame.pixels.resize(totalBytes);
    std::memcpy(frame.pixels.data(), mapped.pData, totalBytes);

    context_->Unmap(stagingTexture_.Get(), 0);
    return frame;
}

std::optional<CapturedFrame> DesktopCapturer::TryCaptureWindowsGraphicsFrame(std::chrono::milliseconds timeout)
{
    if (!wgc_) {
        throw std::logic_error("DesktopCapturer::Start must be called before capturing frames");
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        capture::Direct3D11CaptureFrame captureFrame{nullptr};
        struct CloseFrame {
            capture::Direct3D11CaptureFrame& frame;
            ~CloseFrame() { try { if (frame) frame.Close(); } catch (const winrt::hresult_error&) {} }
        } closeFrame{captureFrame};
        try {
            captureFrame = wgc_->framePool.TryGetNextFrame();
            // The two-frame pool may contain older pictures after idle polling
            // or a scheduling stall. Convert only the newest queued picture;
            // bound draining even if the producer keeps adding frames.
            SelectLatestQueuedFrame(captureFrame, [&] { return wgc_->framePool.TryGetNextFrame(); });
        } catch (const winrt::hresult_error& error) {
            ThrowIfFailed(error.code(), "Direct3D11CaptureFramePool::TryGetNextFrame");
        }

        if (captureFrame) {
            const graphics::SizeInt32 contentSize = captureFrame.ContentSize();
            if (contentSize.Width <= 0 || contentSize.Height <= 0) {
                return std::nullopt;
            }
            if (contentSize.Width != wgc_->size.Width || contentSize.Height != wgc_->size.Height) {
                wgc_->size = contentSize;
                captureFrame.Close();
                captureFrame = nullptr;
                wgc_->framePool.Recreate(
                    wgc_->device,
                    outputHdrActive_ && config_.hdrToSdr
                        ? directx::DirectXPixelFormat::R16G16B16A16Float
                        : directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                    2,
                    contentSize);
                // The resize notification can still carry the old-sized surface.
                // Wait for a frame produced by the recreated pool.
                continue;
            }

            const auto surface = captureFrame.Surface();
            static constexpr GUID IID_IDirect3DDxgiInterfaceAccess = {
                0xA9B3D012,
                0x3DF2,
                0x4EE3,
                {0xB8, 0xD1, 0x86, 0x95, 0xF4, 0x57, 0xD3, 0xC1},
            };
            winrt::com_ptr<IDirect3DDxgiInterfaceAccess> dxgiAccess;
            auto* surfaceUnknown = static_cast<IUnknown*>(winrt::get_abi(surface));
            ThrowIfFailed(
                surfaceUnknown->QueryInterface(IID_IDirect3DDxgiInterfaceAccess, dxgiAccess.put_void()),
                "IDirect3DSurface::QueryInterface(IDirect3DDxgiInterfaceAccess)");
            Microsoft::WRL::ComPtr<ID3D11Texture2D> frameTexture;
            ThrowIfFailed(dxgiAccess->GetInterface(IID_PPV_ARGS(&frameTexture)), "IDirect3DDxgiInterfaceAccess::GetInterface");

            D3D11_TEXTURE2D_DESC sourceDesc{};
            frameTexture->GetDesc(&sourceDesc);
            auto output = ReadTextureFrame(frameTexture.Get(), sourceDesc, 0);
            if (config_.ownedNv12 && wgc_->closed->load()) {
                sourceState_ = CaptureSourceState::Closed;
                throw std::runtime_error("Selected capture source closed");
            }
            if (config_.ownedNv12 && config_.sourceType == CaptureSourceType::Window &&
                IsIconic(reinterpret_cast<HWND>(config_.windowHandle))) {
                sourceState_ = CaptureSourceState::Minimized;
                return std::nullopt;
            }
            return output;
        }

        if (timeout.count() == 0 || std::chrono::steady_clock::now() >= deadline) {
            return std::nullopt;
        }

        thread_local ShortWait frameTimer;
        frameTimer.Wait();
    }
}

std::pair<int, int> CaptureConfig::OutputSize(int sourceWidth, int sourceHeight) const
{
    int width = sourceWidth;
    int height = sourceHeight;
    const auto fit = [&](int maxWidth, int maxHeight) {
        const double scale = std::min({1.0, double(maxWidth) / width, double(maxHeight) / height});
        width = std::max(1, int(width * scale));
        height = std::max(1, int(height * scale));
    };
    if (fitWithinTarget && targetWidth > 0 && targetHeight > 0) {
        fit(targetWidth, targetHeight);
    } else {
        if (targetWidth > 0) width = targetWidth;
        if (targetHeight > 0) height = targetHeight;
    }
    if (maxOutputWidth > 0 && maxOutputHeight > 0) fit(maxOutputWidth, maxOutputHeight);
    if (includeNv12) return {PositiveEvenDimension(width), PositiveEvenDimension(height)};
    return {width, height};
}

ID3D11Texture2D* DesktopCapturer::ScaleFrameIfNeeded(ID3D11Texture2D* sourceTexture, const D3D11_TEXTURE2D_DESC& sourceDesc)
{
    lastColorConversionMode_ = 0;
    const auto [outputWidth, outputHeight] = config_.OutputSize(sourceDesc.Width, sourceDesc.Height);
    const uint32_t colorConversionMode = ColorConversionMode(sourceDesc.Format, outputColorSpace_, config_.hdrToSdr, outputHdrActive_);
    const bool needsColorTransform = colorConversionMode != 0;
    const bool needsTransform =
        outputWidth != static_cast<int>(sourceDesc.Width) ||
        outputHeight != static_cast<int>(sourceDesc.Height) ||
        !IsBgra8Format(sourceDesc.Format) ||
        needsColorTransform;

    if (!needsTransform) {
        return sourceTexture;
    }

    EnsureSourceTexture(sourceDesc);
    EnsureScalePipeline();
    EnsureScaledTexture(sourceDesc, outputWidth, outputHeight);

    context_->CopyResource(sourceTexture_.Get(), sourceTexture);

    D3D11_VIEWPORT viewport{};
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = static_cast<float>(outputWidth);
    viewport.Height = static_cast<float>(outputHeight);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;

    ID3D11RenderTargetView* renderTargets[] = {scaledTarget_.Get()};
    ID3D11ShaderResourceView* shaderResources[] = {sourceView_.Get()};
    ID3D11SamplerState* samplers[] = {scaleSampler_.Get()};
    ID3D11Buffer* constantBuffers[] = {scaleConstants_.Get()};

    ScaleConstants constants;
    constants.colorConversionMode = colorConversionMode;
    constants.studioPq = outputColorSpace_ == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    // Windows reports thousandths of scRGB's 80-nit reference white.
    constants.hdrSdrWhiteNits = whiteLevel_.SDRWhiteLevel
        ? float(whiteLevel_.SDRWhiteLevel) * 0.08f
        : std::clamp(config_.hdrSdrWhiteNits, 80.0f, 1000.0f);
    constants.hdrSdrBgraExposure = std::clamp(config_.hdrSdrBgraExposure, 0.25f, 2.0f);
    const bool resized =
        outputWidth != static_cast<int>(sourceDesc.Width) ||
        outputHeight != static_cast<int>(sourceDesc.Height);
    const bool downscaled =
        outputWidth < static_cast<int>(sourceDesc.Width) ||
        outputHeight < static_cast<int>(sourceDesc.Height);
    constants.sharpResize = resized ? 1.0f : 0.0f;
    constants.sourceWidth = static_cast<float>(sourceDesc.Width);
    constants.sourceHeight = static_cast<float>(sourceDesc.Height);
    constants.outputWidth = static_cast<float>(outputWidth);
    constants.outputHeight = static_cast<float>(outputHeight);
    if (downscaled) {
        const float widthScale = constants.outputWidth / std::max(constants.sourceWidth, 1.0f);
        const float heightScale = constants.outputHeight / std::max(constants.sourceHeight, 1.0f);
        const float scale = std::min(widthScale, heightScale);
        constants.resizeSharpness = std::clamp(0.35f + (1.0f - scale) * 1.0f, 0.35f, 0.75f);
    }
    lastColorConversionMode_ = constants.colorConversionMode;
    context_->UpdateSubresource(scaleConstants_.Get(), 0, nullptr, &constants, 0, 0);

    context_->OMSetRenderTargets(1, renderTargets, nullptr);
    context_->RSSetViewports(1, &viewport);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(scaleVertexShader_.Get(), nullptr, 0);
    context_->PSSetShader(scalePixelShader_.Get(), nullptr, 0);
    context_->PSSetShaderResources(0, 1, shaderResources);
    context_->PSSetSamplers(0, 1, samplers);
    context_->PSSetConstantBuffers(0, 1, constantBuffers);
    context_->Draw(3, 0);

    ID3D11ShaderResourceView* nullShaderResources[] = {nullptr};
    ID3D11RenderTargetView* nullRenderTargets[] = {nullptr};
    ID3D11Buffer* nullConstantBuffers[] = {nullptr};
    context_->PSSetShaderResources(0, 1, nullShaderResources);
    context_->PSSetConstantBuffers(0, 1, nullConstantBuffers);
    context_->OMSetRenderTargets(1, nullRenderTargets, nullptr);

    return scaledTexture_.Get();
}

std::optional<RECT> DesktopCapturer::InputBounds() const
{
    if (sourceState_ != CaptureSourceState::Active) return {};
    if (config_.sourceType == CaptureSourceType::Display) {
        DXGI_OUTPUT_DESC current{};
        if (!selectedOutput_ || FAILED(selectedOutput_->GetDesc(&current)) || !current.AttachedToDesktop ||
            current.Monitor != selectedDisplay_.Monitor) return {};
        return current.DesktopCoordinates;
    }
    const auto window = reinterpret_cast<HWND>(config_.windowHandle);
    RECT bounds{};
    if (!IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) ||
        FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) return {};
    return bounds;
}

std::string Narrow(const std::wstring& text)
{
    if (text.empty()) {
        return {};
    }

    const int size = WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr);

    if (size <= 0) {
        return {};
    }

    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        size,
        nullptr,
        nullptr);
    return result;
}

std::string HResultMessage(HRESULT hr)
{
    char* buffer = nullptr;
    const DWORD size = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(hr),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer),
        0,
        nullptr);

    if (size > 0 && buffer != nullptr) {
        std::string message(buffer, size);
        LocalFree(buffer);

        while (!message.empty() && (message.back() == '\r' || message.back() == '\n' || message.back() == ' ')) {
            message.pop_back();
        }

        return message;
    }

    std::ostringstream stream;
    stream << "HRESULT 0x" << std::hex << std::uppercase << static_cast<unsigned long>(hr);
    return stream.str();
}

const char* DxgiFormatName(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return "B8G8R8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8X8_UNORM:
        return "B8G8R8X8_UNORM";
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return "B8G8R8X8_UNORM_SRGB";
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return "R10G10B10A2_UNORM";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return "R32G32B32A32_FLOAT";
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return "R11G11B10_FLOAT";
    case DXGI_FORMAT_NV12:
        return "NV12";
    case DXGI_FORMAT_UNKNOWN:
        return "UNKNOWN";
    default:
        return "OTHER";
    }
}

const char* DxgiColorSpaceName(DXGI_COLOR_SPACE_TYPE colorSpace)
{
    switch (colorSpace) {
    case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
        return "RGB_FULL_G22_NONE_P709";
    case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:
        return "RGB_FULL_G10_NONE_P709";
    case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
        return "RGB_FULL_G2084_NONE_P2020";
    case DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020:
        return "RGB_STUDIO_G2084_NONE_P2020";
    case DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020:
        return "RGB_STUDIO_G22_NONE_P2020";
    default:
        return "OTHER";
    }
}

const char* CaptureColorConversionName(uint32_t mode)
{
    switch (mode) {
    case 0:
        return "none";
    case 1:
        return "scRGB_to_SDR";
    case 2:
        return "sRGB_to_SDR";
    case 3:
        return "linear_HDR_to_SDR";
    case 4:
        return "PQ_Rec2020_to_SDR";
    case 5:
        return "HDR_desktop_BGRA_exposure";
    default:
        return "unknown";
    }
}

} // namespace screenshare

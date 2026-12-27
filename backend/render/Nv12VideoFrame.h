#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#include "input/v2/FrameMapping.h"
struct ID3D11Texture2D;

namespace screenshare {
inline constexpr auto kVideoFrameFreshnessTimeout = std::chrono::seconds(2);
// The owner retains both device and immutable visible NV12 texture. CPU access
// is an explicit, cached fallback for offscreen rendering and image assertions.
class NativeNv12Frame {
public:
    virtual ~NativeNv12Frame() = default;
    virtual ID3D11Texture2D* texture() const = 0;
    // Separate R16 and RG16 planes for native HDR. NV12 uses a single texture.
    virtual ID3D11Texture2D* chromaTexture() const { return nullptr; }
    virtual std::span<const uint8_t> pixels() const = 0;
};
// Packed, visible-aperture NV12. Retained pixels are immutable and their owner
// outlives every queued frame. Legacy producers may still move an owned vector.
struct Nv12VideoFrame {
    int width = 0, height = 0, codedWidth = 0, codedHeight = 0;
    int64_t timestamp100ns = 0, duration100ns = 0;
    input::FrameMapping inputMapping;
    std::vector<uint8_t> nv12;
    std::shared_ptr<const uint8_t> retainedPixels;
    size_t retainedBytes = 0;
    std::shared_ptr<const NativeNv12Frame> native;
    // Local decoder callback time, on the same clock as the presentation owner.
    std::optional<std::chrono::steady_clock::time_point> receivedAt;
    bool hdrP010 = false; // packed 10-bit BT.2020 PQ instead of 8-bit NV12
    std::span<const uint8_t> pixels() const {
        if (native) return native->pixels();
        return retainedPixels ? std::span<const uint8_t>(retainedPixels.get(), retainedBytes) : std::span<const uint8_t>(nv12);
    }
};
}

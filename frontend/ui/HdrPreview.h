#pragma once
#include <QImage>
#include <algorithm>
#include <cmath>
#include "render/Nv12VideoFrame.h"

// CPU-only room tile and offscreen fallback. Sample at the requested size;
// the main player sends P010 directly to its HDR10 presentation shader.
inline QImage HdrPreview(const screenshare::Nv12VideoFrame& frame, QSize size) {
    const int w = frame.width, h = frame.height;
    const auto pixels = frame.pixels();
    if (!frame.hdrP010 || w<2 || h<2 || w%2 || h%2 || pixels.size()<size_t(w)*h*3 || size.isEmpty()) return {};
    const auto* y = reinterpret_cast<const uint16_t*>(pixels.data());
    const auto* uv = y+size_t(w)*h;
    QImage result(size,QImage::Format_RGB32);
    if (result.isNull()) return {};
    const auto linear = [](float pq) {
        const float p = std::pow(std::clamp(pq,0.f,1.f),32.f/2523);
        return (10000.f/203.f)*std::pow(std::max(0.f,p-.8359375f)/(18.8515625f-18.6875f*p),16384.f/2610);
    };
    for (int row=0;row<size.height();++row) {
        auto* output = reinterpret_cast<QRgb*>(result.scanLine(row));
        const int sy = row*h/size.height();
        for (int col=0;col<size.width();++col) {
            const int sx=col*w/size.width();
            const float l=((y[sy*w+sx]>>6)-64)/876.f;
            const auto* pair=uv+(sy/2)*w+(sx&~1);
            const float u=((pair[0]>>6)-512)/896.f, v=((pair[1]>>6)-512)/896.f;
            const float r=linear(l+1.4746f*v), g=linear(l-.164553f*u-.571353f*v), b=linear(l+1.8814f*u);
            const float red=1.6605f*r-.5876f*g-.0728f*b, green=-.1246f*r+1.1329f*g-.0083f*b,
                        blue=-.0182f*r-.1006f*g+1.1187f*b;
            const float peak=std::max({1.f,red,green,blue});
            const auto code=[peak](float value) {
                const float x=std::max(0.f,value)/peak;
                return int(.5f+255*(x<=.0031308f ? 12.92f*x : 1.055f*std::pow(x,1/2.4f)-.055f));
            };
            output[col]=qRgb(code(red),code(green),code(blue));
        }
    }
    return result;
}

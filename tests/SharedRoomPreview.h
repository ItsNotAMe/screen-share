#pragma once
#include "api/video/i420_buffer.h"
#include "libyuv/convert.h"
#include "libyuv/convert_argb.h"
#include "render/Nv12VideoFrame.h"
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>

namespace roomPreview {
// Optional, test-owned source artwork. These pixels enter the normal encoder
// and are received by the watching participant. Nothing reads the user's desktop.
inline webrtc::scoped_refptr<webrtc::I420Buffer> source(const QString& path) {
    const QImage input(path); if (input.isNull()) return {};
    const auto frame=input.scaled(1280,720,Qt::IgnoreAspectRatio,Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
    auto buffer=webrtc::I420Buffer::Create(frame.width(),frame.height());
    if (libyuv::ARGBToI420(frame.constBits(),frame.bytesPerLine(),buffer->MutableDataY(),buffer->StrideY(),
        buffer->MutableDataU(),buffer->StrideU(),buffer->MutableDataV(),buffer->StrideV(),frame.width(),frame.height())) return {};
    return buffer;
}
// QWidget::grab omits the native DXGI child. Fill only that child's rectangle
// with the frame actually decoded by this viewer, using the player's aspect fit.
inline bool save(QWidget& window,QWidget& video,const screenshare::Nv12VideoFrame& frame,const QString& path) {
    auto image=window.grab(); const auto bytes=frame.pixels();
    const auto luma=qsizetype(frame.width)*frame.height;
    if (frame.width<2 || frame.height<2 || qsizetype(bytes.size())<luma+luma/2) return false;
    QImage rgb(frame.width,frame.height,QImage::Format_ARGB32);
    if (libyuv::NV12ToARGB(bytes.data(),frame.width,bytes.data()+luma,frame.width,rgb.bits(),rgb.bytesPerLine(),frame.width,frame.height)) return false;
    QPainter draw(&image); const QRect r(video.mapTo(&window,QPoint()),video.size());
    QPainterPath clip; clip.addRoundedRect(r,8,8); draw.setClipPath(clip);
    draw.fillRect(r,Qt::black); QRect target(QPoint(),rgb.size().scaled(r.size(),Qt::KeepAspectRatio));
    target.moveCenter(r.center()); draw.setRenderHint(QPainter::SmoothPixmapTransform); draw.drawImage(target,rgb); draw.end();
    return image.save(path);
}
}

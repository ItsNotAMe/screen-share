#pragma once

#include "core/ScreenShareSession.h"
#include "render/FramePresentationBackend.h"

#include <QtGui/QImage>
#include <QtWidgets/QWidget>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class D3DVideoSurface;
class D3DFramePresenter;

class VideoFrameWidget final : public QWidget {
public:
    struct PresentationStats {
        std::uint64_t enqueuedFrames = 0;
        std::uint64_t presentedFrames = 0;
        std::uint64_t droppedFrames = 0;
        std::uint32_t queuedFrames = 0;
        double averagePresentMs = 0.0;
        double maxPresentMs = 0.0;
        double lastPresentMs = 0.0;
        std::uint64_t presentErrors = 0;
        std::uint32_t maximumFrameLatency = 0;
        std::uint64_t recoveries = 0;
        bool terminal = false;
        FramePresentationSession::Statistics renderer;
        screenshare::input::FrameMapping inputMapping;
        uint32_t inputViewportWidth = 0, inputViewportHeight = 0;
        // Arrival time of the latest presented frame, never a resize/redraw.
        std::optional<std::chrono::steady_clock::time_point> frameReceivedAt;
    };

    explicit VideoFrameWidget(QWidget* parent = nullptr, FramePresentationFactory factory = {});
    ~VideoFrameWidget() override;

    void setStatusText(const QString& text);
    bool setVideoFrame(screenshare::SessionEvent::VideoFrame frame);
    bool presentVideoFrameAsync(screenshare::SessionEvent::VideoFrame frame);
    void showVideoSurface();
    void setSmoothScaling(bool enabled);
    void setCornerRadius(int radius);
    void setOverlayExclusion(const QRegion& region);
    QSize videoSize() const { return {frameWidth_.load(), frameHeight_.load()}; }
    void setLowLatency(bool enabled);
    [[nodiscard]] std::uint64_t presentedFrameCount() const;
    [[nodiscard]] PresentationStats presentationStats() const;
    static constexpr auto FreshFrameTimeout = screenshare::kVideoFrameFreshnessTimeout;
    [[nodiscard]] bool hasFreshFrame(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;
    void clearFrame();
    [[nodiscard]] screenshare::input::FrameMapping presentedInputMapping() const;

    // Remote control: when capture is active, mouse/keyboard events over the
    // preview are mapped to normalized frame coordinates and forwarded to the
    // handler (which the watch window sends to the host).
    void setRemoteInputHandler(std::function<void(const screenshare::RemoteInputEvent&)> handler);
    void setControlCapture(bool enabled, bool mouse, bool keyboard);
    void setGameMouseMode(bool enabled);
    [[nodiscard]] bool gameMouseCaptured() const { return gameMouseCaptured_; }
    [[nodiscard]] bool capturesKeyboard() const { return controlActive_ && controlKeyboard_; }
    void releaseGameMouse();
    std::function<void(const QString&)> inputCaptureFailed;
    std::function<void()> gameMouseCaptureStarted;
    std::function<void()> gameMouseCaptureEnded;

protected:
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    void updateD3DTarget();
    void updateCornerMask();
    int cornerRadius_ = 0;
    QRegion overlayExclusion_;
    [[nodiscard]] bool mapToNormalized(const QPoint& pos, float& normX, float& normY) const;
    void emitMouseButton(QMouseEvent* event, bool pressed);
    void emitWheel(QWheelEvent* event);
    void emitKey(QKeyEvent* event, bool pressed);
    bool captureGameMouse();
    void updateGameMouseClip();
    void emitRelativeMotion(int x, int y);

    D3DVideoSurface* d3dSurface_ = nullptr;
    std::shared_ptr<D3DFramePresenter> framePresenter_;
    QImage image_;
    QString statusText_;
    bool smoothScaling_ = true;
    std::atomic<std::uintptr_t> d3dHwnd_{0};
    std::atomic<std::uint32_t> d3dWidth_{1};
    std::atomic<std::uint32_t> d3dHeight_{1};
    std::atomic_bool smoothScalingAtomic_{true};
    std::atomic<int> frameWidth_{0};
    std::atomic<int> frameHeight_{0};
    std::function<void(const screenshare::RemoteInputEvent&)> inputHandler_;
    bool controlActive_ = false;
    bool controlMouse_ = false;
    bool controlKeyboard_ = false;
    bool gameMouseMode_ = false, gameMouseCaptured_ = false;
    Qt::MouseButton captureClickButton_ = Qt::NoButton;
    std::optional<RAWINPUTDEVICE> previousRawMouse_;
    screenshare::input::FrameMapping pendingImageMapping_, paintedMapping_;
    mutable screenshare::input::FrameMapping mappedForInput_;
};

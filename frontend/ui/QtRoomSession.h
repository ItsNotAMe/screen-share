#pragma once
#include "shared/RoomSessionConfig.h"
#include "shared/LatestRoomVideoFrame.h"
#include <QObject>
#include <QTimer>

// UI-thread owner. Native callbacks only publish into the latest-frame sink.
// Normal Stop is asynchronous; callers keep this owner alive until finished.
class QtRoomSession final : public QObject {
public:
    using Factory = std::function<screenshare::v2::RoomRuntimeFactory(screenshare::media::WindowsRoomRuntimeOptions)>;
    explicit QtRoomSession(QObject* parent = nullptr, Factory factory = screenshare::media::WindowsRoomRuntimeFactory,
                           bool diagnosticLoopback = false);
    ~QtRoomSession() override;
    bool start(RoomSessionConfig);
    bool prepareInputGrant(uint8_t capabilities);
    void stop();
    void reportPresentation(screenshare::media::ReceiverPresentationObservation value) {
        if (presentation_) presentation_->Publish(value);
    }
    void apply(screenshare::media::StreamPreferences);
    void switchCapture(screenshare::media::CaptureSelection);
    bool capturePending() const { return captureUpdate_.valid(); }
    void switchAudio(screenshare::media::AudioSelection);
    bool audioPending() const { return audioUpdate_.valid(); }
    void updatePlayback(screenshare::media::PlaybackSelection);
    bool playbackPending() const { return playbackUpdate_.valid(); }
    void updateNickname(std::string, uint64_t revision);
    void updatePolicy(screenshare::v2::RoomPolicy, uint64_t revision);
    bool removeViewer(std::string peerId);
    const std::string& removingViewer() const { return removingPeer_; }
    bool roomUpdatePending() const { return mutation_.valid() || removal_.valid(); }
    bool running() const { return bool(session_); }
    bool settingsPending() const { return pending_.has_value() || applying_.valid(); }
    screenshare::v2::RoomStatus status() const;
    std::shared_ptr<screenshare::input::Port> input() const { return session_ ? session_->Input() : nullptr; }
    std::function<void(const screenshare::v2::RoomStatus&)> statusChanged;
    std::function<void(screenshare::Nv12VideoFrame)> frameReady;
    LatestRoomVideoFrame::Statistics frameStatistics() const { return frames_ ? frames_->statistics() : lastFrames_; }
    std::function<void(const screenshare::v2::StreamUpdateResult&)> settingsAccepted;
    std::function<void(const screenshare::v2::RoomUpdateResult&)> roomUpdated;
    std::function<void(const screenshare::v2::RoomUpdateResult&)> viewerRemoved;
    std::function<void(const screenshare::media::CaptureUpdateResult&)> captureUpdated;
    std::function<void(const screenshare::media::AudioUpdateResult&)> audioUpdated;
    std::function<void(const screenshare::media::AudioUpdateResult&)> playbackUpdated;
    std::function<void(const QString&)> error;
    std::function<void(const screenshare::v2::RoomStatus&)> finished;
private:
    void tick();
    void deliverFrame();
    Factory factory_;
    bool loopback_;
    QTimer timer_;
    RoomSessionConfig config_;
    std::unique_ptr<screenshare::v2::RoomSession> session_;
    std::shared_ptr<LatestRoomVideoFrame> frames_;
    bool waitingForFrameHandler_ = false;
    std::shared_ptr<screenshare::media::PresentationTelemetry> presentation_;
    std::future<screenshare::v2::RoomResult> admission_;
    std::future<screenshare::v2::StreamUpdateResult> applying_;
    std::future<screenshare::v2::RoomUpdateResult> mutation_;
    std::future<screenshare::v2::RoomUpdateResult> removal_;
    std::string removingPeer_;
    std::future<screenshare::media::CaptureUpdateResult> captureUpdate_;
    std::future<screenshare::media::AudioUpdateResult> audioUpdate_;
    std::future<screenshare::media::AudioUpdateResult> playbackUpdate_;
    std::shared_future<void> stopping_;
    std::optional<screenshare::media::StreamPreferences> pending_, submitted_;
    std::chrono::steady_clock::time_point started_, nextStatus_;
    size_t nextChange_ = 0;
    size_t nextCaptureChange_ = 0;
    size_t nextAudioChange_ = 0;
    size_t nextPlaybackChange_ = 0;
    screenshare::v2::RoomStatus last_;
    LatestRoomVideoFrame::Statistics lastFrames_;
};

#pragma once
#include "ui/QtRoomSession.h"
#include "ui/RoomGamepadControl.h"
#include "render/FramePresentationBackend.h"
#include "ui/CapturePreviewImage.h"
#include <QPointer>
#include <QWidget>
class QLabel;
class QLineEdit;
class QSpinBox;
class QComboBox;
class QFileDialog;
class QCheckBox;
class QPushButton;
class VideoFrameWidget;
class PictureInPicture;
class RoomProfile;
class RoomGamepadControl;
class QBoxLayout;
class QThread;
class Toast;

class RoomSessionWindow final : public QWidget {
public:
    // Optional profile is owned by the browser and must outlive this window.
    // Config-file entry points pass none and remain independent of local defaults.
    explicit RoomSessionWindow(RoomSessionConfig, QtRoomSession::Factory = screenshare::media::WindowsRoomRuntimeFactory,
                               bool diagnosticLoopback = false, RoomProfile* profile = nullptr,
                               RoomGamepadControl::Devices = screenshare::ViewerGamepad::ConnectedDevices,
                               RoomGamepadControl::Read = screenshare::ViewerGamepad::ReadState,
                               FramePresentationFactory = {});
    ~RoomSessionWindow() override;
    QtRoomSession& session() { return session_; }
    QWidget* sharedActions() const { return sharedActions_; }
    QWidget* sharedSettingsPage() const { return sharedSettingsPage_; }
    RoomGamepadControl* inputControls() const { return gamepad_; }
    screenshare::media::PlaybackSelection playbackForNextStream() const;
    void setOutputDevice(const QString& id, const QString& name);
    bool leaveSharedDetails(bool restoreFocus);
    void setVideoOverlay(QWidget* panel);
    void setCompactSharedActions(bool);
    void setWatchedName(const QString&);
    void togglePlayer();
    void togglePlaybackMute();
    void restorePlayer();
    std::function<void()> stopWatching;
    std::function<bool()> voiceActive;
    void enableLocalCapturePreview() { localCapturePreviewEnabled_ = true; }
    bool leftByUser() const { return leftByUser_; }
    void revokeControl();
    void setProfileNickname(const QString&);
    std::function<void(const QString&)> profileNicknameResult;
    std::function<void()> closed;
    std::function<void(bool)> fullscreenChanged;
protected:
    bool eventFilter(QObject*,QEvent*) override;
    void closeEvent(QCloseEvent*) override;
    void resizeEvent(QResizeEvent*) override;
private:
    bool leftByUser_ = false;
    QWidget* sharedActions_ = nullptr;
    QWidget* sharedSettingsPage_ = nullptr;
    QPushButton* sharedDetailsButton_ = nullptr;
    screenshare::media::StreamPreferences ReadPreferences() const;
    QtRoomSession session_;
    RoomGamepadControl* gamepad_ = nullptr;
    QLabel *phase_, *room_, *settingsState_, *error_;
    QSpinBox *width_, *height_, *fps_, *bitrate_;
    QSpinBox* uploadBudget_;
    QCheckBox* uploadBudgetEnabled_;
    QLabel* uploadState_;
    QComboBox *resolution_, *fpsMode_, *bitrateMode_, *preset_;
    QComboBox* captureSource_;
    QPushButton *switchCapture_, *refreshCapture_;
    QLabel* captureState_;
    QComboBox *audioKind_, *audioDevice_;
    QSpinBox* audioProcess_;
    QPushButton *switchAudio_, *refreshAudio_;
    QLabel* audioState_;
    QLabel* audioHealth_;
    QComboBox* playbackDevice_;
    QTimer* playbackDelay_ = nullptr;
    std::optional<std::wstring> preferredOutput_;
    QSpinBox* playbackVolume_;
    QCheckBox* playbackMuted_;
    QPushButton *applyPlayback_, *refreshPlayback_;
    QLabel* playbackState_;
    QLabel* playbackHealth_;
    QCheckBox* bitrateLimit_;
    QPushButton *apply_, *stop_;
    VideoFrameWidget* video_;
    std::unique_ptr<PictureInPicture> player_;
    QPushButton *playerButton_ = nullptr, *muteButton_ = nullptr;
    QString watchedName_;
    QPointer<QWidget> videoOverlay_;
    QLineEdit *nickname_, *name_;
    QLineEdit* roomLink_;
    QPushButton* copyLink_;
    QCheckBox* publicRoom_;
    QSpinBox* viewerLimit_;
    QLabel *members_, *roomUpdateState_;
    QPushButton *updateNickname_, *updatePolicy_;
    uint64_t editRevision_ = 0, nicknameRevision_ = 0;
    bool editingRoom_ = false, editingNickname_ = false, updatingNickname_ = false;
    uint64_t roomEditSequence_ = 0, roomSubmittedSequence_ = 0;
    bool autoRoomUpdate_ = false;
    QString streamSaveError_;
    QString reportExportPath_;
    QPointer<QFileDialog> reportDialog_;
    bool roomWasActive_ = false;
    bool closing_ = false, streamFullscreen_ = false, swallowEscapeRelease_ = false;
    bool swallowFullscreenRelease_ = false;
    bool fullscreenEscHintShown_ = false;
    QPointer<Toast> fullscreenNotice_;
    QPushButton* fullscreenButton_ = nullptr;
    std::function<void()> exitFullscreen_;
    uint64_t profileNicknameEdit_ = 0;
    bool applyingProfileNickname_ = false;
    void applyProfileNickname(QString, uint64_t);
    QBoxLayout* sessionColumns_ = nullptr;
    QBoxLayout* hostSourceActions_ = nullptr;
    QWidget* hostRttMetric_ = nullptr;
    QWidget* hostFpsMetric_ = nullptr;
    QLabel* hostPreview_ = nullptr;
    QSize previewSourceSize_;
    HostPreviewCaptureSize previewCaptureSize_;
    QThread* previewWorker_ = nullptr;
    screenshare::media::CaptureSelection previewSource_;
    uint64_t previewRevision_ = 0;
    bool previewActive_ = false;
    bool localCapturePreviewEnabled_ = false;
    QWidget* sharedAudioSettings_ = nullptr;
    void RefreshHostPreview();
    void ConfirmViewerRemoval(const QString& peerId);
    void UpdateViewerShareState(const screenshare::v2::RoomStatus&);
    void UpdateViewerVideoFreshness(const screenshare::v2::RoomStatus&);
    bool remoteVideoBlocked_ = false;
    bool remoteVideoWasFresh_ = false, remoteVideoStalled_ = false;
    QString remoteVideoMessage_;
};
int RunRoomSessionWindow(const QString& configurationPath);

#pragma once
#include "RoomSessionWindow.h"
#include "RoomNotifications.h"
#include "GlobalShortcuts.h"
#include "media/audio/NoiseSuppression.h"
#include "input/StreamGamepadReader.h"
#include "room/qt/SharedRoomConnection.h"
#include <QHash>
#include <QSet>
#include <optional>
class QStackedWidget;
class QScrollArea;
class QVBoxLayout;
class QHBoxLayout;
class SessionSettingsDrawer;
class SharedRoomPolicyEditor;
class RoomVoiceBar;

class SharedRoomPage final : public QWidget {
public:
    using Connection = screenshare::room::qt::SharedRoomConnection;
    using Error = screenshare::room::qt::RoomAdmission::Error;
    SharedRoomPage(RoomSessionConfig, QtRoomSession::Factory, bool loopback, bool enumerate, RoomProfile*);
    bool leftByUser() const { return leftByUser_; }
    void revokeControl();
    void shortcut(GlobalShortcuts::Action, bool pressed);
    void setVoiceVisible(bool);
    void setInputDevice(const QByteArray& key);
    void setOutputDevice(const QString& id, const QString& name);
    void setVoiceOutputDevice(const QString& id);
    QString setMicTestActive(bool active, bool restore);
    void setNoiseSuppression(screenshare::media::NoiseSuppression);
    std::shared_ptr<screenshare::media::RoomEchoReference> micTestEcho() const;
    void setNickname(const QString& name) { connection_.Rename(name); }
    std::function<void()> admitted;
    std::function<void(Error, const QString&)> finished;
protected:
    void closeEvent(QCloseEvent*) override;
    void resizeEvent(QResizeEvent*) override;
private:
    bool leftByUser_ = false;
    class RemovalDialog;
    QPointer<RemovalDialog> removal_;
    void ConfirmRemoval(const QString& peer);
    void SyncVideoOverlay();
    void Refresh();
    void RefreshVoiceIndicators();
    RoomVoiceBar* voice_;
    void LayoutPeople();
    void LayoutScreens();
    void SyncScreenChoices();
    void UpdateAudience(const screenshare::v2::RoomStatus&);
    void UpdateInputRequest();
    bool CanManageRoom() const;
    void SyncSettings();
    void SelectScreen(const QString& peer,const QString& stream);
    void WatchOnlyScreen();
    bool CanEditShare() const;
    void ChooseSource(bool replacing = false);
    void StartMedia(bool publishing, const QString& publisher, const QString& stream);
    void Watch(const QString&, const QString&);
    void RetireViewer();
    void MediaClosed(bool publishing);
    void End(Error, const QString&);
    void MaybeFinish();
    const Connection::Member* Member(const QString&) const;
    RoomSessionConfig defaults_;
    QtRoomSession::Factory factory_;
    bool loopback_, enumerate_, entered_ = false, ending_ = false, notified_ = false;
    RoomProfile* profile_;
    Connection connection_;
    Connection::Roster roster_;
    RoomNotifications notifications_;
    QHash<QString,QString> memberLabels_;
    QSet<qint64> previewSeats_;
    QString watching_, watchStream_, pendingPeer_, pendingStream_, endNotice_;
    QSet<QString> skippedStreams_, stoppedStreams_;
    std::optional<screenshare::media::CaptureSelection> captureAfterMute_;
    bool enableAudioAfterCapture_=false;
    bool ownPreviewSelected_=false;
    Error endError_ = Error::None;
    QBoxLayout* columns_;
    QScrollArea* people_;
    QVBoxLayout* rows_;
    QHash<QString,QWidget*> memberRows_, streamCards_;
    QStackedWidget *stage_, *mediaActions_;
    QWidget *bottom_, *streamPanel_, *emptyPage_;
    QWidget *shareTile_, *shareDivider_;
    QHBoxLayout* screens_;
    QLabel *title_, *empty_, *notice_;
    QPushButton *share_, *stopShare_, *audience_, *screenPicker_, *invite_, *settings_, *peopleButton_;
    QPushButton *inputChevron_,*allowRequest_,*denyRequest_;
    QWidget* requestBar_;QLabel* requestLabel_;
    QString requestedPeer_,requestedName_;uint8_t requestedInput_=0;
    QLabel* peopleHeading_;
    SessionSettingsDrawer* settingsDrawer_;
    SharedRoomPolicyEditor* roomPolicy_;
    std::optional<bool> peopleExpanded_;
    bool fullscreen_ = false, gameMouse_ = false;
    screenshare::StreamGamepadReader gamepadReader_;
    std::unique_ptr<RoomSessionWindow> publisher_, viewer_;
};

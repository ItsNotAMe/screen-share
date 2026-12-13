#pragma once
#include "ui/RoomSessionWindow.h"
#include "ui/GlobalShortcuts.h"
#include "ui/AudioDevices.h"
#include "shared/RoomProfile.h"
#include "room/qt/RoomDirectory.h"
class QLineEdit;
class QDialog;
class HomeJoinDialog;
class RoomDirectoryWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class RoomApplication;
class QSpinBox;
class QBoxLayout;
class QVBoxLayout;
class SharedRoomPage;

class RoomBrowserWindow final : public QWidget {
public:
    RoomBrowserWindow(QUrl origin, QtRoomSession::Factory = screenshare::media::WindowsRoomRuntimeFactory,
                      bool diagnosticLoopback = false, QString profileFile = {}, bool enumerateSources = true);
    ~RoomBrowserWindow() override;
    RoomSessionWindow* activeSession() const { return active_.get(); }
    bool inRoom() const { return bool(active_) || bool(shared_); }
    bool supportsSharedRooms() const { return sharedAvailable_; }
    void revokeControl();
    screenshare::room::qt::RoomDirectory& directory() { return directory_; }
    std::function<void()> closed;
    // An application shell can present these existing widgets as pages.
    // Without a presenter the standalone embedding contract remains available.
    std::function<void(QWidget*)> presentPage;
    std::function<void()> back;
    std::function<void(bool leftByUser)> sessionChanged;
    std::function<void(const QString& notice)> returnFromSession;
    std::function<void(const screenshare::room::qt::RoomDirectory::Status&)> directoryChanged;
    void OpenCreate(QWidget* home = nullptr);
    void OpenJoin(const QString& roomId = {});
    void OpenHomeJoin(QWidget* home, const QString& roomId);
    void JoinListedRoom(const QString& id);
    void ShowBackButton();
    QString profileName() const { return profile_.nickname(); }
    void OpenPreferences(bool playback, QWidget* owner = nullptr);
    std::function<void()> profileChanged;
    bool automaticUpdates() const { return profile_.automaticUpdates(); }
    std::function<void(bool)> automaticUpdatesChanged;
    AudioDevices::Provider listDevices = AudioDevices::enumerate;
    bool keepDirectoryOnHide = false; // Shared home/form navigation keeps one subscription.
protected:
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void closeEvent(QCloseEvent*) override;
private:
    enum class JoinState { Idle, Joining, Cancelling, ReturningHome };
    void SetJoinState(JoinState);
    void CancelJoin(bool returnHome = false);
    void Launch(bool host);
    void LaunchShared(RoomSessionConfig, QString outputNotice);
    void Refresh(const screenshare::room::qt::RoomDirectory::Status&);
    void RefreshSources();
    void UpdateEntryLayout();
    void ShowCreateDialog(QWidget* home);
    void PromptPassword();
    void SetError(const QString& message = {});
    QUrl origin_;
    QtRoomSession::Factory factory_;
    bool loopback_, closing_ = false, closedNotified_ = false;
    bool enumerateSources_ = true;
    RoomProfile profile_;
    screenshare::room::qt::RoomDirectory directory_;
    std::unique_ptr<RoomSessionWindow> active_;
    std::unique_ptr<SharedRoomPage> shared_;
    GlobalShortcuts shortcuts_{profile_};
    bool sharedAvailable_ = false;
    bool checkingService_ = true;
    QLineEdit *name_, *roomId_, *password_;
    QWidget *entry_, *createPanel_, *details_, *joinPanel_;
    QDialog* createDialog_ = nullptr;
    HomeJoinDialog* joinDialog_ = nullptr;
    QString inviteDraft_;
    QLabel* heading_;
    QComboBox *preset_, *resolution_, *fps_, *bitrate_;
    QSpinBox* viewerLimit_;
    QBoxLayout* createColumns_;
    QCheckBox* public_;
    QComboBox *source_, *audio_;
    RoomDirectoryWidget* rooms_;
    QLabel* error_;
    QWidget* actionFooter_;
    QWidget *directoryPanel_;
    bool passwordRetry_ = false;
    bool passwordRejected_ = false;
    QString joinFailure_;
    JoinState joinState_ = JoinState::Idle;
    QVBoxLayout* joinBody_;
};
int RunRoomBrowserWindow(const QUrl& origin, bool normalHome = false,
                        std::function<bool(RoomApplication&)> initializeApp = {});

#pragma once
#include "api/RoomSession.h"
#include "input/ViewerGamepad.h"
#include "input/StreamGamepadReader.h"
#include "input/v2/GamepadPoller.h"
#include <QWidget>
#include <QHash>
#include <atomic>
#include <map>
class QVBoxLayout;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class VideoFrameWidget;
class RoomInputMenu;

class RoomGamepadControl final : public QWidget {
public:
    using Devices = std::function<std::vector<screenshare::ViewerGamepadDevice>()>;
    using Read = std::function<std::optional<screenshare::RemoteGamepadState>(std::string_view)>;
    RoomGamepadControl(bool host, std::function<std::shared_ptr<screenshare::input::Port>()>,
        std::function<screenshare::v2::RoomStatus()>, QWidget* parent,
        Devices = screenshare::ViewerGamepad::ConnectedDevices,
        Read = screenshare::ViewerGamepad::ReadState, bool sharedViewer = false);
    ~RoomGamepadControl() override;
    void Revoke(const QString& explanation = {});
    void SetVideo(VideoFrameWidget*);
    void SetVideoAvailable(bool);
    void SetViewingOnly(bool);
    RoomInputMenu* viewerMenu() const { return viewerMenu_; }
    bool gameMouse() const;
    void setGameMouse(bool);
    enum class PeerAction { Give, Allow, Deny, Revoke };
    bool changePeerAccess(const QString&,uint8_t,PeerAction);
    std::function<bool(uint8_t)> prepareGrant;
    std::function<void(const QString&)> removeViewerRequested;
    std::function<QString()> removingViewer;
protected:
    bool eventFilter(QObject*, QEvent*) override;
private:
    void Tick();
    void RequestControl(uint8_t capability);
    void RespondToRequest(const QString& peer, uint8_t capability, bool allow);
    void PauseInput();
    void ReleaseHeldDesktopInput(uint8_t caps);
    std::shared_ptr<std::atomic_bool> inputPaused_ = std::make_shared<std::atomic_bool>(false);
    bool videoAllowed_ = true;
    bool viewingOnly_ = false;
    std::shared_ptr<std::atomic_bool> videoAvailable_ = std::make_shared<std::atomic_bool>(false);
    std::map<int, std::pair<screenshare::input::Event,uint64_t>> heldInput_;
    QVBoxLayout* peerRows_ = nullptr;
    QHash<QString,QWidget*> peerCards_;
    bool host_, armed_ = false, capturingDesktop_ = false;
    bool keyboardNavigation_ = false;
    bool swallowUnlockKey_ = false;
    std::string requestedPeer_;
    uint64_t blockedPermission_ = 0, capturePermission_ = 0;
    std::shared_ptr<std::atomic<std::shared_ptr<const std::string>>> selectedDevice_ = std::make_shared<std::atomic<std::shared_ptr<const std::string>>>();
    QString actionError_, lastNotice_;
    std::function<std::shared_ptr<screenshare::input::Port>()> port_;
    std::function<screenshare::v2::RoomStatus()> room_;
    screenshare::StreamGamepadReader windowPad_;
    bool windowUnavailable_=false;
    Read read_;
    QComboBox* peers_;
    QComboBox* devices_;
    QComboBox* capabilities_;
    VideoFrameWidget* video_ = nullptr;
    QCheckBox* consent_;
    QCheckBox* gameMouseMode_ = nullptr;
    RoomInputMenu* viewerMenu_ = nullptr;
    QPushButton* action_;
    QLabel* status_;
    QLabel* diagnostics_;
    std::unique_ptr<screenshare::input::GamepadPoller> poller_;
};

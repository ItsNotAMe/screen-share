#include "RoomGamepadControl.h"
#include "RoomInputMenu.h"
#include "VideoFrameWidget.h"
#include "UiStyle.h"
#include "DeviceNameCombo.h"
#include "Toast.h"
#include "shared/MappedInput.h"
#include "shared/RoomInputStatus.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFocusEvent>
#include <QFrame>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QIcon>
#ifdef _WIN32
#include <Windows.h>
#endif

using namespace screenshare;
namespace {
struct ViewerShortcut { const char* label; const char* keys; const char* explanation; };
constexpr ViewerShortcut kViewerFullscreen{"Fullscreen","Ctrl+Alt+Shift+F","Toggle fullscreen without sending this shortcut to the game."};
constexpr ViewerShortcut kViewerUnlock{"Unlock mouse","Shift+F1","Keep your controls. Click the video to lock the cursor again."};
constexpr ViewerShortcut kViewerRelease{"Release all controls","Ctrl+Alt+Shift+Q","Release all remote control and unlock the mouse."};

void addShortcut(QHBoxLayout* row,const ViewerShortcut& shortcut,const char* keyName,bool stretch){
    auto* caption=new QLabel(shortcut.label);caption->setObjectName("InputShortcutAction");caption->setWordWrap(stretch);
    auto* key=new QLabel(shortcut.keys);key->setObjectName(keyName);key->setProperty("controlShortcutKey",true);
    key->setAlignment(Qt::AlignCenter);key->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);
    key->setAccessibleName(QString("%1: %2").arg(shortcut.label,shortcut.keys));
    caption->setToolTip(shortcut.explanation);key->setToolTip(shortcut.explanation);
    row->addWidget(caption,stretch?1:0);row->addWidget(key);
}
}
RoomGamepadControl::RoomGamepadControl(bool host, std::function<std::shared_ptr<input::Port>()> port,
    std::function<v2::RoomStatus()> room, QWidget* parent, Devices devices, Read read, bool sharedViewer)
    : QWidget(parent), host_(host), port_(std::move(port)), room_(std::move(room)), read_(windowPad_.Next(std::move(read))) {
    setObjectName("roomGamepadControl");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0); layout->setSpacing(12);
    if(host) {peerRows_=new QVBoxLayout;layout->addLayout(peerRows_);}
    status_ = new QLabel("Remote input is off.", this);
    status_->setObjectName("controllerStatus"); status_->setTextFormat(Qt::PlainText); status_->setWordWrap(true);
    status_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    layout->addWidget(status_);
    auto* showDiagnostics = new QCheckBox("Show input diagnostics", this);
    showDiagnostics->setObjectName("showInputDiagnostics"); layout->addWidget(showDiagnostics);
    diagnostics_ = new QLabel(this); diagnostics_->setObjectName("inputDiagnostics");
    diagnostics_->setTextFormat(Qt::PlainText); diagnostics_->setWordWrap(true);
    diagnostics_->setTextInteractionFlags(Qt::TextSelectableByMouse); diagnostics_->hide(); layout->addWidget(diagnostics_);
    connect(showDiagnostics, &QCheckBox::toggled, diagnostics_, &QWidget::setVisible);
    peers_ = new QComboBox(this); peers_->setObjectName("controllerPeer"); layout->addWidget(peers_);
    capabilities_ = new QComboBox(this); capabilities_->setObjectName("inputCapabilities");
    capabilities_->addItem("Controller",input::Gamepad); capabilities_->addItem("Mouse",input::Mouse);
    capabilities_->addItem("Keyboard",input::Keyboard); capabilities_->addItem("Mouse and keyboard",input::Mouse|input::Keyboard);
    layout->addWidget(capabilities_);
    devices_ = new DeviceNameCombo(this); devices_->setObjectName("controllerDevice");
    devices_->setVisible(!host); layout->addWidget(devices_);
    auto* refresh = new QPushButton("Refresh controllers", this); refresh->setObjectName("refreshControllers");
    refresh->setVisible(!host); layout->addWidget(refresh);
    consent_ = new QCheckBox(host ? "I allow the selected viewer to use the selected input controls." :
        "Allow selected input", this);
    consent_->setToolTip("Allow the host to grant the selected controls. Uncheck or release control to stop input.");
    consent_->setObjectName("controllerConsent"); layout->addWidget(consent_);
    action_ = host ? new QPushButton("Grant selected control", this) : nullptr;
    if(action_) {action_->setObjectName("controllerAction"); action_->setEnabled(false); layout->addWidget(action_);}
    QPushButton* revoke = nullptr;
    if(host) {
        revoke=new QPushButton("Revoke all control",this);revoke->setObjectName("revokeController");layout->addWidget(revoke);
        connect(revoke,&QPushButton::clicked,this,[this]{Revoke();});
    }
    if (host) {
        auto* selected = new QPushButton("Revoke selected controller", this);
        selected->setObjectName("revokeSelectedController"); layout->addWidget(selected);
        connect(selected, &QPushButton::clicked, this, [this] {
            const auto peer = peers_->currentData().toString().toStdString();
            if (auto port = port_(); port && !peer.empty()) port->Revoke(peer);
            consent_->setChecked(false);
        });
    }
    auto refreshDevices = [this, devices = std::move(devices)] {
        std::vector<ViewerGamepadDevice> available;
        try { available = devices(); }
        catch (...) { status_->setText("Controllers could not be listed."); return; }
        bool unchanged = devices_->count() == int(available.size());
        for(int index=0;unchanged && index<devices_->count();++index)
            unchanged = devices_->itemData(index).toString()==QString::fromStdString(available[index].id) &&
                devices_->itemText(index)==QString::fromStdString(available[index].name);
        if(unchanged)return;
        const auto selected = devices_->currentData().toString();
        const QSignalBlocker blocker(devices_); devices_->clear();
        for(const auto& device:available)devices_->addItem(QString::fromStdString(device.name),QString::fromStdString(device.id));
        const auto previous=devices_->findData(selected);
        devices_->setCurrentIndex(previous>=0?previous:devices_->count()?0:-1);
        // Keep permission independent of hardware availability. The poller
        // sends neutral state while no selected controller can be read.
        selectedDevice_->store(std::make_shared<const std::string>(devices_->currentData().toString().toStdString()));
        Tick();
    };
    connect(refresh, &QPushButton::clicked, this, refreshDevices);
    if(!host) {
        auto* discovery=new QTimer(this);discovery->setInterval(1500);
        connect(discovery,&QTimer::timeout,this,refreshDevices);discovery->start();
    }
    connect(peers_, &QComboBox::currentIndexChanged, this, [this] { if (!host_) Revoke(); else consent_->setChecked(false); });
    connect(devices_, &QComboBox::currentIndexChanged, this, [this] { selectedDevice_->store(std::make_shared<const std::string>(devices_->currentData().toString().toStdString())); });
    connect(capabilities_, &QComboBox::currentIndexChanged, this, [this] { if(host_)consent_->setChecked(false);Tick(); });
    connect(consent_, &QCheckBox::toggled, this, [this](bool checked) { if(checked)actionError_.clear(); if (!checked && !host_) Revoke(); Tick(); });
    if(host)connect(action_, &QPushButton::clicked, this, [this] {
        auto port = port_(); const auto peer = peers_->currentData().toString().toStdString();
        if (!port || peer.empty() || (host_ && !consent_->isChecked())) return;
        const auto caps=uint8_t(capabilities_->currentData().toUInt());
        if ((prepareGrant && !prepareGrant(caps)) || !port->Grant(peer, caps)) {
            actionError_="Selected input is unavailable. Restore the shared window or check the controller driver and slots.";
        }
        consent_->setChecked(false); // Consent applies only to this action/peer.
        Tick();
    });
    auto* timer = new QTimer(this); timer->setInterval(50);
    connect(timer, &QTimer::timeout, this, [this] { Tick(); }); timer->start();
    for(auto* combo:{peers_,devices_,capabilities_}) {combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);combo->setMinimumContentsLength(12);combo->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);}
    qApp->installEventFilter(this);
    if(host) {
        peers_->hide(); capabilities_->hide(); consent_->hide(); action_->hide();
        revoke->hide();
        findChild<QPushButton*>("revokeSelectedController")->hide();
        bool animate=true;
#ifdef _WIN32
        BOOL enabled=TRUE;
        if(SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&enabled,0))animate=enabled;
#endif
        if(animate) {
            auto* pulse=new QTimer(this);pulse->setInterval(650);
            connect(pulse,&QTimer::timeout,this,[this] {
                for(auto* button:findChildren<QPushButton*>("PeerCapability"))if(button->property("pendingRequest").toBool()) {
                    button->setProperty("requestPulse",!button->property("requestPulse").toBool());
                    button->style()->unpolish(button);button->style()->polish(button);button->update();
                }
            });pulse->start();
        }
    } else {
        layout->setSpacing(10);
        peers_->hide();
        consent_->hide();
        refresh->hide();

        capabilities_->addItem("Mouse and controller",input::Mouse|input::Gamepad);
        capabilities_->addItem("Keyboard and controller",input::Keyboard|input::Gamepad);
        capabilities_->addItem("Mouse, keyboard and controller",7);
        capabilities_->addItem("No input",0);
        capabilities_->hide();
        devices_->setPlaceholderText("No controller detected");
        auto* selection=new QWidget;auto* choices=new QHBoxLayout(selection);choices->setContentsMargins(0,0,0,0);choices->setSpacing(6);
        for(const auto& entry:{std::pair{"Mouse",input::Mouse},std::pair{"Keyboard",input::Keyboard},std::pair{"Controller",input::Gamepad}}) {
            QToolButton* button=sharedViewer?new RoomInputChoice(entry.first,selection):new QToolButton(selection);
            button->setProperty("capability",int(entry.second));button->setProperty("inputChoice",true);
            button->setObjectName(QString("select%1Input").arg(entry.first));button->setCheckable(true);
            button->setFocusPolicy(Qt::StrongFocus);
            button->setToolButtonStyle(Qt::ToolButtonIconOnly);button->setIconSize(QSize(22,22));
            button->setMinimumHeight(44);
            button->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
            choices->addWidget(button,1);
            connect(button,&QToolButton::clicked,this,[this,cap=uint8_t(entry.second)]{RequestControl(cap);});
        }
        layout->insertWidget(layout->indexOf(consent_),selection);
        auto* hint=new QLabel("Click an input to request or release control.",this);hint->setObjectName("FormHint");hint->setWordWrap(true);
        layout->insertWidget(layout->indexOf(selection),hint);
        gameMouseMode_=new QCheckBox("Game mouse",this);gameMouseMode_->setObjectName("gameMouseMode");
        gameMouseMode_->setProperty("roomSwitch",true);
        const auto gameHelp=QString("Click the video to lock the cursor. %1 unlocks it and keeps your controls.").arg(kViewerUnlock.keys);
        gameMouseMode_->setToolTip(gameHelp);gameMouseMode_->setAccessibleDescription(gameHelp);
        layout->insertWidget(layout->indexOf(selection)+1,gameMouseMode_);
        auto* gameHint=new QLabel(this);
        gameHint->setObjectName("gameMouseHint");gameHint->setTextFormat(Qt::PlainText);gameHint->setWordWrap(true);
        gameHint->setAlignment(Qt::AlignLeft|Qt::AlignTop);
        gameHint->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        gameHint->setMinimumHeight(gameHint->fontMetrics().lineSpacing()*2);
        layout->insertWidget(layout->indexOf(gameMouseMode_)+1,gameHint);
        auto* shortcuts=new QWidget(this);shortcuts->setObjectName("InputShortcuts");
        auto* shortcutLayout=new QVBoxLayout(shortcuts);shortcutLayout->setContentsMargins(0,0,0,0);shortcutLayout->setSpacing(6);
        auto* divider=new QFrame(shortcuts);divider->setObjectName("SettingsDivider");divider->setFixedHeight(1);shortcutLayout->addWidget(divider);
        auto* shortcutTitle=new QLabel("Keyboard shortcuts",shortcuts);shortcutTitle->setObjectName("InputShortcutsTitle");shortcutLayout->addWidget(shortcutTitle);
        auto shortcut=[&](const ViewerShortcut& binding,const char* name) {
            auto* row=new QHBoxLayout;row->setSpacing(8);
            addShortcut(row,binding,name,true);shortcutLayout->addLayout(row);
        };
        shortcut(kViewerUnlock,"unlockMouseShortcut");
        shortcut(kViewerFullscreen,"fullscreenShortcut");
        shortcut(kViewerRelease,"releaseControlShortcut");
        layout->insertWidget(layout->indexOf(gameHint)+1,shortcuts);
        if(sharedViewer){
            viewerMenu_=new RoomInputMenu(this);viewerMenu_->setObjectName("sharedViewerInputMenu");
            auto* content=new QWidget;auto* body=new QVBoxLayout(content);body->setContentsMargins(8,6,8,8);body->setSpacing(6);
            auto* row=new QHBoxLayout;row->setSpacing(12);body->addLayout(row);
            row->addWidget(selection);row->addWidget(gameMouseMode_);
            auto* line=new QFrame;line->setObjectName("SettingsDivider");line->setFixedHeight(1);body->addWidget(line);
            auto* unlock=new QHBoxLayout;unlock->setSpacing(6);body->addLayout(unlock);
            addShortcut(unlock,kViewerUnlock,"popupUnlockShortcut",false);
            auto* relock=new QLabel("Click the video to lock again.");relock->setObjectName("InputShortcutAction");
            unlock->addStretch();unlock->addWidget(relock);
            auto* hints=new QHBoxLayout;hints->setSpacing(6);body->addLayout(hints);
            addShortcut(hints,kViewerRelease,"popupReleaseShortcut",false);hints->addStretch();
            addShortcut(hints,kViewerFullscreen,"popupFullscreenShortcut",false);
            viewerMenu_->setContent(content);
        }
        connect(gameMouseMode_,&QCheckBox::toggled,this,[this](bool enabled){
            PauseInput();if(video_)video_->setGameMouseMode(enabled);
        });
        capabilities_->setCurrentIndex(capabilities_->findData(0));
        refresh->click();
    }
}
bool RoomGamepadControl::gameMouse() const{return gameMouseMode_ && gameMouseMode_->isChecked();}
void RoomGamepadControl::setGameMouse(bool on){if(gameMouseMode_)gameMouseMode_->setChecked(on);}
bool RoomGamepadControl::changePeerAccess(const QString& id,uint8_t cap,PeerAction action){
    if(!host_ || (cap!=input::Mouse && cap!=input::Keyboard && cap!=input::Gamepad))return false;
    const auto port=port_();const auto room=room_();const auto peer=id.toStdString();
    if(!port || room.phase!=v2::RoomPhase::Active ||
       std::none_of(room.members.begin(),room.members.end(),[&](const auto& m){return !m.host && m.peerId==peer;}))return false;
    const auto states=port->Read();
    for(const auto& state:states)if(state.peer==peer && state.ready && !state.grantPending && !state.revokePending){
        if(action==PeerAction::Deny){if(!(state.requested&cap))return false;port->Deny(peer,cap);return true;}
        const bool removing=action==PeerAction::Revoke;
        if(removing!=bool(state.granted&cap) || (!removing && (action==PeerAction::Allow)!=bool(state.requested&cap)))return false;
        if(!removing && (room.stream.capture.state==media::HostMediaState::SourceUnavailable ||
           input::ExclusiveControlInUse(states,peer,cap)))return false;
        const auto next=uint8_t(removing?(state.granted&~cap):(state.granted|cap));
        if(!next){port->Revoke(peer);return true;}
        if((!removing && prepareGrant && !prepareGrant(next)) || !port->Grant(peer,next)){
            actionError_="This input is unavailable for the shared source.";
            Toast::show(window(),actionError_);return false;
        }
        actionError_.clear();return true;
    }
    return false;
}
RoomGamepadControl::~RoomGamepadControl() {
    qApp->removeEventFilter(this);Revoke();
    if (video_) {
        video_->setRemoteInputHandler({});
        video_->inputCaptureFailed = {};
        video_->gameMouseCaptureStarted = {};
        video_->gameMouseCaptureEnded = {};
    }
}
void RoomGamepadControl::RequestControl(uint8_t capability) {
    const auto port=port_();const auto peer=peers_->currentData().toString().toStdString();
    if(!port || peer.empty())return;
    for(const auto& state:port->Read())if(state.peer==peer) {
        if(state.releasePending&capability){Tick();return;}
        if((state.granted|state.requested)&capability) {
            if(port->Release(peer,capability)) {
                actionError_.clear();
                for(auto held=heldInput_.begin();held!=heldInput_.end();) {
                    const auto kind=held->second.first.kind;
                    if(capability & (kind==input::Kind::Key?input::Keyboard:input::Mouse))held=heldInput_.erase(held);
                    else ++held;
                }
                if(!((state.granted|state.requested)&~capability)) {
                    armed_=false;capturingDesktop_=false;requestedPeer_.clear();heldInput_.clear();poller_.reset();
                    if(video_)video_->setControlCapture(false,false,false);
                    const QSignalBlocker block(consent_);consent_->setChecked(false);
                }
            }
            else actionError_="Update the host to release controls individually. Ctrl+Alt+Shift+Q releases all control.";
            Tick();return;
        }
    }
    if(port->Request(peer,capability)) {
        armed_=true;requestedPeer_=peer;actionError_.clear();
        const QSignalBlocker blocker(consent_);consent_->setChecked(true);
    } else actionError_="Could not send the control request. Try again when the connection is ready.";
    Tick();
}
void RoomGamepadControl::SetVideo(VideoFrameWidget* video) {
    video_=video;
    video_->inputCaptureFailed=[this](const QString& message){Toast::show(window(),message);};
    video_->gameMouseCaptureStarted=[this]{Toast::show(window(),QString("Mouse locked. Press %1 to unlock.").arg(kViewerUnlock.keys),5000);};
    // Once the cursor is free, its physical button releases are local.
    video_->gameMouseCaptureEnded = [this] { ReleaseHeldDesktopInput(input::Mouse); };
    if(gameMouseMode_)video_->setGameMouseMode(gameMouseMode_->isChecked());
    video_->setRemoteInputHandler([this](const auto& value) {
        if(value.kind==RemoteInputKind::ReleaseControl) {Revoke();return;}
        const auto event=MappedInput(value);const auto port=port_();
        if(!event) {
            if(value.kind==RemoteInputKind::MouseButton && !value.pressed) {
                const auto held=heldInput_.find(-1-value.button);
                if(held!=heldInput_.end()) {
                    auto release=held->second.first;release.down=false;
                    if(port && !port->SubmitIfCurrent(requestedPeer_,held->second.second,release))
                        port->RevokeIfCurrent(requestedPeer_,held->second.second);
                    heldInput_.erase(held);
                }
            }
            return;
        }
        if(!port || !armed_ || inputPaused_->load() || !videoAvailable_->load() || requestedPeer_.empty())return;
        // Capture flags can lag the transport by one UI refresh. An event from
        // that interval must not act on, or revoke, the replacement grant.
        const auto permission=capturePermission_;
        const bool transition=event->kind==input::Kind::Key || event->kind==input::Kind::Button || event->kind==input::Kind::RelativeButton;
        // Include the physical scan code (e.g. main Enter vs keypad Enter).
        const int id=event->kind==input::Kind::Key?(int(event->scan)<<8)|event->key:-1-event->button;
        if(transition && (!event->down || value.keyRepeat)){
            const auto held=heldInput_.find(id);
            if(held==heldInput_.end() || held->second.second!=permission)return;
        }
        if(!port->SubmitIfCurrent(requestedPeer_,permission,*event)){
            port->RevokeIfCurrent(requestedPeer_,permission,event->kind==input::Kind::Key?input::Keyboard:input::Mouse);
            return;
        }
        if(transition) {
            if(event->down)heldInput_[id]={*event,permission};else heldInput_.erase(id);
        }
        if(event->kind==input::Kind::Pointer)for(auto& [id,held]:heldInput_)if(held.first.kind==input::Kind::Button){held.first.x=event->x;held.first.y=event->y;}

    });
}
void RoomGamepadControl::RespondToRequest(const QString& peer, uint8_t capability, bool allow) {
    if(auto port=port_())for(const auto& state:port->Read())if(state.peer==peer.toStdString()&&(state.requested&capability)) {
        if(!allow){port->Deny(state.peer,capability);actionError_.clear();}
        else {
            const auto next=uint8_t(state.granted|capability);
            if((prepareGrant&&!prepareGrant(next))||!port->Grant(state.peer,next))actionError_="Requested input is unavailable for this source.";
            else actionError_.clear();
        }
        break;
    }
    Tick();
}
void RoomGamepadControl::SetViewingOnly(bool value) {
    viewingOnly_ = value;
    if(value) PauseInput();
    Tick();
}
void RoomGamepadControl::SetVideoAvailable(bool available) {
    if(host_ || videoAllowed_==available)return;
    videoAllowed_=available;
    Tick();
}
void RoomGamepadControl::Revoke(const QString& explanation) {
    actionError_ = explanation;
    heldInput_.clear();
    armed_ = false; capturingDesktop_ = false; requestedPeer_.clear(); poller_.reset();
    if(video_)video_->setControlCapture(false,false,false);
    if (auto port = port_()) {for(const auto& state:port->Read())blockedPermission_=std::max(blockedPermission_,state.permission);port->Revoke();}
    const QSignalBlocker blocker(consent_); consent_->setChecked(false);
}
void RoomGamepadControl::ReleaseHeldDesktopInput(uint8_t caps) {
    const auto port=port_();
    for(auto it=heldInput_.begin();it!=heldInput_.end();) {
        auto& held=it->second;
        if(!(caps & (held.first.kind==input::Kind::Key ? input::Keyboard : input::Mouse))){++it;continue;}
        held.first.down=false;
        if(port && !port->SubmitIfCurrent(requestedPeer_,held.second,held.first)) {
            port->RevokeIfCurrent(requestedPeer_,held.second);
        }
        it=heldInput_.erase(it);
    }
}
void RoomGamepadControl::PauseInput() {
    inputPaused_->store(true);
    ReleaseHeldDesktopInput(input::Mouse|input::Keyboard);
    capturingDesktop_=false;
    if(video_)video_->setControlCapture(false,false,false);
}
bool RoomGamepadControl::eventFilter(QObject* watched, QEvent* event) {
    if(host_)return QWidget::eventFilter(watched,event);
    const auto* widget=qobject_cast<QWidget*>(watched);
    if(widget && (widget==window() || window()->isAncestorOf(widget)) &&
        (event->type()==QEvent::ShortcutOverride || event->type()==QEvent::KeyPress || event->type()==QEvent::KeyRelease)) {
        const auto* key=static_cast<QKeyEvent*>(event);
        if(key->key()==Qt::Key_F1) {
            const bool press=event->type()==QEvent::KeyPress, up=event->type()==QEvent::KeyRelease;
            // The release and repeats still belong to this shortcut after unlocking,
            // even if Shift was released first. A fresh press starts a new sequence.
            if(press && !key->isAutoRepeat())swallowUnlockKey_=false;
            if(swallowUnlockKey_ || (!up && video_ && video_->gameMouseCaptured() && key->modifiers()==Qt::ShiftModifier)) {
                if(press && !key->isAutoRepeat()) {
                    swallowUnlockKey_=true;
                    video_->releaseGameMouse();
                    Toast::show(window(),"Mouse unlocked. Click the video to lock it again.");
                }
                if(up && !key->isAutoRepeat())swallowUnlockKey_=false;
                event->accept();return true;
            }
        }
        if(event->type()!=QEvent::KeyRelease && key->key()==Qt::Key_Q && (key->modifiers()&(Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier))==
            (Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier)) {
            if(event->type()==QEvent::KeyPress && !key->isAutoRepeat())Revoke();
            event->accept();return true;
        }
    }
    if(widget && (widget==window() || window()->isAncestorOf(widget))) {
        if(event->type()==QEvent::MouseButtonPress)keyboardNavigation_=false;
        else if(event->type()==QEvent::KeyPress) {
            const auto key=static_cast<QKeyEvent*>(event)->key();
            if(key==Qt::Key_Tab || key==Qt::Key_Backtab)keyboardNavigation_=true;
        } else if(event->type()==QEvent::FocusIn && static_cast<QFocusEvent*>(event)->reason()==Qt::MouseFocusReason)
            keyboardNavigation_=false;
    }
    if(auto* button=qobject_cast<QToolButton*>(watched);button && button->property("inputChoice").toBool() && isAncestorOf(button)) {
        if(event->type()==QEvent::FocusIn || event->type()==QEvent::FocusOut) {
            const auto reason=static_cast<QFocusEvent*>(event)->reason();
            // Only actual keyboard navigation should show a focus ring.
            button->setProperty("keyboardFocus",keyboardNavigation_ && event->type()==QEvent::FocusIn &&
                (reason==Qt::TabFocusReason || reason==Qt::BacktabFocusReason || reason==Qt::ShortcutFocusReason));
            button->style()->unpolish(button);button->style()->polish(button);button->update();
        }
    }
    if(viewingOnly_)return QWidget::eventFilter(watched,event);
    if(watched==window()) {
        if(event->type()==QEvent::WindowDeactivate || event->type()==QEvent::Hide)PauseInput();
        else if(event->type()==QEvent::WindowActivate)inputPaused_->store(false);
    }
    const bool videoFocus=video_ && (watched==video_ || video_->isAncestorOf(qobject_cast<QWidget*>(watched)));
    if(videoFocus && event->type()==QEvent::FocusIn)inputPaused_->store(false);
    // FocusIn can clear the pause before this press arrives. Refresh capture
    // now so the first click after changing mode/focus can lock the mouse.
    if(videoFocus && event->type()==QEvent::MouseButtonPress){inputPaused_->store(false);Tick();}
    if(videoFocus && capturingDesktop_ && event->type()==QEvent::FocusOut)
        QTimer::singleShot(0,this,[this] {auto* focus=QApplication::focusWidget();if(video_ && focus!=video_ && !video_->isAncestorOf(focus))PauseInput();});
    return QWidget::eventFilter(watched, event);
}
void RoomGamepadControl::Tick() {
    if(!host_) {
        const bool available=!viewingOnly_ && videoAllowed_ && video_ && video_->hasFreshFrame();
        if(videoAvailable_->exchange(available) && !available) {
            // Release held input before its old mapping is cleared. Preserve
            // focus/consent so fresh presentation can resume the same grant.
            const bool paused=inputPaused_->load();PauseInput();inputPaused_->store(paused);
        }
    }
    const auto port = port_(); const auto states = port ? port->Read() : std::vector<input::Status>{};
    const auto room = room_(); const auto selected = peers_->currentData().toString();
    if(!host_) {
        const auto state=room.stream.remoteShare.state;
        const bool unavailable=state==media::HostShareState::SourceMinimized || state==media::HostShareState::SourceUnavailable;
        if(unavailable && !windowUnavailable_)windowPad_.SuppressHeld();
        windowUnavailable_=unavailable;
    }
    const bool sourceAvailable = room.stream.capture.state != media::HostMediaState::SourceUnavailable;
    if(host_) {
        const auto removing = removingViewer ? removingViewer() : QString{};
        QStringList present;
        for(const auto& member:room.members) if(!member.host) {
            const auto id=QString::fromStdString(member.peerId);present<<id;
            if(!peerCards_.contains(id)) {
                auto* card=new QWidget;card->setObjectName("HostViewerRow");
                auto* body=new QVBoxLayout(card);body->setContentsMargins(0,8,0,12);
                auto* identity=new QHBoxLayout;identity->setSpacing(4);auto* avatar=new QLabel;avatar->setObjectName("PeerAvatar");avatar->setAlignment(Qt::AlignCenter);avatar->setFixedSize(40,40);identity->addWidget(avatar);
                auto* text=new QVBoxLayout; text->setSpacing(2);
                auto* name=new QLabel;name->setObjectName("PeerName");name->setTextFormat(Qt::PlainText);
                name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);text->addWidget(name);
                auto* status=new QLabel;status->setObjectName("PeerControlState");status->setWordWrap(true);text->addWidget(status);identity->addLayout(text,1);body->addLayout(identity);
                auto* buttons=new QHBoxLayout;buttons->setSpacing(4);identity->addLayout(buttons);
                for(const auto& entry: {std::pair{"mouse",input::Mouse},std::pair{"keyboard",input::Keyboard},std::pair{"gamepad",input::Gamepad}}) {
                    auto* button=new QPushButton;button->setObjectName("PeerCapability");button->setCheckable(true);
                    button->setProperty("capability",int(entry.second));button->setProperty("peerId",id);
                    button->setIcon(uiIcon(entry.first));button->setIconSize(QSize(18,18));button->setFixedSize(32,32);buttons->addWidget(button);
                    connect(button,&QPushButton::clicked,this,[this,id,button,cap=uint8_t(entry.second)] {
                        auto port=port_();if(!port)return;
                        const auto states=port->Read();
                        for(const auto& state:states) if(state.peer==id.toStdString()) {
                            if(state.requested&cap) {
                                auto* menu=new RoomMenu(button);menu->setObjectName("PeerRequestMenu");
                                const auto control=cap==input::Mouse?"mouse":cap==input::Keyboard?"keyboard":"controller";
                                auto* allow=menu->addAction(QString("Allow %1").arg(control));allow->setObjectName("allowRequestedControl");
                                allow->setEnabled(!input::ExclusiveControlInUse(states,state.peer,cap));
                                auto* deny=menu->addAction(QString("Deny %1").arg(control));deny->setObjectName("denyRequestedControl");
                                connect(allow,&QAction::triggered,this,[this,id,cap]{RespondToRequest(id,cap,true);});
                                connect(deny,&QAction::triggered,this,[this,id,cap]{RespondToRequest(id,cap,false);});
                                connect(menu,&QMenu::aboutToHide,menu,&QObject::deleteLater);
                                menu->popup(button->mapToGlobal(QPoint(0,button->height()+4)));
                                break;
                            }
                            const auto next=uint8_t(state.granted^cap);
                            if(!next)port->Revoke(state.peer);
                            else if((prepareGrant&&!prepareGrant(next))||!port->Grant(state.peer,next))actionError_="This input is unavailable for the shared source.";
                            else actionError_.clear();
                            break;
                        }
                        Tick();
                    });
                }
                auto* remove = new QPushButton; remove->setObjectName("removeRoomViewer");
                remove->setProperty("peerId",id); remove->setIcon(uiIcon("user-minus"));
                remove->setIconSize(QSize(18,18));remove->setFixedSize(32,32);buttons->addWidget(remove);
                connect(remove,&QPushButton::clicked,this,[this,id] { if(removeViewerRequested)removeViewerRequested(id); });
                peerRows_->addWidget(card);peerCards_.insert(id,card);
            }
            auto* card=peerCards_.value(id);const auto name=QString::fromStdString(member.nickname);
            auto* nameLabel=card->findChild<QLabel*>("PeerName");
            nameLabel->setText(nameLabel->fontMetrics().elidedText(name,Qt::ElideRight,nameLabel->width()));
            nameLabel->setToolTip(QString("<qt>%1</qt>").arg(name.toHtmlEscaped()));nameLabel->setAccessibleName(name);
            card->findChild<QLabel*>("PeerAvatar")->setText(name.left(1).toUpper());
            auto* remove = card->findChild<QPushButton*>("removeRoomViewer");
            remove->setVisible(bool(removeViewerRequested));
            remove->setEnabled(bool(removeViewerRequested) && room.phase==v2::RoomPhase::Active && removing.isEmpty());
            remove->setAccessibleName(QString(removing==id?"Removing %1 from the room":"Remove %1 from the room").arg(name));
            remove->setToolTip(removing==id?"Removing viewer…":"Remove viewer. Disconnect video, audio and remote control. A confirmation follows.");
            auto state=std::find_if(states.begin(),states.end(),[&](const auto& s){return s.peer==member.peerId;});
            const bool ready=state!=states.end()&&state->ready;
            const auto connection=std::find_if(room.stream.connections.begin(),room.stream.connections.end(),
                [&](const auto& value){return value.peerId==member.peerId;});
            const bool failed=connection!=room.stream.connections.end() &&
                (connection->recovery.state==screenshare::media::PeerLifecycleState::Failed ||
                 connection->recovery.state==screenshare::media::PeerLifecycleState::Closed);
            const bool ended=room.phase==v2::RoomPhase::Failed || room.phase==v2::RoomPhase::Stopped;
            card->findChild<QLabel*>("PeerControlState")->setText(ended?"Room ended — start sharing again":!ready?(failed?"Connection failed — leave and rejoin":"Connecting…"):state->grantPending?"Applying control…":state->revokePending?"Releasing control…":state->paused?"Input paused":state->requested?"Requests control":state->granted?"Control granted":
                state->reason==input::Reason::Backend?"Input unavailable — check the shared source or controller":
                state->reason==input::Reason::Ownership?"Selected input is already in use":"Watching");
            QStringList requestedNames;
            if(ready)for(const auto& entry:{std::pair{input::Mouse,"mouse"},std::pair{input::Keyboard,"keyboard"},std::pair{input::Gamepad,"controller"}})if(state->requested&entry.first)requestedNames<<entry.second;
            if(ready && !sourceAvailable)card->findChild<QLabel*>("PeerControlState")->setText("No source");
            else if(!requestedNames.empty())card->findChild<QLabel*>("PeerControlState")->setText("Requests " + requestedNames.join(", "));
            for(auto* button:card->findChildren<QPushButton*>("PeerCapability")) {
                const auto cap=button->property("capability").toUInt();const bool on=ready&&(state->granted&cap);
                const bool waiting=ready&&(state->requested&cap);
                if(button->property("pendingRequest").toBool()!=waiting) {
                    button->setProperty("pendingRequest",waiting);button->setProperty("requestPulse",false);
                    button->style()->unpolish(button);button->style()->polish(button);button->update();
                }
                const bool busy=input::ExclusiveControlInUse(states,member.peerId,uint8_t(cap));
                button->setChecked(on);button->setEnabled(ready&&sourceAvailable&&!state->grantPending&&!state->revokePending && removing!=id && (!busy||waiting));
                const auto control=cap==input::Mouse?"mouse":cap==input::Keyboard?"keyboard":"controller";
                const auto label=waiting?QString("%1 requested %2. Click to allow or deny %2.").arg(name,control):
                    QString("%1 %2 %3 %4").arg(on?"Revoke":"Grant",control,on?"from":"to",name);
                const auto focusHint=room.capture.selected.kind==media::CaptureKind::Window && (cap&(input::Mouse|input::Keyboard))?
                    QString(" Input pauses while the shared window is not focused."):QString{};
                const auto availabilityHint=busy?QString(" This control is in use by another viewer."):
                    !sourceAvailable?QString(" Choose a share source before granting control."):
                    ready && state->paused?QString(" Input paused; permission is kept. Fresh input resumes automatically."):QString{};
                button->setToolTip(label+focusHint+availabilityHint);button->setAccessibleName(label+focusHint+availabilityHint);
            }
        }
        for(const auto& id:peerCards_.keys())if(!present.contains(id))delete peerCards_.take(id);
    }
    QStringList ids;
    for (const auto& state : states) if (state.ready) ids.push_back(QString::fromStdString(state.peer));
    QStringList existing; for (int i = 0; i < peers_->count(); ++i) existing.push_back(peers_->itemData(i).toString());
    if (ids != existing) {
        const QSignalBlocker blocker(peers_); peers_->clear();
        for (const auto& id : ids) {
            QString name;
            for (const auto& member : room.members) if (member.peerId == id.toStdString()) name = QString::fromStdString(member.nickname);
            peers_->addItem(name + " [" + id + "]", id);
        }
        const auto index = peers_->findData(selected); if (index >= 0) peers_->setCurrentIndex(index);
        if (selected != peers_->currentData().toString()) { if (!host_) Revoke(); else consent_->setChecked(false); }
    }
    const auto peer = peers_->currentData().toString().toStdString();
    const auto caps=uint8_t(capabilities_->currentData().toUInt());
    uint8_t granted = 0, requested = 0, releasing = 0; uint64_t permission = 0; input::Reason reason = input::Reason::Unavailable;
    bool pending = false, revoking = false;
    QStringList active;
    diagnostics_->setText("No selected peer observations.");
    for (const auto& state : states) {
        if (state.granted) active << QString::fromStdString(state.peer);
        if (state.peer == peer) {
            granted = state.granted; requested = state.requested; releasing = state.releasePending;
            permission = state.permission; reason = state.reason; pending = state.grantPending; revoking = state.revokePending || releasing;
            auto time = [](auto value) { return value ? QString::number(*value) + " us" : QString("unknown"); };
            diagnostics_->setText(QString("Selected peer: %1\nReason: %2; transport blocked: %3\nQueued transitions: %4; states: %5\nApplied: %6; rejected: %7; coalesced: %8\nLocal queue wait: %9; backend apply: %10\nLocal timings only; not network or input-to-display latency.")
                .arg(QString::fromStdString(state.peer), frontend::InputReason(state.reason), state.transportBlocked ? "yes" : "no")
                .arg(state.reliableQueued).arg(state.stateQueued).arg(state.applied).arg(state.rejected).arg(state.coalesced)
                .arg(time(state.queueWaitUs), time(state.backendApplyUs)));
        }
    }
    if (!host_) {
        if (armed_ && !granted && !requested && !revoking)
            Revoke("Host permission ended. Request fresh permission to resume.");
        // The host's explicit grant is authoritative; asking for another input
        // leaves existing grants and their polling owners in place.
        if(granted && !armed_ && !revoking && permission>blockedPermission_) {
            armed_=true;requestedPeer_=peer;
            const QSignalBlocker block(consent_);consent_->setChecked(true);actionError_.clear();
        }
        if(granted && (!armed_ || requestedPeer_!=peer)){granted=0;}
        if(granted && permission!=capturePermission_) {
            heldInput_.clear(); // The host neutralized the previous permission epoch.
        }
        if (poller_ && poller_->permission() != permission) poller_.reset();
        if (!(granted&input::Gamepad) && poller_) poller_.reset();
        if ((granted & input::Gamepad) && !poller_) {
            poller_ = std::make_unique<input::GamepadPoller>(port, peer, [read = read_, selected=selectedDevice_, paused=inputPaused_, video=videoAvailable_]() -> std::optional<input::Event> {
                input::Event event;event.kind=input::Kind::Pad;
                if(paused->load() || !video->load())return event;
                const auto device=selected->load();
                const auto value=device&&!device->empty()?read(*device):std::optional<RemoteGamepadState>{};
                if(!value)return event; // Keep permission, release held state, and wait for a device.
                event.buttons = value->buttons;
                event.leftTrigger = value->leftTrigger; event.rightTrigger = value->rightTrigger;
                event.axes = {value->thumbLX, value->thumbLY, value->thumbRX, value->thumbRY}; return event;
            });
        }
        if (!granted && poller_) Revoke("Controller input stopped. Check the selected device and request fresh permission.");
        capturingDesktop_=!inputPaused_->load() && videoAvailable_->load() && bool(granted&(input::Mouse|input::Keyboard));
        capturePermission_=capturingDesktop_?permission:0;
        if(video_)video_->setControlCapture(capturingDesktop_,granted&input::Mouse,granted&input::Keyboard);
    }
    if(action_)action_->setEnabled(room.phase == v2::RoomPhase::Active && sourceAvailable && caps && consent_->isChecked() && !peer.empty());
    status_->setText(!actionError_.isEmpty()?actionError_:pending ? "Starting selected input…" : granted ? (host_?"Control active":"Host granted control") :
        reason == input::Reason::Backend ? "Input unavailable. Check the shared source, foreground window, or controller driver and slots." :
        reason == input::Reason::Ownership ? "Selected input is already in use." :
        reason == input::Reason::Backpressure ? "Input stopped because the connection is congested. Request fresh permission to resume." :
        reason == input::Reason::Watchdog ? "Input stopped because updates timed out. Request fresh permission to resume." :
        reason == input::Reason::SourceChanged ? "The shared source changed. Request fresh permission to resume." :
        revoking ? "Waiting for release acknowledgement…" : armed_ || requested ? "Waiting for explicit host permission." :
        !host_ && (caps&input::Gamepad) && devices_->currentData().toString().isEmpty() ? "Controller input will start when a controller is connected." :
        !host_ && !caps ? "Select the controls you want to request." : "Remote input is off.");
    if (!granted && !active.empty()) status_->setText(QString("%1 viewer(s) have control").arg(active.size()));
    if(host_)status_->setVisible(!actionError_.isEmpty());
    else {
        status_->hide();
        const auto mouseState=!gameMouseMode_->isChecked()?QString("Lock the cursor for 3D camera control."):
            !(granted&input::Mouse)?QString("Request mouse access, then click the video."):
            video_ && video_->gameMouseCaptured()?QString("Cursor locked. Press %1 to unlock.").arg(kViewerUnlock.keys):
            QString("Click the video to hide and lock the cursor.");
        const auto controlHint=granted && !videoAvailable_->load()?QString("Remote control paused until video resumes."):
            granted && inputPaused_->load()?QString("Remote control paused. Click the video to resume."):mouseState;
        findChild<QLabel*>("gameMouseHint")->setText(controlHint);
        for(const auto& entry:{std::pair{"Mouse","mouse"},std::pair{"Keyboard","keyboard"},std::pair{"Controller","gamepad"}}) {
            auto* button=findChild<QToolButton*>(QString("select%1Input").arg(entry.first));
            const bool allowed=granted & button->property("capability").toUInt();
            const bool selected=allowed || (requested & button->property("capability").toUInt());
            const bool withdrawing=releasing & button->property("capability").toUInt();
            const QSignalBlocker blocker(button);button->setChecked(selected);
            // Disabling the clicked button moves Qt's focus to the next input,
            // making Keyboard appear highlighted after requesting Mouse.
            button->setEnabled(room.phase==v2::RoomPhase::Active && permission && !peer.empty() && (!revoking || releasing));
            if(!button->property("initialized").toBool() || button->property("granted").toBool()!=allowed || button->property("selected").toBool()!=selected || button->property("withdrawing").toBool()!=withdrawing) {
                button->setIcon(uiIcon(entry.second,allowed?"#8ce4d5":selected?"#efc977":"#a3b5af"));
                button->setProperty("initialized",true);button->setProperty("granted",allowed);button->setProperty("selected",selected);button->setProperty("withdrawing",withdrawing);
                button->setProperty("controlState",withdrawing?"releasing":allowed?"granted":selected?"requested":"off");
                button->style()->unpolish(button);button->style()->polish(button);button->update();
                const auto description=QString("%1: %2").arg(entry.first,withdrawing?"Releasing control":allowed?"Click to release control":selected?"Click to cancel request":"Click to request control");
                button->setAccessibleName(description);
                if(viewerMenu_)static_cast<RoomInputChoice*>(button)->setStatus(withdrawing?"Releasing":allowed?"Active":selected?"Pending":"Request");
                button->setToolTip(entry.first==QStringLiteral("Keyboard")?description+". For window sharing, input pauses while the shared window is not focused.":description);
            }
        }
        const auto notice=status_->text();
        if(notice!=lastNotice_) {
            if(isVisible() && (!actionError_.isEmpty() || granted || armed_ || requested))Toast::show(window(),notice,3500);
            lastNotice_=notice;
        }
    }
}

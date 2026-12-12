#include "ui/PictureInPicture.h"
#include "ui/VideoFrameWidget.h"
#include "ui/RoomGamepadControl.h"
#include "ui/UiStyle.h"
#include "ui/Toast.h"
#include "shared/RoomProfile.h"
#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <algorithm>

namespace {
constexpr int unlockId = 0x5241;
QRegion rounded(QRect rect, int radius) {
    QPainterPath path;
    path.addRoundedRect(QRectF(rect),radius,radius);
    return QRegion(path.toFillPolygon().toPolygon());
}
double ratio(QSize size) {
    return size.isEmpty() ? 16.0/9 : std::clamp(double(size.width())/size.height(),0.55,2.5);
}
}

PictureInPicture::PictureInPicture(RoomProfile* profile, VideoFrameWidget* video, RoomGamepadControl* input,
                                   QBoxLayout* stage, QBoxLayout* dock, QPushButton* mute, QSlider* volume)
    : QWidget(nullptr,Qt::Tool|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint),
      profile_(profile),video_(video),input_(input),stage_(stage),dock_(dock),mute_(mute),volume_(volume) {
    setObjectName("pictureInPicture");
    setWindowTitle("ScreenShare — Picture-in-picture");
    setAttribute(Qt::WA_QuitOnClose,false);
    setMouseTracking(true);
    setStyleSheet(uiStyleSheet()+R"(
        QWidget#pictureInPicture { background: #09110f; }
        QWidget#playerAudio, QLabel#playerName, QPushButton {
            background: #0b1916; color: #edf5f2; border: none; border-radius: 7px; padding: 0;
        }
        QLabel#playerName { font-weight: 600; padding: 0 9px 0 23px; }
        QLabel#playerDot { background: #82e6d0; border-radius: 3px; }
        QPushButton:hover { background: #294c40; }
        QPushButton#playerStop:hover { background: #823e37; }
        QPushButton#playerBack { padding: 0 9px; }
        QPushButton:focus { border: 1px solid #80dfca; }
    )");
    name_=new QLabel(this);
    name_->setObjectName("playerName");
    name_->setTextFormat(Qt::PlainText);
    name_->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* dot=new QLabel(name_);
    dot->setObjectName("playerDot");
    dot->setGeometry(10,12,6,6);
    auto button=[this](const char* id,const char* icon,const char* tip){
        auto* b=new QPushButton(this);
        b->setObjectName(id);
        b->setIcon(uiIcon(icon,"#edf5f2"));
        b->setIconSize({17,17});
        b->setAccessibleName(tip);
        b->setToolTip(tip);
        b->setFixedSize(32,32);
        b->setFocusPolicy(Qt::TabFocus);
        b->setMouseTracking(true);
        return b;
    };
    pass_=button("playerClickThrough","click-through","Click through to apps underneath. Ctrl+Alt+Shift+P unlocks.");
    stop_=button("playerStop","window-close","Stop watching");
    back_=button("playerBack","back-to-room","Back to room");
    back_->setText("Back to room");
    back_->setToolTip({});
    back_->setFixedWidth(back_->sizeHint().width());
    audio_=new QWidget(this);
    audio_->setObjectName("playerAudio");
    audio_->setAttribute(Qt::WA_StyledBackground);
    audioLayout_=new QHBoxLayout(audio_);
    audioLayout_->setContentsMargins(0,0,10,0);
    audioLayout_->setSpacing(4);
    connect(back_,&QPushButton::clicked,this,[this]{returnToRoom();});
    connect(stop_,&QPushButton::clicked,this,&QWidget::close);
    connect(pass_,&QPushButton::clicked,this,[this]{setClickThrough(true);});
    idle_.setSingleShot(true);
    connect(&idle_,&QTimer::timeout,this,[this]{
        if(!dragStart_.isNull() || volume_->isSliderDown() || mute_->isDown() || back_->isDown() ||
           pass_->isDown() || stop_->isDown() || (keyboard_ && isActiveWindow())) {
            idle_.start(1000); return;
        }
        controls_=false;
        layoutControls();
    });
    saveTimer_.setSingleShot(true);
    connect(&saveTimer_,&QTimer::timeout,this,[this]{ save(); });
    auto refit=[this]{
        if(!shell_ || full_ || isMinimized() || isMaximized())return;
        dragStart_={};
        fit(floating_);
        saveTimer_.start(300);
    };
    auto watchScreen=[this,refit](QScreen* display){
        connect(display,&QScreen::availableGeometryChanged,this,refit,Qt::QueuedConnection);
        connect(display,&QScreen::geometryChanged,this,refit,Qt::QueuedConnection);
    };
    for(auto* display:QGuiApplication::screens())watchScreen(display);
    connect(qApp,&QGuiApplication::screenAdded,this,watchScreen);
    connect(qApp,&QGuiApplication::screenRemoved,this,refit,Qt::QueuedConnection);
}
PictureInPicture::~PictureInPicture() {
    qApp->removeEventFilter(this);
    setClickThrough(false);
}
void PictureInPicture::setViewerName(const QString& name) {
    if(displayName_==name)return;
    displayName_=name;
    name_->setToolTip(name.toHtmlEscaped());
    if(isVisible())layoutControls();
}
void PictureInPicture::fit(QRect requested) {
    auto* monitor=requested.isValid()?QGuiApplication::screenAt(requested.center()):nullptr;
    // Mixed scaling can leave gaps in Qt's virtual desktop. Keep a window
    // straddling a gap on the display that still contains most of it.
    if(!monitor && requested.isValid()){
        int best=0;
        for(auto* display:QGuiApplication::screens()){
            const auto overlap=requested.intersected(display->availableGeometry());
            const int visible=overlap.width()*overlap.height();
            if(visible>best){monitor=display;best=visible;}
        }
    }
    if(!monitor)monitor=shell_?shell_->screen():screen();
    if(!monitor)return;
    const auto area=monitor->availableGeometry();
    if(area.isEmpty())return;
    const int limit=qMin(area.width(),int(area.height()*aspect_));
    const int w=qBound(qMin(300,limit),requested.isValid()?requested.width():400,limit);
    QRect next(QPoint(),QSize(w,qRound(w/aspect_)));
    if(requested.isValid())next.moveTopLeft(requested.topLeft());
    else next.moveBottomRight(area.bottomRight()-QPoint(18,18));
    next.moveLeft(qBound(area.left(),next.left(),area.right()+1-next.width()));
    next.moveTop(qBound(area.top(),next.top(),area.bottom()+1-next.height()));
    floating_=next;
    setGeometry(next);
}
void PictureInPicture::syncVideoSize() {
    const auto next=ratio(video_->videoSize());
    if(!shell_ || next==aspect_)return;
    aspect_=next;
    if(!full_){dragStart_={};fit(floating_);}
}
void PictureInPicture::open(QWidget* shell,const QString& name) {
    if(shell_ || !shell)return;
    shell_=shell;
    controls_=false;keyboard_=false;
    // A global shortcut can open the player while the room is already minimized.
    roomState_=shell->windowState() & ~(Qt::WindowActive | Qt::WindowMinimized);
    input_->SetViewingOnly(true);
    setViewerName(name);
    aspect_=ratio(video_->videoSize());
    fit(profile_?profile_->playerGeometry():floating_);
    video_->setParent(this);
    video_->setMinimumSize(0,0);
    video_->setCornerRadius(0);
    video_->setGeometry(rect());
    video_->setMouseTracking(true);
    for(auto* surface:video_->findChildren<QWidget*>())surface->setMouseTracking(true);
    video_->lower();
    video_->show();
    oldMin_=volume_->minimumWidth();oldMax_=volume_->maximumWidth();
    audioLayout_->addWidget(mute_);audioLayout_->addWidget(volume_);
    mute_->setFixedSize(32,32);
    volume_->setFixedHeight(32);
    mute_->show();volume_->show();
    qApp->installEventFilter(this);
    if(!shell->isMinimized())shell->showMinimized();
    show();
    raise();
    setFocus(Qt::OtherFocusReason);
    reveal();
}
void PictureInPicture::save() {
    if(profile_ && floating_.isValid() && profile_->playerGeometry()!=floating_)
        profile_->savePlayerGeometry(floating_);
}
void PictureInPicture::returnToRoom(bool activate) {
    if(!shell_)return;
    qApp->removeEventFilter(this);
    auto* shell=shell_.data();
    shell_.clear();
    setClickThrough(false);
    idle_.stop();saveTimer_.stop();save();
    dragStart_={};
    hide();
    if(full_){full_=false;setWindowState(Qt::WindowNoState);}
    video_->setOverlayExclusion({});
    stage_->addWidget(video_,1);
    video_->setMinimumSize(320,180);
    video_->setMouseTracking(false);
    for(auto* surface:video_->findChildren<QWidget*>())surface->setMouseTracking(false);
    video_->unsetCursor();
    video_->setCornerRadius(8);
    video_->show();
    dock_->insertWidget(0,mute_);dock_->insertWidget(1,volume_);
    mute_->setFixedSize(42,42);
    volume_->setFixedHeight(36);
    volume_->setMinimumWidth(oldMin_);volume_->setMaximumWidth(oldMax_);
    mute_->show();volume_->show();
    input_->SetViewingOnly(false);
    if(shell->isMinimized())shell->setWindowState(roomState_);
    if(activate){shell->raise();shell->activateWindow();}
}
void PictureInPicture::layoutControls() {
    if(!shell_)return;
    const int inset=10;
    stop_->move(width()-inset-32,inset);
    pass_->move(stop_->x()-37,inset);
    const auto text=name_->fontMetrics().elidedText(displayName_,Qt::ElideMiddle,qMax(0,pass_->x()-inset-42));
    name_->setText(text);
    name_->setGeometry(inset,inset,name_->fontMetrics().horizontalAdvance(text)+34,30);
    back_->move(width()-inset-back_->width(),height()-inset-32);
    const int volumeWidth=qBound(48,back_->x()-inset-56,90);
    volume_->setFixedWidth(volumeWidth);
    audio_->setGeometry(inset,back_->y(),volumeWidth+46,32);
    QRegion holes;
    QWidget* widgets[]={name_,audio_,back_,stop_,pass_};
    for(auto* widget:widgets) {
        const bool shown=controls_ && !through_ && (widget!=pass_ || !full_);
        widget->setVisible(shown);
        if(shown)holes+=rounded(widget->geometry(),7);
    }
    // Video is a native D3D child. Clip only the small control surfaces out
    // of it, keeping the swap chain at the full viewport size.
    video_->setOverlayExclusion(holes);
}
void PictureInPicture::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    // Windows can move the window independently of our mouse drag handler.
    if(shell_ && isVisible() && !full_ && !isFullScreen() && !isMaximized() && !isMinimized() &&
       dragStart_.isNull() && floating_!=geometry()) {
        floating_=geometry();
        saveTimer_.start(300);
    }
}
void PictureInPicture::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if(full_)clearMask();else setMask(rounded(rect(),10));
    if(shell_){video_->setGeometry(rect());layoutControls();}
}
void PictureInPicture::reveal() {
    if(through_ || !shell_)return;
    if(!controls_){controls_=true;layoutControls();}
    idle_.start(2000);
}
void PictureInPicture::toggleFull() {
    if(through_)return;
    dragStart_={};
    if(!full_){full_=true;showFullScreen();}
    else {
        // Ignore intermediate Windows moves until the floating state is back.
        showNormal();
        full_=false;
        fit(floating_);
        setMask(rounded(rect(),10));
    }
    layoutControls();reveal();
}
void PictureInPicture::setClickThrough(bool enable) {
    if(enable==through_)return;
    const auto hwnd=reinterpret_cast<HWND>(winId());
    if(enable) {
        if(!IsWindow(hwnd) || !RegisterHotKey(hwnd,unlockId,MOD_CONTROL|MOD_ALT|MOD_SHIFT|MOD_NOREPEAT,'P')) {
            Toast::show(this,"Click-through unavailable. Ctrl+Alt+Shift+P is in use.");
            return;
        }
        const auto flags=GetWindowLongPtrW(hwnd,GWL_EXSTYLE);
        const auto extra=WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE;
        addedStyles_=extra & ~flags;
        SetWindowLongPtrW(hwnd,GWL_EXSTYLE,flags|extra);
        if((GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&extra)!=extra || !SetLayeredWindowAttributes(hwnd,0,255,LWA_ALPHA)) {
            SetWindowLongPtrW(hwnd,GWL_EXSTYLE,flags);
            UnregisterHotKey(hwnd,unlockId);
            Toast::show(this,"Could not enable click-through.");
            return;
        }
        through_=true;
        idle_.stop();controls_=false;layoutControls();
        Toast::show(this,"Ctrl+Alt+Shift+P to unlock",4000);
    } else {
        UnregisterHotKey(hwnd,unlockId);
        SetWindowLongPtrW(hwnd,GWL_EXSTYLE,GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&~addedStyles_);
        through_=false;
        if(auto* hint=findChild<QWidget*>("Toast"))hint->close();
        reveal();
    }
}
bool PictureInPicture::nativeEvent(const QByteArray& type,void* message,qintptr* result) {
    auto* msg=static_cast<MSG*>(message);
    if(msg->message==WM_HOTKEY && msg->wParam==unlockId) {
        setClickThrough(false);*result=0;return true;
    }
    return QWidget::nativeEvent(type,message,result);
}
void PictureInPicture::closeEvent(QCloseEvent* event) {
    event->ignore();
    if(!shell_)return;
    returnToRoom();
    if(stopWatching)stopWatching();
}
bool PictureInPicture::eventFilter(QObject* object,QEvent* event) {
    if(!shell_)return false;
    if(object==shell_ && event->type()==QEvent::WindowStateChange &&
       static_cast<QWindowStateChangeEvent*>(event)->oldState().testFlag(Qt::WindowMinimized) && !shell_->isMinimized()) {
        returnToRoom(false);
        return false;
    }
    auto* widget=qobject_cast<QWidget*>(object);
    if(!widget || widget->window()!=this || through_)return false;
    const auto type=event->type();
    // Moving the video and volume controls out of the room also removes
    // them from the room window's fullscreen shortcut scope.
    if(type==QEvent::ShortcutOverride || type==QEvent::KeyPress || type==QEvent::KeyRelease) {
        auto* key=static_cast<QKeyEvent*>(event);
        constexpr auto mods=Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier;
        if(key->key()==Qt::Key_F && (key->modifiers()&mods)==mods) {
            if(type==QEvent::KeyPress && !key->isAutoRepeat())toggleFull();
            key->accept();
            return true;
        }
    }
    if(type==QEvent::KeyPress) {
        auto* key=static_cast<QKeyEvent*>(event);
        if(key->key()==Qt::Key_Tab || key->key()==Qt::Key_Backtab)keyboard_=true;
        if(key->key()==Qt::Key_Escape) {
            if(!key->isAutoRepeat()){if(full_)toggleFull();else returnToRoom();}
            return true;
        }
        reveal();
    }
    if(type==QEvent::MouseButtonPress || type==QEvent::MouseMove)keyboard_=false;
    if(type==QEvent::Enter || type==QEvent::MouseMove || type==QEvent::MouseButtonPress)reveal();
    if(type==QEvent::MouseButtonRelease && !dragStart_.isNull()) {
        dragStart_={};fit(geometry());saveTimer_.start(300);
        return true;
    }
    if(widget!=this && widget!=video_ && !video_->isAncestorOf(widget))return false;
    if(type!=QEvent::MouseMove && type!=QEvent::MouseButtonPress && type!=QEvent::MouseButtonDblClick)return false;
    auto* mouse=static_cast<QMouseEvent*>(event);
    if(type==QEvent::MouseButtonDblClick && mouse->button()==Qt::LeftButton) {
        toggleFull();return true;
    }
    if(full_)return false;
    const auto global=mouse->globalPosition().toPoint();
    if(dragStart_.isNull()) {
        const auto pos=mapFromGlobal(global);
        edges_={};
        if(pos.x()<8)edges_|=Qt::LeftEdge;
        if(pos.x()>=width()-8)edges_|=Qt::RightEdge;
        if(pos.y()<8)edges_|=Qt::TopEdge;
        if(pos.y()>=height()-8)edges_|=Qt::BottomEdge;
        const bool h=edges_&(Qt::LeftEdge|Qt::RightEdge),v=edges_&(Qt::TopEdge|Qt::BottomEdge);
        const bool diagonal=edges_.testFlag(Qt::TopEdge)==edges_.testFlag(Qt::LeftEdge);
        video_->setCursor(h && v ? (diagonal?Qt::SizeFDiagCursor:Qt::SizeBDiagCursor) :
                          h?Qt::SizeHorCursor:v?Qt::SizeVerCursor:Qt::OpenHandCursor);
        if(type==QEvent::MouseButtonPress && mouse->button()==Qt::LeftButton) {
            setFocus(Qt::MouseFocusReason);
            press_=global;dragStart_=geometry();
            return true;
        }
    } else if(type==QEvent::MouseMove) {
        if(!(mouse->buttons()&Qt::LeftButton)){dragStart_={};return false;}
        auto delta=global-press_;
        auto target=dragStart_;
        if(!edges_)target.translate(delta);
        else {
            const bool left=edges_.testFlag(Qt::LeftEdge),top=edges_.testFlag(Qt::TopEdge);
            const int dx=left?-delta.x():edges_.testFlag(Qt::RightEdge)?delta.x():0;
            const int dy=top?-delta.y():edges_.testFlag(Qt::BottomEdge)?delta.y():0;
            const int change=std::abs(dx)>std::abs(dy*aspect_)?dx:qRound(dy*aspect_);
            const auto area=screen()->availableGeometry();
            const int widthLimit=left?target.right()-area.left()+1:area.right()-target.left()+1;
            const int heightLimit=top?target.bottom()-area.top()+1:area.bottom()-target.top()+1;
            const int w=qBound(300,target.width()+change,qMax(300,qMin(widthLimit,int(heightLimit*aspect_))));
            const auto anchor=target.bottomRight();
            target.setSize({w,qRound(w/aspect_)});
            if(left)target.moveRight(anchor.x());
            if(top)target.moveBottom(anchor.y());
        }
        floating_=target;
        setGeometry(target);
        return true;
    }
    return false;
}

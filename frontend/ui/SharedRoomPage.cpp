#include "SharedRoomPage.h"
#include "HdrPreview.h"
#include "RoomVoiceBar.h"
#include "RoomShareStill.h"
#include "RoomAudienceMenu.h"
#include "SessionSettingsDrawer.h"
#include "SharedRoomPolicyEditor.h"
#include "SourcePickerDialog.h"
#include "UiStyle.h"
#include "Toast.h"
#include "shared/RoomLink.h"
#include "shared/RoomProfile.h"
#include <windows.h>
#include <mmsystem.h>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QScrollArea>
#include <QStackedWidget>
#include <QUuid>
#include <utility>
#include <QTextBoundaryFinder>
#include <QStyle>
#include <QMenu>
#include <QListWidget>
#include <QWidgetAction>
#include <QPainter>
#include <QPainterPath>
#include <QKeyEvent>
#include <QStyleOptionButton>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QPromise>
#include <QThreadPool>
#include "libyuv/convert_argb.h"

using namespace screenshare;

namespace {
void playRoomSound(RoomNotifications::Event event) {
    using Event = RoomNotifications::Event;
    // Keep playback in this process, which shared-source loopback excludes.
    // Use an absolute system path and never fall back to an error beep.
    wchar_t folder[MAX_PATH];
    const auto count = GetWindowsDirectoryW(folder, MAX_PATH);
    if (!count || count >= MAX_PATH) return;
    const wchar_t* file = nullptr;
    switch (event) {
    case Event::Joined: file = L"Windows Pop-up Blocked.wav"; break; // rising pair
    case Event::Left: file = L"Windows Notify.wav"; break; // falling pair
    case Event::Watching: file = L"Windows Information Bar.wav"; break;
    case Event::Control: file = L"Windows Ding.wav"; break;
    default: return;
    }
    const auto path = std::wstring(folder, count) + L"\\Media\\" + file;
    if (!PlaySoundW(path.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT))
        PlaySoundW(L"SystemNotification", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
}
QString taggedName(const QString& name,const QString& id) {
    return name+" · "+id.left(5);
}
QHash<QString,QString> roomLabels(const room::qt::SharedRoomConnection::Roster& roster) {
    QHash<QString,int> counts;
    for(const auto& m:roster.members)++counts[m.name.simplified().toCaseFolded()];
    QHash<QString,QString> labels;
    for(const auto& m:roster.members)
        labels.insert(m.id,counts.value(m.name.simplified().toCaseFolded())>1?taggedName(m.name,m.id):m.name);
    return labels;
}
class MemberName : public QLabel {
public:
    void setName(const QString& name,const QString& suffix={}) {
        if(name_==name && suffix_==suffix)return;
        name_=name;suffix_=suffix;elide();updateGeometry();
    }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(name_+suffix_)+2,QLabel::sizeHint().height()}; }
    QSize minimumSizeHint() const override { return {suffix_.isEmpty()?0:fontMetrics().horizontalAdvance("…"+suffix_)+2,sizeHint().height()}; }
protected:
    void resizeEvent(QResizeEvent* event) override { QLabel::resizeEvent(event); elide(); }
private:
    QString name_,suffix_;
    void elide() {
        // Shorten the nickname first. Keep the room tag and requested control readable.
        const int room=qMax(0,contentsRect().width()-fontMetrics().horizontalAdvance(suffix_)-2);
        setText(fontMetrics().elidedText(name_,Qt::ElideRight,room)+suffix_);
    }
};
// Center the title’s visible letters using the same ink measurements as the badge.
class RoomHeading final : public MemberName {
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);const auto ink=QFontMetricsF(font(),this).tightBoundingRect(text());
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(QPointF(contentsRect().left()-ink.left(),qRound(contentsRect().y()+contentsRect().height()/2.0-ink.center().y())),text());
    }
};
void setFlag(QWidget* widget,const char* property,bool enabled) {
    if (widget->property(property).isValid() && widget->property(property).toBool()==enabled) return;
    widget->setProperty(property,enabled);
    widget->style()->unpolish(widget); widget->style()->polish(widget); widget->update();
}
class DockScreens final : public QWidget {
public:
    std::function<void()> resized;
protected:
    void resizeEvent(QResizeEvent* e) override { QWidget::resizeEvent(e); if(resized) resized(); }
};
class MemberRow final : public QWidget {
public:
    QPushButton* options = new QPushButton;
    QAction* remove;
    MemberName* name = new MemberName;
    QLabel *avatar = new QLabel, *status = new QLabel, *host = new QLabel("Host"), *voice = new QLabel;
    MemberRow() {
        auto* card = new QHBoxLayout(this); card->setContentsMargins(2,5,2,5); card->setSpacing(8);
        avatar->setObjectName("SharedAvatar"); avatar->setFixedSize(32,32); avatar->setAlignment(Qt::AlignCenter); card->addWidget(avatar);
        auto* labels=new QVBoxLayout; labels->setSpacing(1); card->addLayout(labels,1);
        auto* identity=new QHBoxLayout; identity->setSpacing(4); labels->addLayout(identity);
        name->setObjectName("memberName"); name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); identity->addWidget(name,1);
        host->setObjectName("roomHostBadge"); host->setToolTip("The room host manages room settings and can remove people."); identity->addWidget(host);
        status->setObjectName("memberActivity"); labels->addWidget(status);
        for (auto* item : {static_cast<QLabel*>(name),avatar,status}) item->setTextFormat(Qt::PlainText);
        voice->setObjectName("memberVoice");voice->setFixedSize(16,16);voice->hide();card->addWidget(voice);
        options->setObjectName("memberOptions"); options->setIcon(uiIcon("more")); options->setFixedSize(32,32);
        auto* menu=new RoomMenu(options);menu->setObjectName("roomMemberMenu"); remove=menu->addAction(uiIcon("user-minus"),"Remove from room…");
        remove->setObjectName("removeMember"); options->setMenu(menu); card->addWidget(options);
    }
};
QString viewerCountText(int count) {
    return QString("%1 %2").arg(count).arg(count==1?"viewer":"viewers");
}
// Align the visible glyphs with the artwork. A font's line box includes room
// for descenders even when the label contains only digits or capital letters.
void drawIconLabel(QPainter& p,const QRect& rect,const QIcon& icon,QSize size,const QString& text,
                   int gap,Qt::LayoutDirection direction,QIcon::Mode mode=QIcon::Normal) {
    const QRectF ink=QFontMetricsF(p.font(),p.device()).tightBoundingRect(text);
    const int textWidth=qCeil(ink.width());
    const int left=rect.x()+(rect.width()-size.width()-gap-textWidth)/2;
    QRect art(left,rect.y()+(rect.height()-size.height())/2,size.width(),size.height());
    QRect label(left+size.width()+gap,rect.y(),textWidth,rect.height());
    art=QStyle::visualRect(direction,rect,art);label=QStyle::visualRect(direction,rect,label);
    icon.paint(&p,art,Qt::AlignCenter,mode);
    p.drawText(QPointF(label.x()-ink.left(),qRound(rect.y()+rect.height()/2.0-ink.center().y())),text);
}
class IconLabelButton : public QPushButton {
public:
    IconLabelButton(const QString& text,int gap,int inset):QPushButton(text),gap_(gap),inset_(inset) {}
    QSize sizeHint() const override {
        return {iconSize().width()+gap_+fontMetrics().horizontalAdvance(text())+2*inset_,height()};
    }
    QSize minimumSizeHint() const override {return sizeHint();}
protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton opt;initStyleOption(&opt);opt.text.clear();opt.icon={};
        QPainter p(this);style()->drawControl(QStyle::CE_PushButton,&opt,&p,this);
        p.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,QPalette::ButtonText));
        drawIconLabel(p,rect(),icon(),iconSize(),text(),gap_,layoutDirection(),isEnabled()?QIcon::Normal:QIcon::Disabled);
    }
private:
    int gap_,inset_;
};
class AudienceButton final : public IconLabelButton {
public:
    AudienceButton():IconLabelButton({},5,6) {
        setObjectName("roomAudience");setIcon(uiIcon("eye","#b8d9cb"));setIconSize({16,16});setFixedHeight(32);
        access=new RoomAudienceMenu(this);
        connect(this,&QPushButton::clicked,this,[this]{access->showAudience(this);});
        setViewers({},false);
    }
    RoomAudienceMenu* access;
    void setViewers(RoomAudienceMenu::Viewers names,bool known) {
        const auto count=names.size();
        setText(known?QString::number(count):QStringLiteral("–"));
        const auto label=known?viewerCountText(int(count))+" watching your screen":QStringLiteral("Viewer count unavailable");
        setAccessibleName(label);setToolTip(label+" · Manage viewer access");
        access->setViewers(std::move(names),known);
    }
};
class ScreenCard final : public QPushButton {
public:
    static constexpr int Width=80, Height=44;
    QString stream;
    QElapsedTimer sampled;
    QElapsedTimer lastGpuAttempt;
    quint64 previewGeneration=0;
    bool gpuPending=false;
    bool hasRoomStill=false;
    QTimer expiry;
    QPixmap poster;
    QPixmap fallback=uiIcon("display","#a1c1b3").pixmap(18,18);
    QIcon eye=uiIcon("eye","#edf7f1");
    int viewers=-1;
    void clearPreview() {
        ++previewGeneration;expiry.stop(); sampled.invalidate();lastGpuAttempt.invalidate();hasRoomStill=false;poster={};update();
    }
    void setStill(const QImage& image){clearPreview();hasRoomStill=!image.isNull();poster=QPixmap::fromImage(image);update();}
    void preview(const Nv12VideoFrame& frame) {
        if (hasRoomStill || (sampled.isValid() && sampled.elapsed()<4000)) return;
        if(frame.native){
            if(gpuPending || (lastGpuAttempt.isValid() && lastGpuAttempt.elapsed()<4000))return;
            auto native=std::dynamic_pointer_cast<const RetainedRoomGpuFrame>(frame.native);
            if(!native && !frame.hdrP010)return;
            const QSize fit=QSize(frame.width,frame.height).scaled(112,68,Qt::KeepAspectRatio);
            const QSize size(qMax(2,fit.width()&~1),qMax(2,fit.height()&~1));
            auto* work=new QFutureWatcher<QImage>(this);
            connect(work,&QFutureWatcher<QImage>::finished,this,[this,work,generation=previewGeneration]{
                gpuPending=false;const auto image=work->result();work->deleteLater();
                if(generation!=previewGeneration || image.isNull())return;
                poster=QPixmap::fromImage(image);sampled.start();expiry.start(20000);update();
            });
            QPromise<QImage> result;work->setFuture(result.future());gpuPending=true;lastGpuAttempt.start();
            QThreadPool::globalInstance()->start([native=std::move(native),frame,size,result=std::move(result)]() mutable {
                result.start();QImage image;
                try{
                    if(frame.hdrP010) image=HdrPreview(frame,size);
                    else if(auto scaledBuffer=native->thumbnail(size.width(),size.height())){
                        QImage pixels(size,QImage::Format_RGB32);
                        if(!pixels.isNull() && !libyuv::NV12ToARGB(scaledBuffer->DataY(),scaledBuffer->StrideY(),scaledBuffer->DataUV(),scaledBuffer->StrideUV(),
                            pixels.bits(),int(pixels.bytesPerLine()),size.width(),size.height()))image=std::move(pixels);
                    }
                }catch(...){ /* An optional thumbnail must not interrupt playback. */ }
                result.addResult(std::move(image));result.finish();
            });
            return;
        }
        const int w=frame.width,h=frame.height; const auto bytes=frame.pixels();
        if (w<2 || h<2 || w%2 || h%2 || qsizetype(bytes.size())<qsizetype(w)*h*3/2) return;
        const QSize size=QSize(w,h).scaled(112,68,Qt::KeepAspectRatio);
        if (size.isEmpty()) return;
        if (frame.hdrP010) {
            poster=QPixmap::fromImage(HdrPreview(frame,size));
            sampled.start(); expiry.start(20000); update();
            return;
        }
        QImage image(size,QImage::Format_RGB32);
        const auto* uv=bytes.data()+qsizetype(w)*h;
        for (int y=0;y<size.height();++y) {
            auto* line=reinterpret_cast<QRgb*>(image.scanLine(y)); const int sy=y*h/size.height();
            for (int x=0;x<size.width();++x) {
                const int sx=x*w/size.width(), yy=298*std::max(0,int(bytes[qsizetype(sy)*w+sx])-16);
                const auto* chroma=uv+qsizetype(sy/2)*w+(sx&~1); const int u=chroma[0]-128,v=chroma[1]-128;
                const auto clip=[](int value){return std::clamp((value+128)>>8,0,255);};
                line[x]=qRgb(clip(yy+459*v),clip(yy-55*u-136*v),clip(yy+541*u));
            }
        }
        poster=QPixmap::fromImage(image); sampled.start(); expiry.start(20000); update();
    }
    explicit ScreenCard(const QString& peer) {
        setObjectName("watchMember"); setProperty("peer",peer); setCursor(Qt::PointingHandCursor);
        setFixedSize(Width,Height); setCheckable(true);
        expiry.setSingleShot(true); connect(&expiry,&QTimer::timeout,this,[this]{clearPreview();});
    }
protected:
    // Selection follows the active stream, which can change asynchronously.
    void nextCheckState() override {}
    void keyPressEvent(QKeyEvent* event) override {
        if(event->key()==Qt::Key_Left || event->key()==Qt::Key_Right) {
            auto* row=parentWidget()->layout();
            const int step=(event->key()==Qt::Key_Right)==(layoutDirection()==Qt::LeftToRight)?1:-1;
            for(int i=row->indexOf(this)+step;i>=0 && i<row->count();i+=step) {
                auto* next=row->itemAt(i)->widget();
                if(next && next->isVisible() && next->isEnabled()) {next->setFocus(Qt::TabFocusReason);break;}
            }
            event->accept();return;
        }
        QPushButton::keyPressEvent(event);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.setRenderHints(QPainter::Antialiasing|QPainter::SmoothPixmapTransform);
        QRectF box=QRectF(rect()).adjusted(1,1,-1,-1); QPainterPath shape; shape.addRoundedRect(box,6,6);
        if(isChecked() && !property("localShare").toBool()){QPainterPath end;end.addRect(QRectF(box.center().x(),box.top(),box.width()/2,box.height()));shape=shape.united(end);}
        p.setClipPath(shape); p.fillPath(shape,QColor("#253a32"));
        if (!poster.isNull()) {
            QSizeF size=poster.size(); size.scale(box.size(),Qt::KeepAspectRatioByExpanding);
            QRectF target(QPointF(),size); target.moveCenter(box.center()); p.drawPixmap(target,poster,QRectF(poster.rect()));
        } else p.drawPixmap(viewers>=0?width()/2-6:6,3,fallback);
        QLinearGradient shade(0,7,0,height()); shade.setColorAt(0,Qt::transparent); shade.setColorAt(1,QColor(4,12,8,235));
        p.fillPath(shape,shade);
        auto label=font(); label.setPointSizeF(9); label.setWeight(QFont::DemiBold); p.setFont(label);
        p.setPen(isEnabled()?Qt::white:QColor("#c0c8c3"));
        const QRect caption=rect().adjusted(6,0,-5,-3);
        p.drawText(caption,Qt::AlignLeft|Qt::AlignBottom,p.fontMetrics().elidedText(text(),Qt::ElideRight,caption.width()));
        p.setClipping(false);
        if(viewers>=0) {
            const auto count=QString::number(viewers);
            label.setPointSizeF(8.5);p.setFont(label);
            const QRect badge(4,3,25+p.fontMetrics().horizontalAdvance(count),17);
            p.setPen(Qt::NoPen);p.setBrush(QColor(11,25,19,225));p.drawRoundedRect(badge,5,5);
            p.setPen(Qt::white);drawIconLabel(p,badge,eye,{14,14},count,4,layoutDirection());
        }
        if(isChecked()) {
            const QRect mark(width()-19,4,14,14); p.setPen(Qt::NoPen);p.setBrush(QColor("#83e8cf"));p.drawEllipse(mark);
            p.setPen(QPen(QColor("#15382e"),1.6,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            QPainterPath tick;tick.moveTo(mark.x()+3,mark.y()+7);tick.lineTo(mark.x()+6,mark.y()+10);tick.lineTo(mark.x()+11,mark.y()+4);p.drawPath(tick);
        }
        const bool focus=hasFocus() && property("showKeyboardFocus").toBool();
        p.setPen(QPen(focus?Qt::white:isChecked()?QColor("#70ddc8"):underMouse()?QColor("#91afa0"):QColor("#40564a"),
                      focus||isChecked()?2:1)); p.setBrush(Qt::NoBrush); p.drawPath(shape);
    }
};
}

class SharedRoomPage::RemovalDialog final : public SessionPopup {
public:
    const QString peer;
    QLabel* prompt=new QLabel;
    QPushButton* confirm=new QPushButton("Remove");
    RemovalDialog(const QString& id,QWidget* parent):SessionPopup("Remove from room",parent),peer(id){
        setObjectName("roomRemoveConfirmation");setAttribute(Qt::WA_DeleteOnClose);
        prompt->setTextFormat(Qt::PlainText);prompt->setWordWrap(true);body->addWidget(prompt);
        auto* actions=new QHBoxLayout;auto* cancel=new QPushButton("Cancel");
        cancel->setDefault(true);confirm->setAutoDefault(false);confirm->setObjectName("confirmViewerRemoval");
        actions->addStretch();actions->addWidget(cancel);actions->addWidget(confirm);body->addLayout(actions);
        connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
    }
    void sync(const QString& display,bool ready){
        prompt->setText(QString("Remove %1 from this room? Their share and remote control will stop. They can rejoin with the invite link.").arg(display));
        confirm->setEnabled(ready);
        confirm->setToolTip(ready?QString{}:QStringLiteral("Wait for the room to reconnect."));
    }
};

void SharedRoomPage::ConfirmRemoval(const QString& id) {
    if(ending_ || !connection_.Ready() || !CanManageRoom() || id==connection_.self() || !Member(id))return;
    if(removal_ && removal_->isVisible()){removal_->raise();return;}
    auto* dialog=new RemovalDialog(id,this);removal_=dialog;
    connect(dialog,&QDialog::finished,this,[this,dialog]{
        if(removal_==dialog){removal_.clear();SyncVideoOverlay();}
    });
    connect(dialog->confirm,&QPushButton::clicked,dialog,[this,dialog,id]{
        if(ending_ || !connection_.Ready() || !CanManageRoom() || !Member(id))return;
        connection_.Remove(id);dialog->accept();
    });
    Refresh();dialog->open();SyncVideoOverlay();
}

void SharedRoomPage::SyncVideoOverlay() {
    if(viewer_)viewer_->setVideoOverlay(removal_ && removal_->isVisible()?removal_->visiblePanel():settingsDrawer_->visiblePanel());
}

SharedRoomPage::SharedRoomPage(RoomSessionConfig config, QtRoomSession::Factory factory, bool loopback, bool enumerate, RoomProfile* profile)
    : defaults_(std::move(config)), factory_(std::move(factory)), loopback_(loopback), enumerate_(enumerate),
      profile_(profile), connection_(loopback) {
    setObjectName("SessionDashboard"); setAttribute(Qt::WA_StyledBackground); setWindowTitle("ScreenShare — Room");
    auto* page = new QVBoxLayout(this); UiSpacing::applyPage(page);
    auto* bar = new QWidget; bar->setObjectName("sharedRoomHeader");
    auto* header = new QHBoxLayout(bar); header->setContentsMargins(0,0,0,0); page->addWidget(bar);
    auto* title=new RoomHeading; title_=title; title->setName("Joining room…"); title_->setObjectName("SessionTitle"); title_->setTextFormat(Qt::PlainText);
    header->setSpacing(12); header->addWidget(title_,0,Qt::AlignVCenter);
    peopleButton_=new IconLabelButton({},6,9);peopleButton_->setObjectName("toggleSharedRoomPeople");
    peopleButton_->setCheckable(true);peopleButton_->setFixedHeight(30);peopleButton_->setIconSize({14,14});
    peopleButton_->setLayoutDirection(Qt::RightToLeft);header->addWidget(peopleButton_,0,Qt::AlignVCenter);header->addStretch(1);peopleButton_->hide();
    connect(peopleButton_,&QPushButton::clicked,this,[this](bool checked){peopleExpanded_=checked;LayoutPeople();});
    requestBar_=new QWidget;auto* requestRow=new QHBoxLayout(requestBar_);requestRow->setContentsMargins(0,0,0,0);requestRow->setSpacing(6);
    requestLabel_=new MemberName;requestLabel_->setObjectName("roomInputRequest");requestLabel_->setTextFormat(Qt::PlainText);requestRow->addWidget(requestLabel_,1);
    allowRequest_=new QPushButton("Allow");allowRequest_->setObjectName("allowRoomInput");
    denyRequest_=new QPushButton("Deny");denyRequest_->setObjectName("denyRoomInput");
    requestRow->addWidget(allowRequest_);requestRow->addWidget(denyRequest_);header->addWidget(requestBar_);requestBar_->hide();
    voice_=new RoomVoiceBar(connection_,loopback_,!profile_ || profile_->showVoice());
    if (profile_) {
        voice_->setInputDevice(profile_->deviceKey(RoomProfile::Device::Microphone));
        voice_->setNoiseSuppression(profile_->noiseSuppression());
    }
    header->addWidget(voice_,0,Qt::AlignVCenter);
    voice_->indicatorsChanged=[this]{RefreshVoiceIndicators();};
    voice_->canJoin=[this]{
        if (!publisher_) return true;
        const auto& session=publisher_->session();
        const auto kind=session.status().audio.selected.kind;
        if (!session.audioPending() && (kind==media::AudioKind::None || kind==media::AudioKind::SharedSource)) return true;
        Toast::show(window(),"Choose Shared source audio or No shared audio before joining voice.");
        return false;
    };
    for(auto* action:{allowRequest_,denyRequest_})connect(action,&QPushButton::clicked,this,[this,action]{
        // The prompt stays still while pressed. A rename must require a fresh approval.
        const auto currentName=static_cast<AudienceButton*>(audience_)->access->nameFor(requestedPeer_);
        if(publisher_ && !ending_ && (action==denyRequest_ || (!currentName.isEmpty() && currentName==requestedName_))){
            publisher_->inputControls()->changePeerAccess(requestedPeer_,requestedInput_,
                action==allowRequest_?RoomGamepadControl::PeerAction::Allow:RoomGamepadControl::PeerAction::Deny);
        }
        UpdateInputRequest();
    });
    bottom_=new QWidget; bottom_->setObjectName("roomActionBar");
    auto* dock=new QHBoxLayout(bottom_); dock->setContentsMargins(7,5,7,5); dock->setSpacing(6);
    shareTile_=new QWidget; shareTile_->setObjectName("roomLocalShareTile");shareTile_->setAttribute(Qt::WA_StyledBackground);
    shareTile_->setFixedHeight(44);dock->addWidget(shareTile_);
    auto* own=new QHBoxLayout(shareTile_); own->setContentsMargins(2,2,2,2);own->setSpacing(0);
    share_=new IconLabelButton("Share screen",8,10); share_->setObjectName("shareRoomScreen"); share_->setFixedHeight(40); own->addWidget(share_);
    audience_=new AudienceButton;own->addWidget(audience_);audience_->hide();
    static_cast<AudienceButton*>(audience_)->access->publisher=[this]{return publisher_ && publisher_->isEnabled() && !ending_?publisher_.get():nullptr;};
    shareDivider_=new QWidget;shareDivider_->setObjectName("shareTileDivider");shareDivider_->setFixedSize(1,20);
    own->addWidget(shareDivider_,0,Qt::AlignVCenter);shareDivider_->hide();
    stopShare_=new QPushButton;stopShare_->setObjectName("stopSharedScreen");stopShare_->setFixedSize(36,40);
    stopShare_->setIcon(uiIcon("stop","#efb0a6"));stopShare_->setIconSize({18,18});
    stopShare_->setAccessibleName("Stop sharing");stopShare_->setToolTip("Stop sharing");
    own->addWidget(stopShare_);stopShare_->hide();
    connect(stopShare_,&QPushButton::clicked,this,[this]{
        if(publisher_ && publisher_->isEnabled()){publisher_->setEnabled(false);stopShare_->setEnabled(false);publisher_->close();}
    });
    auto* strip=new DockScreens; streamPanel_=strip; strip->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    strip->setMinimumWidth(46); strip->setFixedHeight(44); dock->addWidget(strip,1);
    screens_=new QHBoxLayout(strip); screens_->setSizeConstraint(QLayout::SetNoConstraint); screens_->setContentsMargins(0,0,0,0);
    screens_->setSpacing(0); screenPicker_=new QPushButton; screenPicker_->setObjectName("roomScreenPicker");
    screenPicker_->setIcon(uiIcon("display")); screenPicker_->setFixedHeight(44); screens_->addWidget(screenPicker_); screens_->addStretch();
    inputChevron_=new QPushButton(strip);inputChevron_->setObjectName("screenInputChevron");inputChevron_->setFixedSize(30,44);
    inputChevron_->setCheckable(true);inputChevron_->setAccessibleDescription("Open or close input controls for the selected screen.");
    inputChevron_->setIcon(uiIcon("chevron-up"));inputChevron_->setIconSize({16,16});inputChevron_->hide();
    connect(inputChevron_,&QPushButton::clicked,this,[this]{
        if(viewer_ && viewer_->isEnabled() && viewer_.get()==stage_->currentWidget() && !ending_)
            viewer_->inputControls()->viewerMenu()->openAbove(inputChevron_);
    });
    auto* choices=new RoomMenu(screenPicker_); screenPicker_->setMenu(choices); screenPicker_->hide();
    connect(choices,&QMenu::aboutToShow,this,[this,choices]{choices->clear();SyncScreenChoices();});
    connect(choices,&QMenu::aboutToHide,this,[this]{QTimer::singleShot(0,this,[this]{LayoutScreens();});});
    strip->resized=[this]{LayoutScreens();};
    settings_=new QPushButton;settings_->setObjectName("openSessionSettings");settings_->setIcon(uiIcon("settings"));
    settings_->setAccessibleName("Session settings");settings_->setToolTip("Session settings");settings_->setFixedSize(42,42);settings_->hide();
    mediaActions_=new QStackedWidget; mediaActions_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);
    dock->addWidget(mediaActions_); mediaActions_->hide();
    dock->addWidget(settings_);
    invite_=new QPushButton; invite_->setObjectName("copySharedRoomInvite"); invite_->setIcon(uiIcon("link")); invite_->setFixedSize(42,42);
    invite_->setAccessibleName("Copy invite link"); invite_->setToolTip("Copy invite link"); dock->addWidget(invite_);
    settingsDrawer_=new SessionSettingsDrawer(this,"Session settings");settingsDrawer_->tabs->setTabBarAutoHide(true);
    settingsDrawer_->panelChanged=[this](QWidget* panel){
        SyncVideoOverlay();
        if(!panel)for(auto* stream:{viewer_.get(),publisher_.get()})if(stream)stream->leaveSharedDetails(false);
    };
    settingsDrawer_->backInPage=[this]{
        for(auto* stream:{viewer_.get(),publisher_.get()})
            if(stream && stream->sharedSettingsPage()==settingsDrawer_->tabs->currentWidget())return stream->leaveSharedDetails(true);
        return false;
    };
    roomPolicy_=new SharedRoomPolicyEditor(this);
    roomPolicy_->submit=[this](const QString& name,bool listed,int limit,qint64 revision){
        if(ending_ || !connection_.Ready() || !CanManageRoom())return;
        connection_.SetPolicy(name,listed,limit,revision);settingsDrawer_->dismiss();
    };
    connect(settings_,&QPushButton::clicked,this,[this]{
        if(CanManageRoom())roomPolicy_->sync(roster_,true);
        auto* current=dynamic_cast<RoomSessionWindow*>(stage_->currentWidget());
        settingsDrawer_->tabs->setCurrentWidget(current?current->sharedSettingsPage():roomPolicy_);
        settingsDrawer_->open();
    });
    connection_.policyConflict = [this]{ Toast::show(window(),"Room settings changed. Reopen settings to review them."); };
    auto* leave = new QPushButton; leave->setFixedSize(42,42); leave->setIcon(uiIcon("leave","#efa99c")); leave->setObjectName("leaveSharedRoom"); leave->setAccessibleName("Leave room"); leave->setToolTip("Leave room"); dock->addWidget(leave);
    for (auto* btn:{share_,invite_,settings_,leave})btn->setIconSize(QSize(18,18));
    connect(leave,&QPushButton::clicked,this,[this]{ leftByUser_ = true; close(); });
    connect(invite_,&QPushButton::clicked,this,[this]{
        QApplication::clipboard()->setText(MakeRoomLink(connection_.room())); Toast::show(window(),"Room invite copied.");
    });
    connect(share_,&QPushButton::clicked,this,[this]{ChooseSource(bool(publisher_));});
    columns_ = new QBoxLayout(QBoxLayout::LeftToRight); columns_->setSpacing(12); page->addLayout(columns_,1);
    people_ = new QScrollArea; people_->setFrameShape(QFrame::NoFrame); people_->setWidgetResizable(true);
    people_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); people_->setObjectName("SessionControlsScroll");
    auto* panel = new QWidget; panel->setObjectName("SessionCard"); rows_ = new QVBoxLayout(panel);
    rows_->setContentsMargins(12,12,12,12); rows_->setSpacing(6);
    peopleHeading_=new QLabel("People"); peopleHeading_->setObjectName("SectionHeading"); rows_->addWidget(peopleHeading_); rows_->addStretch();
    people_->setWidget(panel); columns_->addWidget(people_);
    stage_=new QStackedWidget; columns_->addWidget(stage_,1);
    auto* idle=new QWidget; idle->setObjectName("SessionCard"); auto* center=new QVBoxLayout(idle);
    center->setSpacing(12); center->addStretch();
    auto* idleIcon=new QLabel; idleIcon->setPixmap(uiIcon("display","#79988a").pixmap(32,32)); center->addWidget(idleIcon,0,Qt::AlignCenter);
    empty_=new QLabel("Joining room…"); empty_->setObjectName("roomEmptyTitle"); empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true); center->addWidget(empty_); center->addStretch(); emptyPage_=idle; stage_->addWidget(idle);
    notice_ = new QLabel; notice_->setTextFormat(Qt::PlainText); notice_->setWordWrap(true); page->addWidget(notice_); notice_->hide();
    page->addWidget(bottom_);
    share_->setEnabled(false); invite_->setEnabled(false);
    notifications_.enabled = [this] {
        return !ending_ && connection_.Ready() && profile_ && profile_->roomSounds();
    };
    if (!loopback_) notifications_.play = playRoomSound;
    connection_.changed = [this](const auto& roster){
        QSet<QString> others;
        // Reconnecting members keep their seat until an actual departure.
        for (const auto& member : roster.members)
            if (member.id != connection_.self()) others.insert(member.id);
        notifications_.roster(std::move(others), !entered_ || notice_->property("reconnecting").toBool());
        previewSeats_.clear();for(const auto& m:roster.members)if(m.connected && m.previewSeat)previewSeats_.insert(m.previewSeat);
        roster_ = roster; static_cast<MemberName*>(title_)->setName(roster.name); title_->setToolTip(roster.name.toHtmlEscaped());
        // A non-viewer joining, leaving or renaming can disambiguate a current
        // viewer even when the publisher's media roster doesn't change.
        auto labels=roomLabels(roster);
        if(memberLabels_!=labels){
            memberLabels_=std::move(labels);
            if(publisher_){
                UpdateAudience(publisher_->session().status());
                UpdateInputRequest();
            }
        }
        voice_->sync(roster_,memberLabels_);
        if (notice_->property("reconnecting").toBool()) { notice_->hide(); notice_->setProperty("reconnecting",false); }
        if (viewer_) {
            const auto* member = Member(watching_);
            if (!member || member->stream != watchStream_) RetireViewer();
        }
        Refresh();
        if (!entered_) { entered_ = true; if (admitted) admitted(); }
        QSet<QString> present;
        for(const auto& m:roster_.members)if(!m.stream.isEmpty())present.insert(m.stream);
        skippedStreams_.intersect(present);
        stoppedStreams_.intersect(present);
        WatchOnlyScreen();
    };
    connection_.reconnecting = [this] {
        voice_->disconnectVoice();
        for(auto* widget:streamCards_)static_cast<ScreenCard*>(widget)->clearPreview();
        notice_->setProperty("reconnecting",true); notice_->setText("Reconnecting to the room…"); notice_->show(); Refresh();
    };
    connection_.ended = [this](Error error,const QString& notice){ End(error,notice); };
    room::qt::RoomAdmission::Request request;
    const auto& options = defaults_.room;
    request.origin = QUrl(QString::fromStdString(options.origin)); request.create = options.host;
    request.roomId = QString::fromStdString(options.roomId); request.nickname = QString::fromStdString(options.nickname);
    request.name = QString::fromStdString(options.name); request.password = QString::fromStdString(options.password);
    request.viewerLimit = options.viewerLimit; request.visibility = options.publicRoom ? "public" : "unlisted";
    connection_.previewReceived=[this](const QString& peer,const QString& stream,int w,int h,const QByteArray& rgb){
        const auto* m=Member(peer);
        auto* card=static_cast<ScreenCard*>(streamCards_.value(peer));
        if(!ending_ && m && m->connected && m->live && card && card->stream==stream && m->stream==stream)
            card->setStill(w?QImage(reinterpret_cast<const uchar*>(rgb.constData()),w,h,3*w,QImage::Format_RGB888).copy():QImage{});
    };
    connection_.Start(std::move(request)); defaults_.room.password.clear();
}
const SharedRoomPage::Connection::Member* SharedRoomPage::Member(const QString& id) const {
    for (const auto& member : roster_.members) if (member.id == id) return &member;
    return nullptr;
}
void SharedRoomPage::setVoiceVisible(bool show) { voice_->setPreference(show); }
void SharedRoomPage::setInputDevice(const QByteArray& key) { voice_->setInputDevice(key); }
void SharedRoomPage::setVoiceOutputDevice(const QString& id) { voice_->setOutputDevice(id.toStdWString()); }
std::shared_ptr<media::RoomEchoReference> SharedRoomPage::micTestEcho() const { return voice_->echoReference(); }
void SharedRoomPage::setNoiseSuppression(media::NoiseSuppression level) { voice_->setNoiseSuppression(level); }
QString SharedRoomPage::setMicTestActive(bool active, bool restore) {
    if (active && publisher_) {
        const auto& session = publisher_->session();
        const auto source = session.status().audio.selected.kind;
        if (session.audioPending() || (source != media::AudioKind::None && source != media::AudioKind::SharedSource))
            return "Choose Shared source audio or No shared audio before testing your microphone.";
    }
    voice_->setTesting(active, restore);
    return {};
}
void SharedRoomPage::setOutputDevice(const QString& id, const QString& name) {
    defaults_.media.playbackDeviceId = id.toStdWString();
    if (viewer_) viewer_->setOutputDevice(id,name);
}
void SharedRoomPage::shortcut(GlobalShortcuts::Action action, bool pressed) {
    if (!pressed) {
        if (action == GlobalShortcuts::Talk) voice_->holdToTalk(false);
        return;
    }
    if (ending_ || !entered_ || !connection_.Ready() || !isEnabled()) return;
    // Windows also delivers registered shortcuts for injected keystrokes.
    // A remote keyboard grant must never authorize global room commands.
    if (publisher_) {
        if (auto port = publisher_->session().input()) {
            for (const auto& peer : port->Read())
                if ((peer.granted & input::Keyboard) || peer.grantPending) return;
        }
    }
    if (action == GlobalShortcuts::Talk) return voice_->holdToTalk(true);
    if (action == GlobalShortcuts::Microphone) return voice_->toggleMic();
    if (action == GlobalShortcuts::Playback) {
        if (viewer_) viewer_->togglePlaybackMute();
        return;
    }
    if (action == GlobalShortcuts::Share && publisher_) {
        stopShare_->click();
        return;
    }
    if (!isVisible() || fullscreen_ || settingsDrawer_->isVisible() || QApplication::activeModalWidget()) return;
    for (auto* popup : findChildren<QDialog*>())
        if (popup->isVisible()) return;
    if (action == GlobalShortcuts::Player && viewer_ && stage_->currentWidget() == viewer_.get()) {
        viewer_->togglePlayer();
    } else if (action == GlobalShortcuts::Share && share_->isEnabled()) {
        // Always require a fresh source selection. Never share the last display silently.
        if (viewer_) viewer_->restorePlayer();
        auto* shell = window();
        shell->setWindowState(shell->windowState() & ~Qt::WindowMinimized);
        shell->raise();
        shell->activateWindow();
        ChooseSource();
    }
}
void SharedRoomPage::RefreshVoiceIndicators() {
    for(const auto& member:roster_.members){
        auto* row=static_cast<MemberRow*>(memberRows_.value(member.id));
        if(!row)continue;
        const auto state=voice_->indicator(member.voice);
        const auto previous=row->voice->accessibleName();
        if(previous==state)continue;
        row->voice->setAccessibleName(state);row->voice->setToolTip(state);
        row->voice->setVisible(!state.isEmpty());
        const bool speaking=state=="Speaking";
        setFlag(row->avatar,"speaking",speaking);
        if(state.isEmpty())continue;
        // Speech changes the avatar ring and accessible status only.
        const bool micOn=speaking || state=="Mic on";
        if(micOn && (previous=="Speaking" || previous=="Mic on"))continue;
        const auto icon=micOn?"mic":state=="Connecting"?"headphones":"mic-off";
        const auto color=state=="Voice unavailable"?"#ffafa1":"#b2c6be";
        row->voice->setPixmap(uiIcon(icon,color).pixmap(16,16));
    }
}
void SharedRoomPage::Refresh() {
    const bool ready = connection_.Ready() && !ending_;
    if(viewer_)viewer_->setWatchedName(memberLabels_.value(watching_));
    if(removal_ && (!Member(removal_->peer) || !CanManageRoom()))removal_->reject();
    invite_->setEnabled(ready); share_->setEnabled(publisher_ ? CanEditShare() : ready);
    SyncSettings();
    share_->setText(publisher_ ? "Your screen" : "Share screen");
    share_->setAccessibleName(share_->text());share_->setToolTip(publisher_?"Change shared screen or audio":"Share a display or window");
    share_->setAccessibleDescription(share_->toolTip());
    share_->setIcon(uiIcon("display","#83e8db"));
    setFlag(shareTile_,"liveShare",bool(publisher_));
    shareDivider_->setVisible(bool(publisher_));
    audience_->setVisible(bool(publisher_));
    stopShare_->setVisible(bool(publisher_));stopShare_->setEnabled(publisher_ && publisher_->isEnabled() && !ending_);
    for (const auto& id : memberRows_.keys()) if (!Member(id)) delete memberRows_.take(id);
    for (const auto& id : streamCards_.keys()) {
        const auto* member=Member(id);
        if (!member || member->stream.isEmpty() || (id==connection_.self() && !publisher_)) delete streamCards_.take(id);
    }
    int live=0;
    for (const auto& m : roster_.members) {
        const bool self = m.id == connection_.self();
        auto* row = static_cast<MemberRow*>(memberRows_.value(m.id));
        if (!row) {
            row = new MemberRow; row->setProperty("peer",m.id);
            connect(row->remove,&QAction::triggered,this,[this,id=m.id]{ConfirmRemoval(id);});
            memberRows_.insert(m.id,row); rows_->insertWidget(rows_->count()-1,row);
        }
        QString display = memberLabels_.value(m.id);
        if (self) display += " (you)";
        if(removal_ && removal_->peer==m.id)removal_->sync(display,ready);
        const bool current = self ? publisher_ && stage_->currentWidget()==publisher_.get() :
            viewer_ && viewer_->isEnabled() && watching_ == m.id && watchStream_==m.stream && stage_->currentWidget() == viewer_.get();
        const bool switching=!self && viewer_ && !viewer_->isEnabled() && pendingPeer_==m.id && pendingStream_==m.stream;
        const bool host=m.id==roster_.moderator;
        const bool away=!m.connected || (!m.live && !m.stream.isEmpty());
        row->name->setName(m.name,display.mid(m.name.size())); row->name->setToolTip(display.toHtmlEscaped()); row->host->setVisible(host);
        QTextBoundaryFinder boundary(QTextBoundaryFinder::Grapheme,m.name);
        row->avatar->setText(m.name.left(boundary.toNextBoundary()).toUpper());
        const bool liveShare=m.live && !away;
        const QString activity=away ? QStringLiteral("Reconnecting…") : liveShare ? QStringLiteral("Sharing screen") :
            m.voice && voice_->active() ? QStringLiteral("In voice") : QStringLiteral("In room");
        row->status->setText(liveShare ? QStringLiteral("●\u00a0Live") : activity);
        row->status->setAccessibleName(activity);row->status->setToolTip(activity);
        setFlag(row->status,"live",liveShare);
        row->options->setVisible(!self && roster_.moderator==connection_.self()); row->options->setEnabled(ready);
        row->options->setAccessibleName("Member options for "+display); row->options->setToolTip(row->options->accessibleName().toHtmlEscaped());
        if (m.stream.isEmpty()) continue;
        if (m.live) ++live;
        if (self && !publisher_) continue;
        auto* card=static_cast<ScreenCard*>(streamCards_.value(m.id));
        if (!card) {
            card=new ScreenCard(m.id);card->setProperty("localShare",self);
            streamCards_.insert(m.id,card); screens_->insertWidget(self?1:screens_->count()-1,card);
            connect(card,&QPushButton::clicked,this,[this,id=m.id,card]{SelectScreen(id,card->stream);});
        }
        if (card->stream!=m.stream || (away && (card->hasRoomStill || card->sampled.isValid() || card->gpuPending))) { card->stream=m.stream; card->clearPreview(); }
        const auto action=self ? QStringLiteral("Preview your screen") : (switching ? QStringLiteral("Switching to ") : current ? QStringLiteral("Stop watching ") : QStringLiteral("Watch "))+display;
        card->setText(self ? QStringLiteral("You") : display);card->setChecked(current || switching);
        if(card->viewers!=m.viewers) {card->viewers=m.viewers;card->update();}
        const QString audience=m.viewers<0?QString{}:" · "+viewerCountText(m.viewers);
        card->setAccessibleName(action); card->setAccessibleDescription(QString(away?"Reconnecting":switching?"Switching":current?"Watching":"Live")+audience);
        card->setToolTip(((away?display+" is reconnecting":action)+audience).toHtmlEscaped());
        card->setEnabled(self?publisher_->isEnabled() && !ending_:current || (ready && m.live));
    }
    RefreshVoiceIndicators();
    empty_->setText(live ? "Choose a screen below to watch" : "No one is sharing yet");
    const int online=int(std::count_if(roster_.members.begin(),roster_.members.end(),[](const auto& m){return m.connected;}));
    peopleButton_->setText(QString("%1 online").arg(online));peopleButton_->setVisible(entered_ || ready);
    peopleHeading_->setText(QString("People (%1)").arg(roster_.members.size())); LayoutPeople();
    if(screenPicker_->menu()->isVisible())SyncScreenChoices();
}
bool SharedRoomPage::CanEditShare() const {
    return !ending_ && publisher_ && publisher_->isEnabled() && !publisher_->session().capturePending() &&
        !publisher_->session().audioPending() && publisher_->session().status().phase==v2::RoomPhase::Active;
}
void SharedRoomPage::ChooseSource(bool replacing) {
    if (ending_ || (replacing ? !CanEditShare() : publisher_ || !connection_.Ready())) return;
    if (auto* existing=findChild<QDialog*>("SourcePickerDialog");existing && existing->isVisible()) {existing->raise();return;}
    const QPointer<RoomSessionWindow> owner=publisher_.get();
    const auto current=owner?owner->session().status().capture.selected:media::CaptureSelection{};
    const bool different=owner && owner->session().status().stream.capture.state!=media::HostMediaState::SourceUnavailable;
    const bool audioOn=owner ? owner->session().status().audio.selected.kind!=media::AudioKind::None :
        (profile_ ? profile_->includeAudio() : defaults_.media.audio.source!=AudioCaptureSource::None);
    auto* picker=new SourcePickerDialog(current,enumerate_,this,replacing?"Edit your share":"Share screen",
        replacing?"Save changes":"Share",different,audioOn);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    // A native video surface would otherwise paint over the in-page picker.
    // The viewer session remains subscribed and decoding throughout.
    if (auto* video=viewer_?viewer_->findChild<QWidget*>("roomVideo"):nullptr;video && video->isVisible()) {
        video->hide();connect(picker,&QDialog::finished,video,[video]{video->show();});
    }
    if(owner) connect(owner,&QObject::destroyed,picker,&QDialog::reject);
    connect(picker,&QDialog::finished,this,[this]{QTimer::singleShot(0,this,[this]{WatchOnlyScreen();});});
    picker->chosen = [this,owner,replacing,picker](media::CaptureSelection source){
        if (ending_) return;
        if (replacing) {
            if (!owner || owner!=publisher_.get() || !owner->isEnabled()) return;
            auto& session=owner->session();
            const auto status=session.status();
            if(status.phase!=v2::RoomPhase::Active || session.capturePending() || session.audioPending())return;
            const auto& old=status.capture.selected;
            const bool change=old.kind!=source.kind || (source.kind==media::CaptureKind::Window ?
                old.window!=source.window : old.display!=source.display) || status.stream.capture.state==media::HostMediaState::SourceUnavailable;
            const bool wasOn=status.audio.selected.kind!=media::AudioKind::None;
            if(change)if(auto port=session.input())port->SetSourceEditPending(true);
            // Mute before switching targets. Enable audio only after switching successfully.
            if(wasOn && !picker->includesAudio()) {
                if(change)captureAfterMute_=source;
                session.switchAudio({media::AudioKind::None});
            } else if(change) {
                enableAudioAfterCapture_=!wasOn && picker->includesAudio();
                session.switchCapture(source);
            } else if(!wasOn && picker->includesAudio()) session.switchAudio({media::AudioKind::SharedSource});
            return;
        }
        if (!connection_.Ready() || publisher_) return;
        auto& audio=defaults_.media.audio;
        if(!picker->includesAudio() || audio.source==AudioCaptureSource::None) {
            audio.source=picker->includesAudio()?AudioCaptureSource::SharedSource:AudioCaptureSource::None;
            audio.deviceId.clear();audio.processId=0;
        }
        auto& capture = defaults_.media.capture;
        capture.sourceType = source.kind == media::CaptureKind::Window ? CaptureSourceType::Window : CaptureSourceType::Display;
        capture.windowHandle = source.window; capture.displayIndex = source.display;
        StartMedia(true,connection_.self(),QUuid::createUuid().toString(QUuid::Id128));
    };
    picker->open();
}
void SharedRoomPage::SelectScreen(const QString& peer,const QString& stream) {
    const auto* member=Member(peer);
    if (!member || member->stream!=stream || stream.isEmpty()) return;
    if(peer==connection_.self()){
        if(!publisher_ || !publisher_->isEnabled() || ending_)return;
        ownPreviewSelected_=true;
        Watch({},{}); // Leave the remote audience and release its input controls.
        stage_->setCurrentWidget(publisher_.get());Refresh();return;
    }
    ownPreviewSelected_=false;
    if (peer==watching_ && stream==watchStream_ && viewer_ && viewer_->isEnabled() && stage_->currentWidget()==viewer_.get()) {
        // A deliberate stop also suppresses automatic switching to another already-listed share.
        for(const auto& m:roster_.members)if(!m.stream.isEmpty())stoppedStreams_.insert(m.stream);
        Watch({},{});
    } else if (member->live) Watch(peer,stream);
}
void SharedRoomPage::WatchOnlyScreen() {
    if(viewer_ || ownPreviewSelected_ || !pendingPeer_.isEmpty() || ending_ || !connection_.Ready())return;
    // A new native playback surface must not cover an already-open source picker.
    for(auto* picker:findChildren<QDialog*>("SourcePickerDialog",Qt::FindDirectChildrenOnly))
        if(picker->isVisible())return;
    const Connection::Member* only=nullptr;
    for(const auto& m:roster_.members)if(m.id!=connection_.self() && m.live && m.connected) {
        if(only)return;
        only=&m;
    }
    if(only && !skippedStreams_.contains(only->stream) && !stoppedStreams_.contains(only->stream)) Watch(only->id,only->stream);
}
void SharedRoomPage::Watch(const QString& peer, const QString& stream) {
    if ((!peer.isEmpty() && !connection_.Ready()) || ending_) return;
    if (viewer_ && viewer_->isEnabled() && watching_ == peer && watchStream_ == stream) {
        stage_->setCurrentWidget(viewer_.get()); Refresh(); return;
    }
    pendingPeer_ = peer; pendingStream_ = stream;
    if (viewer_) {RetireViewer();Refresh();return;}
    const auto* member = Member(peer);
    if (member && member->live && member->stream == stream) {
        stoppedStreams_.clear(); // Watching again restores normal single-stream selection.
        skippedStreams_.remove(stream); // An explicit choice can retry a previously skipped share.
        StartMedia(false,peer,stream);
    }
    pendingPeer_.clear(); pendingStream_.clear();
}
void SharedRoomPage::RetireViewer(){
    if(!viewer_ || !viewer_->isEnabled())return;
    viewer_->revokeControl();viewer_->setEnabled(false);viewer_->sharedActions()->setEnabled(false);viewer_->close();
}
void SharedRoomPage::StartMedia(bool publishing, const QString& owner, const QString& stream) {
    if (!publishing && !defaults_.media.viewerQuality)
        defaults_.media.viewerQuality = std::make_shared<media::ViewerQuality>();
    auto config = defaults_;
    if (profile_) {
        if (publishing) config.media.preferences = profile_->streamPreferences();
        else config.media.preferHardwareDecoding = profile_->decoder() != "software";
    }
    config.media.excludeLocalPlaybackFromDisplay = publishing;
    config.media.echoReference = voice_->echoReference();
    config.room.host = publishing; config.room.roomId = stream.toStdString();
    config.room.sharedStream = connection_.Select(owner);
    auto& panel = publishing ? publisher_ : viewer_;
    panel = std::make_unique<RoomSessionWindow>(std::move(config),factory_,loopback_,profile_,ViewerGamepad::ConnectedDevices,
        publishing?RoomGamepadControl::Read(ViewerGamepad::ReadState):gamepadReader_.Next());
    if (publishing) panel->voiceActive=[this]{return voice_->active();};
    if (publishing && enumerate_) panel->enableLocalCapturePreview();
    if (!publishing) {
        watching_ = owner; watchStream_ = stream;
        panel->stopWatching=[this,owner,stream]{
            if(!ending_ && viewer_ && watching_==owner && watchStream_==stream && viewer_->isEnabled())
                SelectScreen(owner,stream);
        };
        panel->inputControls()->setGameMouse(gameMouse_);
        auto* menu=panel->inputControls()->viewerMenu();
        connect(menu,&QMenu::aboutToShow,this,[this]{inputChevron_->setChecked(true);inputChevron_->setIcon(uiIcon("chevron-down"));});
        connect(menu,&QMenu::aboutToHide,this,[this]{inputChevron_->setChecked(false);inputChevron_->setIcon(uiIcon("chevron-up"));});
    }
    if (!publishing) {
        auto present=panel->session().frameReady;
        auto sampleAllowed=std::make_shared<bool>(false);
        auto update=panel->session().statusChanged;
        panel->session().statusChanged=[this,update,sampleAllowed,owner,stream](const auto& status) {
            if (update) update(status);
            const auto state=status.stream.remoteShare.state;
            *sampleAllowed=status.phase==v2::RoomPhase::Active && (!state || *state==media::HostShareState::Live);
            auto* card=static_cast<ScreenCard*>(streamCards_.value(owner));
            const bool interrupted=status.phase==v2::RoomPhase::Reconnecting || status.phase==v2::RoomPhase::Failed ||
                (state && *state!=media::HostShareState::Live);
            if (interrupted && card && card->stream==stream && (card->sampled.isValid() || card->gpuPending) && !card->hasRoomStill) card->clearPreview();
        };
        panel->session().frameReady=[this,present,sampleAllowed,owner,stream](auto frame) {
            if (*sampleAllowed && !ending_ && !fullscreen_) {
                auto* card=static_cast<ScreenCard*>(streamCards_.value(owner));
                const auto* member=Member(owner);
                if (member && member->connected && member->live && card && card->stream==stream) card->preview(frame);
            }
            if (present) present(std::move(frame));
        };
    }
    panel->closed = [this,publishing,guard=QPointer<RoomSessionWindow>(panel.get())]{
        QTimer::singleShot(0,this,[this,publishing,guard]{ if (guard) MediaClosed(publishing); });
    };
    auto previous = panel->session().finished;
    auto* instance = panel.get();
    if (publishing) {
        auto audioUpdated=instance->session().audioUpdated;
        instance->session().audioUpdated=[this,instance,audioUpdated](const auto& result){
            if(audioUpdated)audioUpdated(result);
            auto next=std::exchange(captureAfterMute_,std::nullopt);
            if(ending_ || !instance->isEnabled())return;
            if(result.error==media::AudioUpdateError::None) {
                if(next)instance->session().switchCapture(*next);
            } else {
                if(next)if(auto port=instance->session().input())port->SetSourceEditPending(false);
                if(result.error!=media::AudioUpdateError::Cancelled)
                    Toast::show(window(),"Could not change shared audio. Check your sharing settings and try again.");
            }
        };
        auto captureUpdated=instance->session().captureUpdated;
        instance->session().captureUpdated=[this,instance,captureUpdated](const auto& result){
            if(auto port=instance->session().input())port->SetSourceEditPending(false);
            if(captureUpdated)captureUpdated(result);
            if(std::exchange(enableAudioAfterCapture_,false) && !ending_ && instance->isEnabled() && result.error==media::CaptureUpdateError::None)
                instance->session().switchAudio({media::AudioKind::SharedSource});
            if(!ending_ && result.error!=media::CaptureUpdateError::Cancelled)
                Toast::show(window(),result.error==media::CaptureUpdateError::None?"Shared screen changed.":"Could not switch screens. Check your source and try again.");
        };
        auto update = instance->session().statusChanged;
        auto* localPreview=instance->findChild<QLabel*>("HostSourcePreview");
        auto still=std::make_shared<RoomStillPublisher>();
        instance->session().statusChanged = [this,instance,update,localPreview,still,stream,sourceRevision=uint64_t{},revision=uint64_t{},known=false](const auto& status) mutable {
            if (update) update(status);
            const auto* self=Member(connection_.self());
            if(enumerate_ && !ending_ && self && self->previewSeat){
                using State=media::HostMediaState;
                const auto state=status.stream.capture.state;
                const bool available=connection_.Ready() && self->live && self->stream==stream && instance->isEnabled() &&
                    status.phase==v2::RoomPhase::Active && !status.stream.preferences.videoPaused && !instance->session().capturePending() &&
                    (state==State::WaitingForViewers || state==State::Running || state==State::Idle || state==State::Starting);
                still->update(available,status.capture.revision,status.capture.selected,self->previewSeat,self->previewPublication,previewSeats_,
                    [this,&stream,self](const QImage& image,QList<qint64> recipients){
                        if(recipients.removeAll(self->previewSeat))
                            if(auto* card=static_cast<ScreenCard*>(streamCards_.value(self->id)))card->setStill(image);
                        if(recipients.isEmpty())return;
                        const auto rgb=image.convertToFormat(QImage::Format_RGB888);QByteArray bytes;
                        for(int y=0;y<rgb.height();++y)bytes.append(reinterpret_cast<const char*>(rgb.constScanLine(y)),3*rgb.width());
                        connection_.SendPreview(stream,rgb.width(),rgb.height(),bytes,recipients);
                    });
            }
            if(auto* card=static_cast<ScreenCard*>(streamCards_.value(connection_.self()))) {
                if(sourceRevision!=status.capture.revision){sourceRevision=status.capture.revision;card->clearPreview();}
                else if(self && !self->previewSeat && localPreview && localPreview->isVisible() && (!card->sampled.isValid() || card->sampled.elapsed()>=4000)){
                    const auto frame=localPreview->pixmap();
                    if(frame.width()>80){card->poster=frame.scaled(112,68,Qt::KeepAspectRatio,Qt::SmoothTransformation);card->sampled.start();card->expiry.start(20000);card->update();}
                }
            }
            const bool available=status.phase==v2::RoomPhase::Active;
            share_->setEnabled(available && !ending_ && instance->isEnabled() && !instance->session().capturePending() && !instance->session().audioPending());
            if(available!=known || (available && revision!=status.revision)) {
                UpdateAudience(status);
                known=available;revision=status.revision;
            }
            UpdateInputRequest();
        };
    }
    if (!publishing) panel->fullscreenChanged = [this](bool fullscreen){
        fullscreen_ = fullscreen; LayoutPeople();
        findChild<QWidget*>("sharedRoomHeader")->setVisible(!fullscreen);
        if (fullscreen) layout()->setContentsMargins(0,0,0,0); else UiSpacing::applyPage(layout());
    };
    panel->session().finished = [this,publishing,previous,instance,stream](const auto& status){
        if (previous) previous(status);
        // Both media sockets receive the membership removal even when the room roster is offline.
        if (status.removedByHost) connection_.RemovedByHost();
        // A terminal subscription must not loop while the room still advertises it.
        // A healthy subscription we left to watch another screen remains eligible.
        if (!publishing && !ending_ && instance->isEnabled()) skippedStreams_.insert(stream);
        if (status.phase == v2::RoomPhase::Failed) {
            notice_->setText(publishing ? "Your share stopped. Select Share screen to try again." : "The stream disconnected. Select Watch to try again.");
            notice_->show();
        }
        QTimer::singleShot(0,instance,[instance]{ instance->close(); });
    };
    stage_->addWidget(panel.get()); mediaActions_->addWidget(panel->sharedActions());
    if (!publishing || !viewer_) stage_->setCurrentWidget(panel.get());
    notice_->hide(); Refresh();
    if (!panel->session().running()) {
        if (!publishing) skippedStreams_.insert(stream);
        notice_->setText("The stream could not start. Try again."); notice_->show();
        QTimer::singleShot(0,instance,[instance]{instance->close();});
    }
}
void SharedRoomPage::MediaClosed(bool publishing) {
    auto& panel = publishing ? publisher_ : viewer_;
    if (!panel) return;
    if(!publishing){
        gameMouse_=panel->inputControls()->gameMouse();
        panel->inputControls()->viewerMenu()->hide();
        const auto playback=panel->playbackForNextStream();
        defaults_.media.playbackVolume=playback.volume;
        defaults_.media.playbackMuted=playback.muted;
        defaults_.media.playbackDeviceId=playback.deviceId;
    }
    else {
        notifications_.audience({});
        static_cast<AudienceButton*>(audience_)->access->hide();
    }
    auto* tabs=settingsDrawer_->tabs;
    tabs->removeTab(tabs->indexOf(panel->sharedSettingsPage()));
    // Keep the old page mounted until the next view is selected. Removing the
    // current stack page first briefly shows the lobby or the local preview.
    auto retired=std::move(panel);
    if (!publishing) { watching_.clear(); watchStream_.clear(); }
    else {ownPreviewSelected_=false;UpdateInputRequest();captureAfterMute_.reset();enableAudioAfterCapture_=false;static_cast<AudienceButton*>(audience_)->setViewers({},false);}
    if (!ending_) {
        if (!publishing && !pendingPeer_.isEmpty()) { const auto peer = pendingPeer_, stream = pendingStream_; Watch(peer,stream); }
        WatchOnlyScreen();
        if (viewer_) stage_->setCurrentWidget(viewer_.get());
        else if (publisher_) stage_->setCurrentWidget(publisher_.get());
        else stage_->setCurrentWidget(emptyPage_);
    }
    stage_->removeWidget(retired.get()); mediaActions_->removeWidget(retired->sharedActions()); retired.reset();
    if (ending_) MaybeFinish(); else Refresh();
}
void SharedRoomPage::revokeControl() {
    if (publisher_) publisher_->revokeControl();
    if (viewer_) viewer_->revokeControl();
}
void SharedRoomPage::End(Error error, const QString& notice) {
    if (ending_) return;
    ending_ = true; endError_ = error; endNotice_ = notice; setEnabled(false);
    voice_->disconnectVoice();
    settingsDrawer_->dismiss(false);
    if (viewer_) viewer_->close();
    if (publisher_) publisher_->close();
    MaybeFinish();
}
void SharedRoomPage::MaybeFinish() {
    if (!ending_ || viewer_ || publisher_ || notified_) return;
    notified_ = true;
    QTimer::singleShot(0,this,[this]{ if (finished) finished(endError_,endNotice_); });
}
void SharedRoomPage::closeEvent(QCloseEvent* event) {
    event->ignore(); connection_.Leave();
}
bool SharedRoomPage::CanManageRoom() const {
    return !connection_.self().isEmpty() && roster_.moderator==connection_.self();
}
void SharedRoomPage::SyncSettings() {
    auto* tabs=settingsDrawer_->tabs;
    if(viewer_ && tabs->indexOf(viewer_->sharedSettingsPage())<0)
        tabs->insertTab(0,viewer_->sharedSettingsPage(),uiIcon("volume"),"Playback");
    if(publisher_ && tabs->indexOf(publisher_->sharedSettingsPage())<0)
        tabs->insertTab(viewer_?1:0,publisher_->sharedSettingsPage(),uiIcon("share"),"Sharing");
    const int roomIndex=tabs->indexOf(roomPolicy_);
    if(CanManageRoom()) {
        roomPolicy_->sync(roster_,roomIndex<0);roomPolicy_->setEnabled(connection_.Ready() && !ending_);
        if(roomIndex<0)tabs->addTab(roomPolicy_,uiIcon("room-settings"),"Room");
    } else if(roomIndex>=0)tabs->removeTab(roomIndex);
    const int count=tabs->count();
    settings_->setVisible(count>0);
    settings_->setEnabled(!ending_ && (viewer_ || publisher_ || connection_.Ready()));
    if(!count){settingsDrawer_->dismiss(false);return;}
    const QString title=count==1?tabs->tabText(0)+" settings":QStringLiteral("Session settings");
    settingsDrawer_->setTitle(title);settings_->setAccessibleName(title);settings_->setToolTip(title);
    SyncVideoOverlay();
}
void SharedRoomPage::LayoutPeople() {
    const bool narrow=width()<900;
    auto* active=stage_->currentWidget();
    auto* session=dynamic_cast<RoomSessionWindow*>(active);
    const bool expanded=peopleExpanded_.value_or(!narrow || (!publisher_ && streamCards_.isEmpty()));
    peopleButton_->setChecked(expanded);people_->setVisible(!fullscreen_ && expanded);
    if(peopleButton_->icon().isNull() || peopleButton_->property("rosterExpanded").toBool()!=expanded) {
        peopleButton_->setProperty("rosterExpanded",expanded);
        peopleButton_->setIcon(uiIcon(expanded?"chevron-down":"chevron-right","#a9d8bf"));
    }
    const QString action=expanded?"Hide people":"Show people";
    peopleButton_->setAccessibleName(action+" · "+peopleButton_->text());peopleButton_->setToolTip(action);
    columns_->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    people_->setMaximumHeight(narrow ? 148 : QWIDGETSIZE_MAX);
    people_->setMinimumWidth(narrow ? 0 : 216); people_->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 216);
    bottom_->setVisible(!fullscreen_);
    if (session && session->sharedActions()) {
        session->setCompactSharedActions(width()<1040); mediaActions_->setCurrentWidget(session->sharedActions());
    }
    mediaActions_->setVisible(session!=nullptr);
    LayoutScreens();
}
void SharedRoomPage::SyncScreenChoices() {
    auto* menu=screenPicker_->menu();
    QHash<QPair<QString,QString>,QAction*> remaining;
    for(auto* action:menu->actions())remaining.insert({action->data().toString(),action->property("stream").toString()},action);
    for(const auto& m:roster_.members)if(auto* card=static_cast<ScreenCard*>(streamCards_.value(m.id))){
        auto* action=remaining.take({m.id,m.stream});
        if(!action){
            action=menu->addAction(card->poster.isNull()?uiIcon("display"):QIcon(card->poster),QString{});
            action->setCheckable(true);action->setData(m.id);action->setProperty("stream",m.stream);
            connect(action,&QAction::triggered,this,[this,id=m.id,stream=m.stream]{SelectScreen(id,stream);});
        }
        auto label=QString(card->text()).replace("&","&&");
        action->setProperty("screenLabel",label);
        action->setText(card->viewers>=0?label+"  ·  "+viewerCountText(card->viewers):label);
        action->setChecked(card->isChecked());action->setEnabled(card->isEnabled());
    }
    // Keep a departed share's row in place until dismissal. A new share
    // must not take over the action under the pointer or keyboard focus.
    for(auto* action:remaining){
        action->setEnabled(false);action->setChecked(false);
        action->setText(action->property("screenLabel").toString()+tr(" (ended)"));
    }
}
void SharedRoomPage::LayoutScreens() {
    const int count=streamCards_.size(),available=streamPanel_->width();
    const bool pickerFocused=screenPicker_->hasFocus();
    ScreenCard* selected=nullptr; bool tileFocused=false;
    for(auto* widget:streamCards_) {
        auto* card=static_cast<ScreenCard*>(widget);
        tileFocused|=card->hasFocus();
        if(card->isChecked())selected=card;
    }
    const bool controls=selected && viewer_ && viewer_->isEnabled() && stage_->currentWidget()==viewer_.get() && !fullscreen_ && !ending_;
    const int extra=controls?inputChevron_->width():0;
    streamPanel_->setMinimumWidth(46+extra);
    if(!count && screenPicker_->menu()->isVisible())screenPicker_->menu()->hide();
    const bool menu=count && (screenPicker_->menu()->isVisible() || count*ScreenCard::Width+(count-1)*screens_->spacing()+extra>available);
    for(auto* widget:streamCards_)widget->setVisible(!menu);
    screenPicker_->setVisible(menu);
    setFlag(screenPicker_,"joinedControls",menu && controls);
    inputChevron_->setVisible(controls);
    if(controls){
        auto* anchor=menu?static_cast<QWidget*>(screenPicker_):selected;
        if(screens_->indexOf(inputChevron_)!=screens_->indexOf(anchor)+1){
            screens_->removeWidget(inputChevron_);screens_->insertWidget(screens_->indexOf(anchor)+1,inputChevron_);
        }
        const auto hint="Input controls for "+selected->text();inputChevron_->setAccessibleName(hint);inputChevron_->setToolTip(hint.toHtmlEscaped());
        QWidget::setTabOrder(anchor,inputChevron_);
    }else if(viewer_ && viewer_->inputControls()->viewerMenu()->isVisible())viewer_->inputControls()->viewerMenu()->hide();
    if(menu) {
        const auto label=selected?selected->text():QStringLiteral("Screens");
        const int w=std::clamp(available-extra,46,130); screenPicker_->setFixedWidth(w);
        screenPicker_->setText(w>=86?fontMetrics().elidedText(label,Qt::ElideRight,w-48).replace("&","&&"):QString{});
        auto hint=selected?"Choose a screen · Watching "+label:QStringLiteral("Choose a screen");
        if(selected && selected->viewers>=0)hint+=" · "+viewerCountText(selected->viewers);
        screenPicker_->setAccessibleName(hint);screenPicker_->setToolTip(hint.toHtmlEscaped());
        if(tileFocused)screenPicker_->setFocus(Qt::TabFocusReason);
    } else if(pickerFocused && count) {
        (selected?static_cast<QWidget*>(selected):streamCards_.constBegin().value())->setFocus(Qt::TabFocusReason);
    }
}
void SharedRoomPage::UpdateAudience(const v2::RoomStatus& status){
    const bool available=status.phase==v2::RoomPhase::Active;
    RoomAudienceMenu::Viewers names;
    if(available){
        QSet<QString> viewers;
        for(const auto& m:status.members)if(!m.host){
            const auto id=QString::fromStdString(m.peerId),name=QString::fromStdString(m.nickname);
            if (id != connection_.self()) viewers.insert(id);
            const auto* member=Member(id);
            // The media and room sockets can deliver renames in either order.
            // Keep the peer tag until both agree on the name.
            names.append({id,member && member->name==name?memberLabels_.value(id):taggedName(name,id)});
        }
        notifications_.audience(std::move(viewers));
        std::sort(names.begin(),names.end(),[](const auto& a,const auto& b){
            const int order=a.second.compare(b.second,Qt::CaseInsensitive);return order?order<0:a.first<b.first;
        });
    }
    static_cast<AudienceButton*>(audience_)->setViewers(std::move(names),available);
}
void SharedRoomPage::UpdateInputRequest(){
    if(allowRequest_->isDown() || denyRequest_->isDown())return;
    const auto port=publisher_ && !ending_ && publisher_->isEnabled()?publisher_->session().input():nullptr;
    if(port){
        const auto states=port->Read();
        const auto* audience=static_cast<AudienceButton*>(audience_)->access;
        QString waitingId,waitingKind,waitingHint;
        uint8_t waitingCap=0;
        auto show=[&](const QString& id,uint8_t cap,const QString& kind,const QString& hint){
            notifications_.request(id, cap);
            requestedPeer_=id;requestedInput_=cap;
            requestedName_=audience->nameFor(id);
            const auto message=requestedName_+" requested "+kind+" access";
            const auto tag=" · "+id.left(5);
            const auto length=requestedName_.size()-(requestedName_.endsWith(tag)?tag.size():0);
            static_cast<MemberName*>(requestLabel_)->setName(requestedName_.left(length),message.mid(length));
            requestLabel_->setToolTip(message.toHtmlEscaped());
            allowRequest_->setAccessibleName("Allow: "+message);denyRequest_->setAccessibleName("Deny: "+message);
            voice_->setCompact(width()<960);
            allowRequest_->setEnabled(hint.isEmpty());allowRequest_->setToolTip(hint);requestBar_->show();
        };
        for(const auto& s:states)if(s.ready && s.requested && !s.grantPending && !s.revokePending){
            const auto id=QString::fromStdString(s.peer);
            if(audience->nameFor(id).isEmpty())continue;
            for(const auto& [cap,kind]:{std::pair{input::Mouse,"mouse"},std::pair{input::Keyboard,"keyboard"},std::pair{input::Gamepad,"controller"}})if(s.requested&cap){
                QString hint;
                if(!s.hostInputEnabled)hint="Remote input is off on this host";
                else if(input::ExclusiveControlInUse(states,s.peer,cap))hint="Another viewer has this control";
                else if(publisher_->session().status().stream.capture.state==media::HostMediaState::SourceUnavailable)hint="The shared source is unavailable";
                else {show(id,cap,kind,{});return;}
                if(!waitingCap){waitingId=id;waitingCap=cap;waitingKind=kind;waitingHint=hint;}
            }
        }
        if(waitingCap){show(waitingId,waitingCap,waitingKind,waitingHint);return;}
    }
    notifications_.request({}, 0);
    requestedPeer_.clear();requestedName_.clear();requestedInput_=0;requestBar_->hide();
    voice_->setCompact(false);
}
void SharedRoomPage::resizeEvent(QResizeEvent* event) {
    voice_->setCompact(!requestBar_->isHidden() && width()<960);
    LayoutPeople();
    QWidget::resizeEvent(event);
}

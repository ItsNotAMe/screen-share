#include "SharedRoomPage.h"
#include "SourcePickerDialog.h"
#include "UiStyle.h"
#include "Toast.h"
#include "shared/RoomLink.h"
#include "shared/RoomProfile.h"
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QScrollArea>
#include <QStackedWidget>
#include <QUuid>
#include <QCheckBox>
#include <QSpinBox>
#include <QFormLayout>
#include <QTextBoundaryFinder>
#include <QStyle>
#include <QMenu>
#include <QScrollBar>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QElapsedTimer>
#include "room/protocol/RoomProtocol.h"

using namespace screenshare;

namespace {
class MemberName final : public QLabel {
public:
    void setName(const QString& name) { if (name_!=name) { name_=name; elide(); updateGeometry(); } }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(name_)+2,QLabel::sizeHint().height()}; }
    QSize minimumSizeHint() const override { return {0,sizeHint().height()}; }
protected:
    void resizeEvent(QResizeEvent* event) override { QLabel::resizeEvent(event); elide(); }
private:
    QString name_;
    void elide() { setText(fontMetrics().elidedText(name_,Qt::ElideRight,width())); }
};
class MemberButton : public QPushButton {
public:
    QSize sizeHint() const override {
        return layout() ? layout()->sizeHint().expandedTo(QSize(0,44)) : QPushButton::sizeHint();
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
};
void setFlag(QWidget* widget,const char* property,bool enabled) {
    if (widget->property(property).isValid() && widget->property(property).toBool()==enabled) return;
    widget->setProperty(property,enabled);
    widget->style()->unpolish(widget); widget->style()->polish(widget); widget->update();
}
class ScreenScroll final : public QScrollArea {
public:
    ScreenScroll() {
        connect(horizontalScrollBar(),&QScrollBar::rangeChanged,this,[this]{fitHeight();});
    }
    void fitHeight() {
        if (!widget() || !widget()->layout() || !widget()->layout()->count()) return;
        auto* card=widget()->layout()->itemAt(0)->widget(); if (!card) return;
        setFixedHeight(card->sizeHint().height() + (horizontalScrollBar()->maximum()>0 ? horizontalScrollBar()->sizeHint().height() : 0));
    }
    void addCard(QPushButton* card) { card->installEventFilter(this); }
protected:
    bool eventFilter(QObject* watched,QEvent* event) override {
        if (event->type()==QEvent::KeyPress && widget() && qobject_cast<QPushButton*>(watched)) {
            const auto key=static_cast<QKeyEvent*>(event)->key();
            if (key==Qt::Key_Left || key==Qt::Key_Right) {
                const int step=(key==Qt::Key_Right)==(layoutDirection()==Qt::LeftToRight)?1:-1;
                auto* layout=widget()->layout();
                for (int i=layout->indexOf(static_cast<QWidget*>(watched))+step;i>=0 && i<layout->count();i+=step)
                    if (auto* next=layout->itemAt(i)->widget();next && next->isEnabled()) {
                        next->setFocus(Qt::TabFocusReason);ensureWidgetVisible(next,4,0);break;
                    }
                return true;
            }
        }
        return QScrollArea::eventFilter(watched,event);
    }
    void wheelEvent(QWheelEvent* event) override {
        if (!horizontalScrollBar()->maximum() || !event->angleDelta().y() || event->angleDelta().x()) {
            QScrollArea::wheelEvent(event); return;
        }
        auto* bar=horizontalScrollBar(); const auto dy=event->pixelDelta().y();
        bar->setValue(bar->value() - (dy ? dy : event->angleDelta().y()/2)); event->accept();
    }
};
class MemberRow final : public QWidget {
public:
    QPushButton* options = new QPushButton;
    QAction* remove;
    MemberName* name = new MemberName;
    QLabel *avatar = new QLabel, *status = new QLabel, *host = new QLabel("Host");
    MemberRow() {
        auto* card = new QHBoxLayout(this); card->setContentsMargins(2,5,2,5); card->setSpacing(8);
        avatar->setObjectName("SharedAvatar"); avatar->setFixedSize(32,32); avatar->setAlignment(Qt::AlignCenter); card->addWidget(avatar);
        auto* labels=new QVBoxLayout; labels->setSpacing(1); card->addLayout(labels,1);
        auto* identity=new QHBoxLayout; identity->setSpacing(4); labels->addLayout(identity);
        name->setObjectName("memberName"); name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); identity->addWidget(name,1);
        host->setObjectName("roomHostBadge"); host->setToolTip("The room host manages room settings and can remove people."); identity->addWidget(host);
        status->setObjectName("memberActivity"); labels->addWidget(status);
        for (auto* item : {static_cast<QLabel*>(name),avatar,status}) item->setTextFormat(Qt::PlainText);
        options->setObjectName("memberOptions"); options->setIcon(uiIcon("more")); options->setFixedSize(32,32);
        auto* menu=new QMenu(options); remove=menu->addAction(uiIcon("user-minus"),"Remove from room…");
        remove->setObjectName("removeMember"); options->setMenu(menu); card->addWidget(options);
    }
};
class ScreenCard final : public MemberButton {
public:
    MemberName* title=new MemberName;
    QLabel* state=new QLabel;
    QLabel *symbol=new QLabel, *action=new QLabel;
    QString stream;
    QElapsedTimer sampled;
    QTimer expiry;
    void clearPreview() {
        expiry.stop(); sampled.invalidate();
        symbol->setPixmap(uiIcon("display","#98cec2").pixmap(21,21));
    }
    void preview(const Nv12VideoFrame& frame) {
        // Only sample existing CPU pixels. A switcher must never start a
        // subscription or read a full hardware texture back from the GPU.
        if (frame.native || (sampled.isValid() && sampled.elapsed()<4000)) return;
        const int w=frame.width,h=frame.height; const auto bytes=frame.pixels();
        if (w<2 || h<2 || w%2 || h%2 || qsizetype(bytes.size())<qsizetype(w)*h*3/2) return;
        const QSize size=QSize(w,h).scaled(112,68,Qt::KeepAspectRatio);
        if (size.isEmpty()) return;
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
        auto pix=QPixmap::fromImage(image.scaled(symbol->size()*devicePixelRatioF(),Qt::KeepAspectRatio,Qt::SmoothTransformation));
        pix.setDevicePixelRatio(devicePixelRatioF()); symbol->setPixmap(pix); sampled.start(); expiry.start(20000);
    }
    explicit ScreenCard(const QString& peer) {
        setObjectName("watchMember"); setProperty("peer",peer); setCursor(Qt::PointingHandCursor);
        setFixedWidth(228); auto* line=new QHBoxLayout(this); line->setContentsMargins(8,6,10,6); line->setSpacing(10);
        symbol->setObjectName("screenSymbol"); symbol->setFixedSize(72,42); symbol->setAlignment(Qt::AlignCenter);
        expiry.setSingleShot(true); connect(&expiry,&QTimer::timeout,this,[this]{clearPreview();}); clearPreview(); line->addWidget(symbol);
        auto* labels=new QVBoxLayout; labels->setSpacing(0); line->addLayout(labels,1);
        title->setObjectName("memberName"); title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        labels->addWidget(title); state->setObjectName("screenCardState"); labels->addWidget(state);
        action->setFixedSize(14,14); line->addWidget(action);
        for (auto* label:{static_cast<QLabel*>(title),state,symbol,action}) {
            label->setAttribute(Qt::WA_TransparentForMouseEvents); label->setTextFormat(Qt::PlainText);
        }
    }
};
}

SharedRoomPage::SharedRoomPage(RoomSessionConfig config, QtRoomSession::Factory factory, bool loopback, bool enumerate, RoomProfile* profile)
    : defaults_(std::move(config)), factory_(std::move(factory)), loopback_(loopback), enumerate_(enumerate),
      profile_(profile), connection_(loopback) {
    setObjectName("SessionDashboard"); setAttribute(Qt::WA_StyledBackground); setWindowTitle("ScreenShare — Room");
    auto* page = new QVBoxLayout(this); UiSpacing::applyPage(page);
    auto* bar = new QWidget; bar->setObjectName("sharedRoomHeader");
    auto* header = new QHBoxLayout(bar); header->setContentsMargins(0,0,0,0); page->addWidget(bar);
    auto* title=new MemberName; title_=title; title->setName("Joining room…"); title_->setObjectName("SessionTitle"); title_->setTextFormat(Qt::PlainText);
    header->setSpacing(12); header->addWidget(title_);
    roomSummary_=new QLabel; roomSummary_->setObjectName("roomSummary"); header->addWidget(roomSummary_); header->addStretch(1); roomSummary_->hide();
    bottom_=new QWidget; bottom_->setObjectName("roomActionBar");
    auto* dock=new QHBoxLayout(bottom_); dock->setContentsMargins(9,6,9,6); dock->setSpacing(6);
    share_=new QPushButton("Share screen"); share_->setObjectName("shareRoomScreen"); dock->addWidget(share_);
    invite_=new QPushButton("Invite"); invite_->setObjectName("copySharedRoomInvite"); invite_->setIcon(uiIcon("link"));
    invite_->setAccessibleName("Copy invite link"); invite_->setToolTip("Copy invite link"); dock->addWidget(invite_);
    peopleButton_=new QPushButton("People"); peopleButton_->setObjectName("toggleSharedRoomPeople"); peopleButton_->setIcon(uiIcon("viewers"));
    peopleButton_->setCheckable(true); peopleButton_->setToolTip("Show or hide people"); dock->addWidget(peopleButton_);
    connect(peopleButton_,&QPushButton::clicked,this,[this](bool checked){ compactPeople_=checked; LayoutPeople(); });
    settings_=new QPushButton; settings_->setObjectName("sharedRoomSettings"); settings_->setIcon(uiIcon("room"));
    settings_->setAccessibleName("Room settings"); settings_->setToolTip("Room settings"); dock->addWidget(settings_); settings_->hide();
    mediaActions_=new QStackedWidget; mediaActions_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);
    dock->addStretch(); dock->addWidget(mediaActions_); mediaActions_->hide();
    connect(settings_,&QPushButton::clicked,this,[this]{
        auto* dialog = new SessionPopup("Room settings",this); dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setPanelSize({460,350}); auto* form = new QFormLayout;
        auto* name = new QLineEdit(roster_.name); name->setMaxLength(256); form->addRow("Room name",name);
        auto* limit = new QSpinBox; limit->setRange(2,64); limit->setValue(roster_.limit); form->addRow("People limit",limit);
        auto* listed = new QCheckBox("Public room"); listed->setChecked(roster_.publicRoom); form->addRow(listed);
        dialog->body->addLayout(form); auto* save = new QPushButton("Save"); dialog->body->addWidget(save);
        connect(name,&QLineEdit::textChanged,save,[save](const QString& value){save->setEnabled(!room::wire::NormalizeRoomName(value).isEmpty());});
        connect(save,&QPushButton::clicked,dialog,[this,dialog,name,limit,listed,revision=roster_.policyRevision]{
            connection_.SetPolicy(name->text(),listed->isChecked(),limit->value(),revision); dialog->accept();
        });
        dialog->open();
    });
    connection_.policyConflict = [this]{ Toast::show(window(),"Room settings changed. Reopen settings to review them."); };
    auto* leave = new QPushButton; leave->setFixedSize(42,42); leave->setIcon(uiIcon("leave","#efa99c")); leave->setObjectName("leaveSharedRoom"); leave->setAccessibleName("Leave room"); leave->setToolTip("Leave room"); dock->addWidget(leave);
    for (auto* btn:{share_,invite_,peopleButton_,settings_,leave}) { btn->setMinimumHeight(42); btn->setIconSize(QSize(18,18)); }
    connect(leave,&QPushButton::clicked,this,[this]{ close(); });
    connect(invite_,&QPushButton::clicked,this,[this]{
        QApplication::clipboard()->setText(MakeRoomLink(connection_.room())); Toast::show(window(),"Room invite copied.");
    });
    connect(share_,&QPushButton::clicked,this,[this]{
        if (publisher_) { share_->setEnabled(false); publisher_->close(); } else ChooseSource();
    });
    columns_ = new QBoxLayout(QBoxLayout::LeftToRight); columns_->setSpacing(12); page->addLayout(columns_,1);
    people_ = new QScrollArea; people_->setFrameShape(QFrame::NoFrame); people_->setWidgetResizable(true);
    people_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); people_->setObjectName("SessionControlsScroll");
    auto* panel = new QWidget; panel->setObjectName("SessionCard"); rows_ = new QVBoxLayout(panel);
    rows_->setContentsMargins(12,12,12,12); rows_->setSpacing(6);
    peopleHeading_=new QLabel("People"); peopleHeading_->setObjectName("SectionHeading"); rows_->addWidget(peopleHeading_); rows_->addStretch();
    people_->setWidget(panel); columns_->addWidget(people_);
    auto* stageColumn=new QWidget; columns_->addWidget(stageColumn,1); auto* main=new QVBoxLayout(stageColumn);
    main->setContentsMargins(0,0,0,0); main->setSpacing(7);
    watchingLabel_=new MemberName; watchingLabel_->setObjectName("stageCaption"); watchingLabel_->setTextFormat(Qt::PlainText);
    watchingLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); main->addWidget(watchingLabel_); watchingLabel_->hide();
    stage_=new QStackedWidget; main->addWidget(stage_,1);
    auto* idle=new QWidget; idle->setObjectName("SessionCard"); auto* center=new QVBoxLayout(idle);
    center->setSpacing(12); center->addStretch();
    auto* idleIcon=new QLabel; idleIcon->setPixmap(uiIcon("display","#79988a").pixmap(32,32)); center->addWidget(idleIcon,0,Qt::AlignCenter);
    empty_=new QLabel("Joining room…"); empty_->setObjectName("roomEmptyTitle"); empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true); center->addWidget(empty_); center->addStretch(); emptyPage_=idle; stage_->addWidget(idle);
    notice_ = new QLabel; notice_->setTextFormat(Qt::PlainText); notice_->setWordWrap(true); page->addWidget(notice_); notice_->hide();
    streamPanel_=new QWidget; auto* rail=new QVBoxLayout(streamPanel_); rail->setContentsMargins(0,0,0,0); rail->setSpacing(4);
    screensHeading_=new QLabel; screensHeading_->setObjectName("screenStripHeading"); rail->addWidget(screensHeading_);
    screenScroll_=new ScreenScroll; screenScroll_->setObjectName("screenStrip"); screenScroll_->setFrameShape(QFrame::NoFrame);
    screenScroll_->setWidgetResizable(true); screenScroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* strip=new QWidget; strip->setObjectName("screenStripContents"); screens_=new QHBoxLayout(strip);
    screens_->setContentsMargins(0,0,0,0); screens_->setSpacing(7); screens_->addStretch(); screenScroll_->setWidget(strip);
    rail->addWidget(screenScroll_); main->addWidget(streamPanel_); streamPanel_->hide(); page->addWidget(bottom_);
    share_->setEnabled(false); invite_->setEnabled(false);
    connection_.changed = [this](const auto& roster){
        roster_ = roster; static_cast<MemberName*>(title_)->setName(roster.name); title_->setToolTip(roster.name.toHtmlEscaped());
        if (notice_->property("reconnecting").toBool()) { notice_->hide(); notice_->setProperty("reconnecting",false); }
        if (viewer_) {
            const auto* member = Member(watching_);
            if (!member || member->stream != watchStream_) viewer_->close();
        }
        Refresh();
        if (!entered_) { entered_ = true; if (admitted) admitted(); }
    };
    connection_.reconnecting = [this] {
        notice_->setProperty("reconnecting",true); notice_->setText("Reconnecting to the room…"); notice_->show(); Refresh();
    };
    connection_.ended = [this](Error error,const QString& notice){ End(error,notice); };
    room::qt::RoomAdmission::Request request;
    const auto& options = defaults_.room;
    request.origin = QUrl(QString::fromStdString(options.origin)); request.create = options.host;
    request.roomId = QString::fromStdString(options.roomId); request.nickname = QString::fromStdString(options.nickname);
    request.name = QString::fromStdString(options.name); request.password = QString::fromStdString(options.password);
    request.viewerLimit = options.viewerLimit; request.visibility = options.publicRoom ? "public" : "unlisted";
    connection_.Start(std::move(request)); defaults_.room.password.clear();
}
const SharedRoomPage::Connection::Member* SharedRoomPage::Member(const QString& id) const {
    for (const auto& member : roster_.members) if (member.id == id) return &member;
    return nullptr;
}
void SharedRoomPage::Refresh() {
    const bool ready = connection_.Ready() && !ending_;
    invite_->setEnabled(ready); share_->setEnabled((ready || publisher_) && !ending_);
    settings_->setVisible(!connection_.self().isEmpty() && roster_.moderator == connection_.self()); settings_->setEnabled(ready);
    share_->setText(publisher_ ? "Stop sharing" : "Share screen");
    share_->setIcon(uiIcon(publisher_ ? "stop" : "display","#83e8db"));
    for (const auto& id : memberRows_.keys()) if (!Member(id)) delete memberRows_.take(id);
    for (const auto& id : streamCards_.keys()) {
        const auto* member=Member(id);
        if (!member || member->stream.isEmpty()) delete streamCards_.take(id);
    }
    int live=0;
    for (const auto& m : roster_.members) {
        const bool self = m.id == connection_.self();
        auto* row = static_cast<MemberRow*>(memberRows_.value(m.id));
        if (!row) {
            row = new MemberRow; row->setProperty("peer",m.id);
            connect(row->remove,&QAction::triggered,this,[this,id=m.id]{
                const auto* target = Member(id); if (!target || roster_.moderator != connection_.self()) return;
                auto* dialog = new SessionPopup("Remove from room",this); dialog->setObjectName("roomRemoveConfirmation"); dialog->setAttribute(Qt::WA_DeleteOnClose);
                auto* prompt = new QLabel(QString("Remove %1 from this room? Their connection and screen share will stop. They can rejoin with the invite link.").arg(target->name));
                prompt->setTextFormat(Qt::PlainText); prompt->setWordWrap(true); dialog->body->addWidget(prompt);
                auto* actions = new QHBoxLayout; auto* cancel = new QPushButton("Cancel"); auto* confirm = new QPushButton("Remove");
                confirm->setObjectName("confirmViewerRemoval"); cancel->setDefault(true); confirm->setAutoDefault(false);
                actions->addStretch(); actions->addWidget(cancel); actions->addWidget(confirm); dialog->body->addLayout(actions);
                connect(cancel,&QPushButton::clicked,dialog,&QDialog::reject);
                connect(confirm,&QPushButton::clicked,dialog,[this,dialog,id]{
                    if (roster_.moderator == connection_.self() && Member(id)) connection_.Remove(id);
                    dialog->accept();
                });
                dialog->open();
            });
            memberRows_.insert(m.id,row); rows_->insertWidget(rows_->count()-1,row);
        }
        QString display = m.name;
        if (std::count_if(roster_.members.begin(), roster_.members.end(), [&](const auto& other){return other.name == m.name;}) > 1)
            display += " · " + m.id.left(5);
        if (self) display += " (you)";
        const bool current = !self && viewer_ && watching_ == m.id && stage_->currentWidget() == viewer_.get();
        const bool ownStage = self && publisher_ && stage_->currentWidget()==publisher_.get();
        const bool host=m.id==roster_.moderator;
        const bool away=!m.connected || (!m.live && !m.stream.isEmpty());
        row->name->setName(display); row->name->setToolTip(display.toHtmlEscaped()); row->host->setVisible(host);
        QTextBoundaryFinder boundary(QTextBoundaryFinder::Grapheme,m.name);
        row->avatar->setText(m.name.left(boundary.toNextBoundary()).toUpper());
        row->status->setText(away ? "Reconnecting…" : m.live ? "Sharing screen" : "In room");
        setFlag(row->status,"live",m.live && !away);
        row->options->setVisible(!self && roster_.moderator==connection_.self()); row->options->setEnabled(ready);
        row->options->setAccessibleName("Member options for "+display); row->options->setToolTip(row->options->accessibleName().toHtmlEscaped());
        if (m.stream.isEmpty()) continue;
        if (m.live) ++live;
        auto* card=static_cast<ScreenCard*>(streamCards_.value(m.id));
        if (!card) {
            card=new ScreenCard(m.id); streamCards_.insert(m.id,card); screens_->insertWidget(screens_->count()-1,card);
            static_cast<ScreenScroll*>(screenScroll_)->addCard(card);
            connect(card,&QPushButton::clicked,this,[this,id=m.id]{
                const auto* member=Member(id); if (!member) return;
                if (id==connection_.self()) {
                    if (publisher_) { stage_->setCurrentWidget(publisher_.get()); compactPeople_=false; Refresh(); }
                } else if (id==watching_ && viewer_ && stage_->currentWidget()==viewer_.get()) Watch({},{});
                else Watch(id,member->stream);
            });
        }
        const auto source=self ? QStringLiteral("Your screen") : display+QStringLiteral("’s screen");
        if (card->stream!=m.stream || (away && card->sampled.isValid())) { card->stream=m.stream; card->clearPreview(); }
        const auto action=self ? QStringLiteral("Show your screen") : (current ? QStringLiteral("Stop watching ") : QStringLiteral("Watch "))+display;
        card->title->setName(source);
        card->state->setText(away ? "Reconnecting…" : self && controlRequested_ ? "Control requested" :
            current ? "Watching" : ownStage ? "Your preview" : "Live");
        card->setAccessibleName(action); card->setAccessibleDescription(card->state->text()); card->setToolTip(action.toHtmlEscaped());
        card->setEnabled(current || (ready && (self ? bool(publisher_) : m.live)));
        card->action->setVisible(card->isEnabled());
        card->action->setPixmap(uiIcon(current?"stop":ownStage?"check":"play",current || ownStage?"#83decb":"#9eb2a8").pixmap(14,14));
        setFlag(card,"selected",current || ownStage);
    }
    empty_->setText(live ? "Choose a screen below to watch" : "No one is sharing yet");
    auto* active=stage_->currentWidget();
    const auto* watched=Member(watching_);
    const auto caption=active==viewer_.get() && watched ? watched->name+QStringLiteral("’s screen") :
        active==publisher_.get() && publisher_ ? QStringLiteral("Your screen") : QString{};
    static_cast<MemberName*>(watchingLabel_)->setName(caption); watchingLabel_->setToolTip(caption.toHtmlEscaped());
    const int online=int(std::count_if(roster_.members.begin(),roster_.members.end(),[](const auto& m){return m.connected;}));
    roomSummary_->setText(QString("%1 online").arg(online)); roomSummary_->setVisible(entered_ || ready);
    screensHeading_->setText(QString("Screens (%1)").arg(streamCards_.size()));
    peopleHeading_->setText(QString("People (%1)").arg(roster_.members.size())); LayoutPeople();
}
void SharedRoomPage::ChooseSource() {
    if (!connection_.Ready() || publisher_ || findChild<QDialog*>("SourcePickerDialog")) return;
    auto* picker = new SourcePickerDialog({},enumerate_,this,"Share screen","Share"); picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->chosen = [this](media::CaptureSelection source){
        if (!connection_.Ready() || ending_ || publisher_) return;
        auto& capture = defaults_.media.capture;
        capture.sourceType = source.kind == media::CaptureKind::Window ? CaptureSourceType::Window : CaptureSourceType::Display;
        capture.windowHandle = source.window; capture.displayIndex = source.display;
        StartMedia(true,connection_.self(),QUuid::createUuid().toString(QUuid::Id128));
    };
    picker->open();
}
void SharedRoomPage::Watch(const QString& peer, const QString& stream) {
    if ((!peer.isEmpty() && !connection_.Ready()) || ending_) return;
    if (viewer_ && viewer_->isEnabled() && watching_ == peer && watchStream_ == stream) {
        compactPeople_=false; stage_->setCurrentWidget(viewer_.get()); Refresh(); return;
    }
    pendingPeer_ = peer; pendingStream_ = stream;
    if (viewer_) { viewer_->revokeControl(); viewer_->setEnabled(false); viewer_->sharedActions()->setEnabled(false); viewer_->close(); return; }
    const auto* member = Member(peer);
    if (member && member->live && member->stream == stream) StartMedia(false,peer,stream);
    pendingPeer_.clear(); pendingStream_.clear();
}
void SharedRoomPage::StartMedia(bool publishing, const QString& owner, const QString& stream) {
    auto config = defaults_;
    config.media.excludeLocalPlaybackFromDisplay = publishing;
    config.room.host = publishing; config.room.roomId = stream.toStdString();
    config.room.sharedStream = connection_.Select(owner);
    auto& panel = publishing ? publisher_ : viewer_;
    panel = std::make_unique<RoomSessionWindow>(std::move(config),factory_,loopback_,profile_);
    if (!publishing) { watching_ = owner; watchStream_ = stream; }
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
            if (interrupted && card && card->stream==stream && card->sampled.isValid()) card->clearPreview();
        };
        panel->session().frameReady=[this,present,sampleAllowed,owner,stream](auto frame) {
            if (!frame.native && *sampleAllowed && !ending_ && !fullscreen_) {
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
        auto update = instance->session().statusChanged;
        instance->session().statusChanged = [this,instance,update](const auto& status){
            if (update) update(status);
            auto port = instance->session().input();
            bool pending = false;
            if (port) for (const auto& peer : port->Read()) pending |= peer.requested != 0;
            if (pending == controlRequested_) return;
            controlRequested_ = pending; Refresh();
            if (pending && stage_->currentWidget()!=instance)
                Toast::show(window(),"Someone requested control. Open your screen to review it.",6500);
        };
    }
    if (!publishing) panel->fullscreenChanged = [this](bool fullscreen){
        fullscreen_ = fullscreen; LayoutPeople();
        findChild<QWidget*>("sharedRoomHeader")->setVisible(!fullscreen);
        if (fullscreen) layout()->setContentsMargins(0,0,0,0); else UiSpacing::applyPage(layout());
    };
    panel->session().finished = [this,publishing,previous,instance](const auto& status){
        if (previous) previous(status);
        if (status.phase == v2::RoomPhase::Failed) {
            notice_->setText(publishing ? "Your share stopped. Select Share screen to try again." : "The stream disconnected. Select Watch to try again.");
            notice_->show();
        }
        QTimer::singleShot(0,instance,[instance]{ instance->close(); });
    };
    compactPeople_=false;
    stage_->addWidget(panel.get()); mediaActions_->addWidget(panel->sharedActions());
    if (!publishing || !viewer_) stage_->setCurrentWidget(panel.get());
    notice_->hide(); Refresh();
    if (!panel->session().running()) {
        notice_->setText("The stream could not start. Try again."); notice_->show();
        QTimer::singleShot(0,instance,[instance]{instance->close();});
    }
}
void SharedRoomPage::MediaClosed(bool publishing) {
    auto& panel = publishing ? publisher_ : viewer_;
    if (!panel) return;
    stage_->removeWidget(panel.get()); mediaActions_->removeWidget(panel->sharedActions()); panel.reset();
    if (!publishing) { watching_.clear(); watchStream_.clear(); }
    else controlRequested_ = false;
    if (ending_) { MaybeFinish(); return; }
    if (!publishing && !pendingPeer_.isEmpty()) { const auto peer = pendingPeer_, stream = pendingStream_; Watch(peer,stream); }
    if (viewer_) stage_->setCurrentWidget(viewer_.get());
    else if (publisher_) stage_->setCurrentWidget(publisher_.get());
    else stage_->setCurrentWidget(emptyPage_);
    Refresh();
}
void SharedRoomPage::revokeControl() {
    if (publisher_) publisher_->revokeControl();
    if (viewer_) viewer_->revokeControl();
}
void SharedRoomPage::End(Error error, const QString& notice) {
    if (ending_) return;
    ending_ = true; endError_ = error; endNotice_ = notice; setEnabled(false);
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
void SharedRoomPage::LayoutPeople() {
    const bool narrow=width()<900;
    settings_->setText(width()>=1080 ? "Room settings" : QString{});
    invite_->setText(narrow ? "Invite" : "Copy invite");
    auto* active=stage_->currentWidget();
    auto* session=dynamic_cast<RoomSessionWindow*>(active);
    bool collapse=narrow && !streamCards_.isEmpty();
    peopleButton_->setVisible(collapse); peopleButton_->setChecked(compactPeople_);
    people_->setVisible(!fullscreen_ && (!collapse || compactPeople_));
    columns_->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    people_->setMaximumHeight(narrow ? 148 : QWIDGETSIZE_MAX);
    people_->setMinimumWidth(narrow ? 0 : 216); people_->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 216);
    bottom_->setVisible(!fullscreen_); streamPanel_->setVisible(!fullscreen_ && !streamCards_.isEmpty());
    watchingLabel_->setVisible(session && !fullscreen_);
    static_cast<ScreenScroll*>(screenScroll_)->fitHeight();
    if (session && session->sharedActions()) {
        session->setCompactSharedActions(width()<1040); mediaActions_->setCurrentWidget(session->sharedActions());
    }
    mediaActions_->setVisible(session!=nullptr);
}
void SharedRoomPage::resizeEvent(QResizeEvent* event) {
    LayoutPeople();
    QWidget::resizeEvent(event);
}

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
#include "room/protocol/RoomProtocol.h"

using namespace screenshare;

namespace {
class MemberName final : public QLabel {
public:
    void setName(const QString& name) { name_ = name; elide(); }
protected:
    void resizeEvent(QResizeEvent* event) override { QLabel::resizeEvent(event); elide(); }
private:
    QString name_;
    void elide() { setText(fontMetrics().elidedText(name_,Qt::ElideRight,width())); }
};
class MemberButton final : public QPushButton {
public:
    QSize sizeHint() const override {
        return layout() ? layout()->sizeHint().expandedTo(QSize(0,44)) : QPushButton::sizeHint();
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
};
class MemberRow final : public QWidget {
public:
    QPushButton *watch = new MemberButton, *remove = new QPushButton;
    MemberName* name = new MemberName;
    QLabel *avatar = new QLabel, *status = new QLabel, *action = new QLabel;
    explicit MemberRow(const QString& peer) {
        auto* line = new QHBoxLayout(this); line->setContentsMargins(0,0,0,0); line->setSpacing(3);
        watch->setObjectName("watchMember"); watch->setProperty("peer",peer);
        watch->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Minimum); line->addWidget(watch,1);
        auto* card = new QHBoxLayout(watch); card->setContentsMargins(6,5,6,5); card->setSpacing(8);
        avatar->setObjectName("SharedAvatar"); avatar->setFixedSize(30,30); avatar->setAlignment(Qt::AlignCenter); card->addWidget(avatar);
        auto* labels = new QVBoxLayout; labels->setSpacing(1); card->addLayout(labels,1);
        name->setObjectName("memberName"); name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        status->setObjectName("memberActivity"); labels->addWidget(name); labels->addWidget(status);
        action->setFixedSize(16,16); card->addWidget(action);
        for (auto* item : {static_cast<QLabel*>(name),status,avatar,action}) {
            item->setTextFormat(Qt::PlainText); item->setAttribute(Qt::WA_TransparentForMouseEvents);
        }
        remove->setObjectName("removeMember"); remove->setIcon(uiIcon("user-minus")); remove->setFixedSize(32,32);
        line->addWidget(remove);
    }
    void updateDisplay(const QString& display, const QString& nick, const QString& activity, bool selected, bool canAct, bool stop) {
        name->setName(display); status->setText(activity);
        QTextBoundaryFinder grapheme(QTextBoundaryFinder::Grapheme,nick);
        avatar->setText(nick.left(grapheme.toNextBoundary()).toUpper());
        watch->setEnabled(canAct);
        if (watch->property("selected").toBool() != selected) {
            watch->setProperty("selected",selected); watch->style()->unpolish(watch); watch->style()->polish(watch);
        }
        action->setVisible(canAct); action->setPixmap(uiIcon(stop?"stop":"play",selected?"#68dfd1":"#b7c8c0").pixmap(16,16));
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
    title_ = new QLabel("Joining room…"); title_->setObjectName("SessionTitle"); title_->setTextFormat(Qt::PlainText);
    title_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto* titles = new QVBoxLayout; titles->setSpacing(1); titles->addWidget(title_); header->addLayout(titles,1);
    watchingLabel_ = new QLabel; watchingLabel_->setTextFormat(Qt::PlainText); watchingLabel_->setObjectName("SessionSourceSummary");
    watchingLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); titles->addWidget(watchingLabel_); watchingLabel_->hide();
    peopleButton_ = new QPushButton("People"); peopleButton_->setObjectName("toggleSharedRoomPeople");
    peopleButton_->setIcon(uiIcon("viewers")); peopleButton_->setCheckable(true); header->addWidget(peopleButton_);
    connect(peopleButton_,&QPushButton::clicked,this,[this](bool checked){ compactPeople_ = checked; LayoutPeople(); });
    share_ = new QPushButton("Share screen"); share_->setObjectName("shareRoomScreen"); share_->setIcon(uiIcon("display")); header->addWidget(share_);
    invite_ = new QPushButton; invite_->setObjectName("copySharedRoomInvite"); invite_->setIcon(uiIcon("copy")); invite_->setAccessibleName("Copy invite"); invite_->setToolTip("Copy invite");
    header->addWidget(invite_);
    settings_ = new QPushButton; settings_->setIcon(uiIcon("settings")); settings_->setAccessibleName("Room settings");
    settings_->setToolTip("Room settings"); header->addWidget(settings_); settings_->hide();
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
    auto* leave = new QPushButton("Leave"); leave->setIcon(uiIcon("stop")); leave->setObjectName("leaveSharedRoom"); header->addWidget(leave);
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
    auto* heading = new QLabel("People"); heading->setObjectName("SectionHeading"); rows_->addWidget(heading); rows_->addStretch();
    people_->setWidget(panel); columns_->addWidget(people_);
    stage_ = new QStackedWidget; columns_->addWidget(stage_,1);
    empty_ = new QLabel("Nobody is sharing"); empty_->setObjectName("SessionCard"); empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true); stage_->addWidget(empty_);
    notice_ = new QLabel; notice_->setTextFormat(Qt::PlainText); notice_->setWordWrap(true); page->addWidget(notice_); notice_->hide();
    share_->setEnabled(false); invite_->setEnabled(false);
    connection_.changed = [this](const auto& roster){
        roster_ = roster; title_->setText(roster.name); title_->setToolTip(roster.name.toHtmlEscaped());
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
    bool live = false;
    for (const auto& m : roster_.members) {
        const bool self = m.id == connection_.self();
        auto* row = static_cast<MemberRow*>(memberRows_.value(m.id));
        if (!row) {
            row = new MemberRow(m.id);
            connect(row->watch,&QPushButton::clicked,this,[this,id=m.id]{
                const auto* current = Member(id); if (!current) return;
                if (id == connection_.self()) { if (publisher_) { stage_->setCurrentWidget(publisher_.get()); compactPeople_=false; Refresh(); } }
                else if (id == watching_ && viewer_ && stage_->currentWidget() == viewer_.get()) Watch({},{});
                else Watch(id,current->stream);
            });
            connect(row->remove,&QPushButton::clicked,this,[this,id=m.id]{
                const auto* target = Member(id); if (!target || roster_.moderator != connection_.self()) return;
                auto* dialog = new SessionPopup("Remove from room",this); dialog->setAttribute(Qt::WA_DeleteOnClose);
                auto* prompt = new QLabel(QString("Disconnect %1 and stop their streams?").arg(target->name));
                prompt->setTextFormat(Qt::PlainText); prompt->setWordWrap(true); dialog->body->addWidget(prompt);
                auto* actions = new QHBoxLayout; auto* cancel = new QPushButton("Cancel"); auto* confirm = new QPushButton("Remove");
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
        const bool canAct = ready && (self ? publisher_ && !ownStage : m.live || current);
        const QString activity = !m.connected || (!m.live && !m.stream.isEmpty()) ? "Reconnecting…" :
            self && controlRequested_ ? "Control requested" :
            current ? "Watching" : m.live ? "Sharing" : "In room";
        row->updateDisplay(display,m.name,activity,current || ownStage,canAct,current);
        const auto description = canAct ? (self ? QStringLiteral("View your share") :
            (current ? QStringLiteral("Stop watching ") : QStringLiteral("Watch ")) + display) : display + " · " + activity;
        row->watch->setAccessibleName(description); row->watch->setToolTip(description.toHtmlEscaped());
        auto* remove = row->remove;
        remove->setVisible(!self && roster_.moderator == connection_.self()); remove->setEnabled(ready);
        remove->setAccessibleName("Remove " + display); remove->setToolTip(remove->accessibleName().toHtmlEscaped());
        live |= !self && m.live;
    }
    empty_->setText(live ? "Choose a person to watch" : "Nobody is sharing");
    const auto* watched = Member(watching_);
    const QString activity = viewer_ && stage_->currentWidget()==viewer_.get() && watched ? "Watching " + watched->name :
        publisher_ ? QStringLiteral("Your share") : QString{};
    watchingLabel_->setText(activity); watchingLabel_->setToolTip(activity.toHtmlEscaped());
    peopleButton_->setText(QString("People (%1)").arg(roster_.members.size())); LayoutPeople();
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
    if (!connection_.Ready() || ending_) return;
    if (viewer_ && viewer_->isEnabled() && watching_ == peer && watchStream_ == stream) {
        compactPeople_=false; stage_->setCurrentWidget(viewer_.get()); Refresh(); return;
    }
    pendingPeer_ = peer; pendingStream_ = stream;
    if (viewer_) { viewer_->revokeControl(); viewer_->setEnabled(false); viewer_->close(); return; }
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
                Toast::show(window(),"Someone requested control. Select your share in People to review.",6500);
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
    stage_->addWidget(panel.get());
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
    stage_->removeWidget(panel.get()); panel.reset();
    if (!publishing) { watching_.clear(); watchStream_.clear(); }
    else controlRequested_ = false;
    if (ending_) { MaybeFinish(); return; }
    if (!publishing && !pendingPeer_.isEmpty()) { const auto peer = pendingPeer_, stream = pendingStream_; Watch(peer,stream); }
    if (viewer_) stage_->setCurrentWidget(viewer_.get());
    else if (publisher_) stage_->setCurrentWidget(publisher_.get());
    else stage_->setCurrentWidget(empty_);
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
    const bool narrow = width() < 1000;
    const bool collapse = narrow && (viewer_ || publisher_);
    peopleButton_->setVisible(collapse); peopleButton_->setChecked(compactPeople_);
    watchingLabel_->setVisible(collapse && !compactPeople_ && !watchingLabel_->text().isEmpty());
    rows_->itemAt(0)->widget()->setVisible(!collapse);
    people_->setVisible(!fullscreen_ && (!collapse || compactPeople_));
    columns_->setDirection(narrow ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    people_->setMaximumHeight(narrow ? 175 : QWIDGETSIZE_MAX);
    people_->setMinimumWidth(narrow ? 0 : 226); people_->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 250);
}
void SharedRoomPage::resizeEvent(QResizeEvent* event) {
    LayoutPeople();
    QWidget::resizeEvent(event);
}

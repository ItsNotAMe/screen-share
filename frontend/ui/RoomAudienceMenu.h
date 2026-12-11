#pragma once
#include "RoomInputMenu.h"
#include "RoomSessionWindow.h"
#include "UiStyle.h"
#include <QLabel>
#include <QListWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QPushButton>
#include <QSignalBlocker>
#include <algorithm>
#include <array>

class RoomAudienceMenu final : public RoomInputMenu {
    using Action=RoomGamepadControl::PeerAction;
public:
    using Viewers=QList<QPair<QString,QString>>; // Media peer ID and display name.
    std::function<RoomSessionWindow*()> publisher;
    RoomAudienceMenu(QWidget* parent):RoomInputMenu(parent){
        auto* content=new QWidget;auto* body=new QVBoxLayout(content);body->setContentsMargins(12,8,12,8);body->setSpacing(6);
        auto* title=new QLabel("Watching your screen");body->addWidget(title);
        list_=new QListWidget;list_->setObjectName("roomAudienceNames");list_->setAccessibleName(title->text());
        list_->setTextElideMode(Qt::ElideMiddle);
        list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);list_->setFrameShape(QFrame::NoFrame);body->addWidget(list_);
        header_=new QWidget;auto* header=new QHBoxLayout(header_);header->setContentsMargins(0,0,0,0);body->addWidget(header_);
        label_=new QLabel;label_->setTextFormat(Qt::PlainText);label_->setWordWrap(true);header->addWidget(label_,1);
        deny_=new QPushButton;deny_->setObjectName("denyViewerInput");header->addWidget(deny_);
        // A request can arrive under the pointer. Keep the action buttons
        // stationary when the reject action appears alongside the heading.
        const int headerHeight=qMax(26,fontMetrics().height()+8);header->addStrut(headerHeight);deny_->setFixedHeight(headerHeight);
        actions_=new QWidget;auto* row=new QHBoxLayout(actions_);row->setContentsMargins(0,0,0,0);row->setSpacing(4);body->addWidget(actions_);
        for(int i=0;i<3;++i){
            auto* button=new RoomInputChoice(names_[i],actions_);buttons_[i]=button;
            button->setObjectName("audienceCapability");button->setProperty("capability",int(caps_[i]));button->setIcon(uiIcon(icons_[i]));row->addWidget(button);
            connect(button,&QToolButton::pressed,this,[this,i]{
                pressedPeer_=peer();pressedName_=nameFor(pressedPeer_);pressedAction_=verbs_[i];
            });
            connect(button,&QToolButton::clicked,this,[this,i]{
                if(pressedPeer_!=peer() || pressedAction_!=verbs_[i])return;
                // A rename requires a fresh grant, but must never block revocation.
                if(pressedAction_==Action::Revoke || pressedName_==nameFor(pressedPeer_))act(caps_[i],pressedAction_);
            });
        }
        connect(deny_,&QPushButton::pressed,this,[this]{pressedPeer_=peer();pressedDeny_=denyCap_;});
        connect(deny_,&QPushButton::clicked,this,[this]{if(pressedPeer_==peer() && pressedDeny_==denyCap_)act(denyCap_,Action::Deny);});
        connect(list_,&QListWidget::currentRowChanged,this,[this]{refreshActions();});
        refresh_.setInterval(120);connect(&refresh_,&QTimer::timeout,this,[this]{refreshActions();});
        connect(this,&QMenu::aboutToShow,this,[this]{refresh_.start();});
        connect(this,&QMenu::aboutToHide,&refresh_,&QTimer::stop);
        setContent(content);setViewers({},false);
    }
    void showAudience(QWidget* anchor){
        if(!isVisible() && known_ && !viewers_.isEmpty() && list_->currentRow()<0)list_->setCurrentRow(0);
        refreshActions();openAbove(anchor);
    }
    void setViewers(Viewers viewers,bool known){
        if(list_->count() && viewers_==viewers && known_==known)return;
        const auto selected=peer();viewers_=std::move(viewers);known_=known;
        const QSignalBlocker block(list_);list_->clear();
        if(viewers_.isEmpty()){
            auto* item=new QListWidgetItem(known?"No viewers yet":"Waiting for the connection…",list_);item->setFlags(Qt::NoItemFlags);
        }
        for(const auto& [id,name]:viewers_){
            auto* item=new QListWidgetItem(name,list_);item->setData(Qt::UserRole,id);item->setToolTip(name.toHtmlEscaped());item->setSizeHint({0,26});
            if(id==selected)list_->setCurrentItem(item);
        }
        if(!selected.isEmpty() && nameFor(selected).isEmpty())list_->setCurrentRow(-1);
        list_->setFixedHeight(int(std::min<qsizetype>(list_->count(),6))*26+4);
        list_->setMinimumWidth(220);refreshActions();if(isVisible())updatePopupSize();
    }
    QString nameFor(const QString& id) const{
        for(const auto& v:viewers_)if(v.first==id)return v.second;return {};
    }
private:
    QString peer() const{return list_->currentItem()?list_->currentItem()->data(Qt::UserRole).toString():QString{};}
    void act(uint8_t cap,Action verb){
        if(auto* p=publisher?publisher():nullptr;p && known_ && !peer().isEmpty())p->inputControls()->changePeerAccess(peer(),cap,verb);
        refreshActions();
    }
    void refreshActions(){
        auto* p=publisher?publisher():nullptr;const auto id=peer(),name=nameFor(id);
        const bool valid=p && known_ && !id.isEmpty() && !name.isEmpty();
        const bool hadActions=!actions_->isHidden(),hadDeny=!deny_->isHidden();
        actions_->setVisible(valid);header_->setVisible(valid);
        if(!valid){deny_->hide();if(isVisible() && (hadActions || hadDeny))updatePopupSize();return;}
        auto port=p->session().input();const auto states=port?port->Read():std::vector<screenshare::input::Status>{};
        const auto it=std::find_if(states.begin(),states.end(),[&](const auto& s){return s.peer==id.toStdString();});
        const bool ready=it!=states.end() && it->ready;
        const bool noBackend=it!=states.end() && !it->hostInputEnabled;
        const QString heading=noBackend?"Remote input is off on this host":"Input access";
        label_->setText(heading);label_->setAccessibleName(heading+" · "+name);
        const bool source=p->session().status().stream.capture.state!=screenshare::media::HostMediaState::SourceUnavailable;
        int denyIndex=-1;
        for(int i=0;i<3;++i){
            auto* b=buttons_[i];const auto cap=caps_[i];const bool active=ready&&(it->granted&cap),pending=ready&&(it->requested&cap);
            const bool busy=!active && screenshare::input::ExclusiveControlInUse(states,id.toStdString(),cap);
            verbs_[i]=active?Action::Revoke:pending?Action::Allow:Action::Give;
            const QString verb=active?"Revoke":noBackend?"Off":busy?"In use":pending?"Allow":"Give";
            b->setStatus(verb);b->setEnabled(ready && !noBackend && !it->grantPending && !it->revokePending && !busy && (active||source));
            const QString state=active?"granted":pending?"requested":"off";
            if(b->property("controlState")!=state){b->setProperty("controlState",state);b->style()->unpolish(b);b->style()->polish(b);b->update();}
            const auto hint=QString("%1 %2 · %3").arg(verb,names_[i],name);b->setAccessibleName(hint);b->setToolTip(hint.toHtmlEscaped());
            if(pending && denyIndex<0)denyIndex=i;
        }
        if(denyIndex>=0){denyCap_=caps_[denyIndex];deny_->setText(QString("Deny %1 request").arg(names_[denyIndex].toLower()));}
        deny_->setVisible(denyIndex>=0);
        if(isVisible() && (!hadActions || hadDeny!=(!deny_->isHidden())))updatePopupSize();
    }
    QListWidget* list_;QWidget *header_,*actions_;QLabel* label_;QPushButton* deny_;
    const std::array<QString,3> names_{"Mouse","Keyboard","Controller"};
    const std::array<QString,3> icons_{"mouse","keyboard","gamepad"};
    const std::array<uint8_t,3> caps_{screenshare::input::Mouse,screenshare::input::Keyboard,screenshare::input::Gamepad};
    std::array<RoomInputChoice*,3> buttons_{};std::array<Action,3> verbs_{};
    Viewers viewers_;QString pressedPeer_,pressedName_;Action pressedAction_{};bool known_=false;uint8_t denyCap_=0,pressedDeny_=0;QTimer refresh_;
};

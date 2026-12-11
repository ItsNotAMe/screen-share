#pragma once
#include <QApplication>
#include <QKeyEvent>
#include "RoomMenu.h"
#include <QLayout>
#include <QScreen>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QWidgetAction>

// Native popup above the dock, including above the native video surface.
class RoomInputMenu : public RoomMenu {
public:
    explicit RoomInputMenu(QWidget* parent):RoomMenu(parent){setAttribute(Qt::WA_NoMouseReplay);setProperty("roomInputPopup",true);}
    void setContent(QWidget* content){
        content->setObjectName("roomInputMenuBody");content->setAttribute(Qt::WA_StyledBackground);
        content_=content;
        auto* item=new QWidgetAction(this);item->setDefaultWidget(content);addAction(item);
    }
    void refreshSize(){updatePopupSize();}
    void openAbove(QWidget* anchor){openAt(anchor,false);}
    void openBelowRight(QWidget* anchor){openAt(anchor,true);}
protected:
    void openAt(QWidget* anchor,bool below){
        if(isVisible()){hide();return;}
        if(!anchor || !anchor->isVisible())return;
        below_=below;anchor_=anchor;updatePopupSize();
        const auto at=below?QPoint(anchor->width()-sizeHint().width(),anchor->height()+4):QPoint(0,-sizeHint().height()-4);
        popup(anchor->mapToGlobal(at));
        updatePopupSize();
        setFocus(Qt::PopupFocusReason);
    }
    // Interactive children handle their own clicks. An ignored click that
    // bubbles up from padding or a label must not activate the QWidgetAction.
    void mousePressEvent(QMouseEvent* e) override{
        if(rect().contains(e->position().toPoint()))e->accept();else RoomMenu::mousePressEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override{
        if(rect().contains(e->position().toPoint()))e->accept();else RoomMenu::mouseReleaseEvent(e);
    }
    void updatePopupSize(){
        if(!content_)return;
        content_->ensurePolished();content_->layout()->activate();
        content_->setFixedSize(content_->layout()->sizeHint());
        if(!isVisible())return;
        const auto margins=contentsMargins();
        resize(content_->size()+QSize(margins.left()+margins.right(),margins.top()+margins.bottom()));
        positionAtAnchor();
    }
    void positionAtAnchor(){
        if(!anchor_ || !anchor_->screen())return;
        const auto area=anchor_->screen()->availableGeometry();
        auto pos=anchor_->mapToGlobal(QPoint(0,-height()-4));
        if(below_)pos=anchor_->mapToGlobal(QPoint(anchor_->width()-width(),anchor_->height()+4));
        if(pos.y()<area.top())pos.setY(anchor_->mapToGlobal(QPoint(0,anchor_->height()+4)).y());
        move(qBound(area.left(),pos.x(),qMax(area.left(),area.right()-width()+1)),
             qBound(area.top(),pos.y(),qMax(area.top(),area.bottom()-height()+1)));
    }
    void showEvent(QShowEvent* e) override{QMenu::showEvent(e);qApp->installEventFilter(this);}
    void hideEvent(QHideEvent* e) override{qApp->removeEventFilter(this);QMenu::hideEvent(e);}
    bool eventFilter(QObject* obj,QEvent* event) override{
        auto* target=qobject_cast<QWidget*>(obj);
        if((event->type()==QEvent::Move || event->type()==QEvent::Resize) && target && anchor_ &&
           (target==anchor_ || target->isAncestorOf(anchor_)) && isVisible())positionAtAnchor();
        if(target && event->type()==QEvent::MouseButtonPress &&
           !rect().contains(mapFromGlobal(static_cast<QMouseEvent*>(event)->globalPosition().toPoint()))){
            setAttribute(Qt::WA_NoMouseReplay);hide();event->accept();return true;
        }
        if(target && (target==this || isAncestorOf(target)) &&
           (event->type()==QEvent::ShortcutOverride || event->type()==QEvent::KeyPress)){
            auto* key=static_cast<QKeyEvent*>(event);
            if(key->key()==Qt::Key_Escape){
                if(event->type()==QEvent::KeyPress){hide();if(anchor_ && anchor_->isVisible())anchor_->setFocus(Qt::OtherFocusReason);}
                event->accept();return true;
            }
            if(key->key()==Qt::Key_Tab || key->key()==Qt::Key_Backtab){
                if(event->type()==QEvent::KeyPress){
                    const bool back=key->key()==Qt::Key_Backtab || key->modifiers().testFlag(Qt::ShiftModifier);
                    auto* candidate=target;
                    do{candidate=back?candidate->previousInFocusChain():candidate->nextInFocusChain();
                        if(isAncestorOf(candidate)&&candidate->isVisible()&&candidate->isEnabled()&&(candidate->focusPolicy()&Qt::TabFocus)){
                            candidate->setFocus(back?Qt::BacktabFocusReason:Qt::TabFocusReason);break;}
                    }while(candidate!=target);
                }
                event->accept();return true;
            }
        }
        return QMenu::eventFilter(obj,event);
    }
    QPointer<QWidget> anchor_;
    bool below_=false;
    QWidget* content_=nullptr;
};

class RoomInputChoice final : public QToolButton {
public:
    RoomInputChoice(const QString& name,QWidget* parent):QToolButton(parent),name_(name){
        setProperty("inputChoice",true);setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);setIconSize({16,16});
    }
    void setStatus(const QString& value){if(status_!=value){status_=value;update();}}
    QSize sizeHint() const override{
        const auto fm=fontMetrics();
        return {36+qMax(fm.horizontalAdvance(name_),fm.horizontalAdvance(tr("Releasing"))),qMax(44,2*fm.height()+8)};
    }
    QSize minimumSizeHint() const override{return sizeHint();}
protected:
    void paintEvent(QPaintEvent*) override{
        QPainter p(this);QStyleOptionToolButton opt;initStyleOption(&opt);opt.icon={};opt.text.clear();
        style()->drawComplexControl(QStyle::CC_ToolButton,&opt,&p,this);
        const int h=fontMetrics().height(),y=(height()-2*h)/2;
        icon().paint(&p,QRect(8,(height()-16)/2,16,16),Qt::AlignCenter,isEnabled()?QIcon::Normal:QIcon::Disabled);
        p.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,QPalette::ButtonText));
        p.drawText(QRect(29,y,width()-31,h),Qt::AlignLeft|Qt::AlignVCenter,name_);
        QFont f=font();if(f.pointSizeF()>0)f.setPointSizeF(qMax(8.,f.pointSizeF()-1));p.setFont(f);
        p.drawText(QRect(29,y+h,width()-31,h),Qt::AlignLeft|Qt::AlignVCenter,status_);
    }
    void focusInEvent(QFocusEvent* event) override{
        QToolButton::focusInEvent(event);
        setTabFocus(event->reason()==Qt::TabFocusReason || event->reason()==Qt::BacktabFocusReason);
    }
    void focusOutEvent(QFocusEvent* event) override{QToolButton::focusOutEvent(event);setTabFocus(false);}
    void mousePressEvent(QMouseEvent* event) override{setTabFocus(false);QToolButton::mousePressEvent(event);}
private:
    void setTabFocus(bool enabled){
        if(property("popupTabFocus").toBool()==enabled)return;
        setProperty("popupTabFocus",enabled);style()->unpolish(this);style()->polish(this);update();
    }
    QString name_,status_;
};

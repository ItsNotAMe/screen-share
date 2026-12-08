#pragma once
#include <QApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QWidgetAction>

// Native popup above the dock, including above the native video surface.
class RoomInputMenu : public QMenu {
public:
    explicit RoomInputMenu(QWidget* parent):QMenu(parent){setAttribute(Qt::WA_NoMouseReplay);setProperty("roomInputPopup",true);}
    void setContent(QWidget* content){
        content->setObjectName("roomInputMenuBody");content->setAttribute(Qt::WA_StyledBackground);
        auto* item=new QWidgetAction(this);item->setDefaultWidget(content);addAction(item);
    }
    void openAbove(QWidget* anchor){
        if(isVisible()){hide();return;}
        if(!anchor || !anchor->isVisible())return;
        anchor_=anchor;popup(anchor->mapToGlobal(QPoint(0,-sizeHint().height()-4)));
        if(auto* first=findChild<QToolButton*>();first && first->isEnabled())first->setFocus(Qt::PopupFocusReason);
    }
protected:
    void showEvent(QShowEvent* e) override{QMenu::showEvent(e);qApp->installEventFilter(this);}
    void hideEvent(QHideEvent* e) override{qApp->removeEventFilter(this);QMenu::hideEvent(e);}
    bool eventFilter(QObject* obj,QEvent* event) override{
        auto* target=qobject_cast<QWidget*>(obj);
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
private:
    QString name_,status_;
};

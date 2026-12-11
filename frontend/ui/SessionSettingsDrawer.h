#pragma once
#include "UiStyle.h"
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QTabBar>
#include <QTabWidget>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <functional>

// The classic session and the shared room use the same in-place settings drawer.
class SessionSettingsDrawer final : public QWidget {
    class Tabs final : public QTabWidget {
        void resizeEvent(QResizeEvent* e) override {QTabWidget::resizeEvent(e);tabBar()->setFixedWidth(width());}
    };
public:
    SessionSettingsDrawer(QWidget* parent,const QString& title):QWidget(parent) {
        setObjectName("SessionSettingsOverlay");setAttribute(Qt::WA_StyledBackground);
        panel_=new QWidget(this);panel_->setObjectName("SessionSettings");panel_->setAttribute(Qt::WA_StyledBackground);
        auto* layout=new QVBoxLayout(panel_);layout->setContentsMargins(20,20,20,20);layout->setSpacing(16);
        auto* heading=new QHBoxLayout;title_=new QLabel(title);title_->setObjectName("SectionHeading");heading->addWidget(title_,1);
        close_=new QPushButton;close_->setObjectName("sessionSettingsBack");close_->setAccessibleName("Close settings");
        close_->setToolTip("Close settings");close_->setFixedSize(36,36);close_->setIcon(uiIcon("window-close"));heading->addWidget(close_);layout->addLayout(heading);
        tabs=new Tabs;tabs->setObjectName("SessionSettingsTabs");tabs->setIconSize({22,22});tabs->tabBar()->setExpanding(true);
        layout->addWidget(tabs,1);
        animation_.setDuration(180);animation_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&animation_,&QVariantAnimation::valueChanged,this,[this](const QVariant& value){progress_=value.toReal();positionPanel();});
        connect(&animation_,&QVariantAnimation::finished,this,[this]{if(!opening_)finishClose();});
        connect(close_,&QPushButton::clicked,this,[this]{dismiss();});
        hide();
    }
    QTabWidget* tabs;
    std::function<void(QWidget*)> panelChanged;
    std::function<bool()> backInPage;
    QWidget* visiblePanel() const {return isVisible()?panel_:nullptr;}
    void setTitle(const QString& text){title_->setText(text);}
    void open() {
        if(isHidden())previousFocus_=window()->focusWidget();
        setGeometry(parentWidget()->rect());show();raise();positionPanel();slide(true);close_->setFocus();
    }
    void dismiss(bool animate=true) {
        if(isHidden())return;
        if(animate)slide(false);
        else {animation_.stop();progress_=0;opening_=false;finishClose();}
    }
protected:
    void showEvent(QShowEvent* e) override {
        QWidget::showEvent(e);setGeometry(parentWidget()->rect());positionPanel();qApp->installEventFilter(this);
    }
    void hideEvent(QHideEvent* e) override {qApp->removeEventFilter(this);QWidget::hideEvent(e);}
    bool eventFilter(QObject* watched,QEvent* event) override {
        if(watched==parentWidget() && event->type()==QEvent::Resize)setGeometry(parentWidget()->rect());
        auto* target=qobject_cast<QWidget*>(watched);
        if(!target || !isVisible() || target->window()!=window())return false;
        const auto type=event->type();
        if((target==this || isAncestorOf(target)) && !QApplication::activePopupWidget() &&
           (type==QEvent::ShortcutOverride || type==QEvent::KeyPress) && static_cast<QKeyEvent*>(event)->key()==Qt::Key_Escape) {
            if(type==QEvent::KeyPress && !(backInPage && backInPage()))dismiss();
            event->accept();return true;
        }
        if(parentWidget()->isAncestorOf(target) && target!=this && !isAncestorOf(target)) {
            switch(type) {
            case QEvent::MouseButtonPress:
                // A native video child can receive the event even under the
                // drawer. Classify the click by its position on screen.
                if(auto* mouse=static_cast<QMouseEvent*>(event);mouse->button()==Qt::LeftButton &&
                   !panel_->rect().contains(panel_->mapFromGlobal(mouse->globalPosition().toPoint())))dismiss();
                return true;
            case QEvent::MouseButtonRelease:case QEvent::MouseButtonDblClick:case QEvent::MouseMove:
            case QEvent::Wheel:case QEvent::KeyPress:case QEvent::KeyRelease:return true;
            default:break;
            }
        }
        return false;
    }
    void resizeEvent(QResizeEvent* e) override {QWidget::resizeEvent(e);positionPanel();}
    void mousePressEvent(QMouseEvent* e) override {
        if(e->button()==Qt::LeftButton && !panel_->geometry().contains(e->position().toPoint())){dismiss();e->accept();return;}
        // Blank space in a panel or its tabs may propagate the press here.
        // Keep it inside this overlay instead of passing it to the room.
        e->accept();
    }
    bool focusNextPrevChild(bool next) override {
        auto* start=focusWidget();if(!start || !isAncestorOf(start))start=close_;
        auto* widget=start;
        do {
            widget=next?widget->nextInFocusChain():widget->previousInFocusChain();
            if(isAncestorOf(widget) && widget->isVisibleTo(this) && widget->isEnabled() && (widget->focusPolicy()&Qt::TabFocus)){
                widget->setFocus(next?Qt::TabFocusReason:Qt::BacktabFocusReason);return true;
            }
        }while(widget!=start);
        return false;
    }
private:
    QWidget* panel_;QLabel* title_;QPushButton* close_;
    QPointer<QWidget> previousFocus_;
    QVariantAnimation animation_;
    qreal progress_=0;
    bool opening_=false;
    void slide(bool open){animation_.stop();opening_=open;animation_.setStartValue(progress_);animation_.setEndValue(open?1.:0.);animation_.start();}
    void positionPanel(){
        const int w=qMin(520,width());panel_->setGeometry(width()-qRound(w*progress_),0,w,height());
        if(isVisible() && panelChanged)panelChanged(panel_);
    }
    void finishClose(){
        const bool restore=isAncestorOf(QApplication::focusWidget());
        hide();if(panelChanged)panelChanged(nullptr);
        if(restore && previousFocus_ && previousFocus_->isVisible() && previousFocus_->isEnabled())previousFocus_->setFocus();
    }
};

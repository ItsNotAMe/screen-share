#include "ui/UiStyle.h"
#include <QComboBox>
#include <QAbstractItemView>
#include <QStyledItemDelegate>
#include <QFrame>
#include <QEvent>
#include <QPainter>
#include <QMouseEvent>
#include <QLayout>
#include <QListView>
#include <QProxyStyle>
#include <QScreen>
#include <QTimer>
#include <QFormLayout>
#include <QLabel>
#include <QWheelEvent>
#include <QApplication>
#include <QAbstractButton>
#include <QFocusEvent>
#include <QPointer>
#include <QAbstractScrollArea>
#include <QFile>
#include <QSvgRenderer>

QIcon uiIcon(const QString& name, const QByteArray& color) {
    QFile file(QString(":/screenshare/ui/icons/%1.svg").arg(name));
    if(!file.open(QIODevice::ReadOnly))return {};
    auto svg=file.readAll();svg.replace("currentColor",color);
    QSvgRenderer renderer(svg);QPixmap pixels(80,80);pixels.fill(Qt::transparent);
    QPainter painter(&pixels);renderer.render(&painter);return QIcon(pixels);
}

void alignOptionRows(QFormLayout* form)
{
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    for (int row = 0; row < form->rowCount(); ++row) {
        auto* labelItem = form->itemAt(row, QFormLayout::LabelRole);
        auto* fieldItem = form->itemAt(row, QFormLayout::FieldRole);
        if (!labelItem || !fieldItem) continue;
        if (fieldItem->widget()) fieldItem->widget()->ensurePolished();
        if (auto* label = qobject_cast<QLabel*>(labelItem->widget())) {
            label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            label->setMinimumHeight(fieldItem->sizeHint().height());
        }
    }
}

namespace {
// Qt keeps logical focus on the opener when a menu or source chooser closes.
// Only give buttons a visible focus cue when the user is navigating by keyboard.
class ButtonFocusIndicator final : public QObject {
public:
    explicit ButtonFocusIndicator(QApplication* app):QObject(app){app->installEventFilter(this);}
protected:
    bool eventFilter(QObject* target,QEvent* event) override {
        switch(event->type()){
        case QEvent::MouseButtonPress:
        case QEvent::TouchBegin:
            navigating_=false;mark(nullptr);break;
        case QEvent::KeyPress:{
            const auto key=static_cast<QKeyEvent*>(event)->key();
            if(key==Qt::Key_Tab || key==Qt::Key_Backtab || key==Qt::Key_Left || key==Qt::Key_Right ||
               key==Qt::Key_Up || key==Qt::Key_Down){
                navigating_=true;mark(qobject_cast<QAbstractButton*>(QApplication::focusWidget()));
            }
            break;
        }
        case QEvent::FocusIn:{
            if(!target->isWidgetType())break;
            const auto reason=static_cast<QFocusEvent*>(event)->reason();
            if(reason==Qt::MouseFocusReason)navigating_=false;
            if(reason==Qt::ShortcutFocusReason)navigating_=true;
            mark(navigating_?qobject_cast<QAbstractButton*>(target):nullptr);break;
        }
        default:break;
        }
        return false;
    }
private:
    bool navigating_=false;
    QPointer<QAbstractButton> marked_;
    void mark(QAbstractButton* next){
        if(marked_==next)return;
        auto apply=[](QAbstractButton* button,bool visible){
            if(!button)return;
            button->setProperty("showKeyboardFocus",visible);
            button->style()->unpolish(button);button->style()->polish(button);button->update();
        };
        auto old=marked_;marked_=next;apply(old,false);apply(marked_,true);
    }
};
class ComboWheelGuard final : public QObject {
public:
    explicit ComboWheelGuard(QComboBox* combo) : QObject(combo) { combo->installEventFilter(this); }
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type()!=QEvent::Wheel) return false;
        auto* combo = static_cast<QComboBox*>(object);
        auto* wheel = static_cast<QWheelEvent*>(event);
        for (auto* parent=combo->parentWidget(); parent; parent=parent->parentWidget()) {
            if (auto* scroll=qobject_cast<QAbstractScrollArea*>(parent)) {
                auto* viewport=scroll->viewport();
                QWheelEvent forwarded(viewport->mapFromGlobal(wheel->globalPosition()),wheel->globalPosition(),
                    wheel->pixelDelta(),wheel->angleDelta(),wheel->buttons(),wheel->modifiers(),wheel->phase(),wheel->inverted());
                QApplication::sendEvent(viewport,&forwarded); event->accept(); return true;
            }
        }
        event->ignore(); return true;
    }
};
class ComboListStyle final : public QProxyStyle {
public:
    ComboListStyle() : QProxyStyle("Fusion") {}
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* result) const override {
        if (hint == SH_ComboBox_Popup) return 0;
        return QProxyStyle::styleHint(hint, option, widget, result);
    }
};
class ComboItemDelegate final : public QStyledItemDelegate {
public:
    explicit ComboItemDelegate(QComboBox* combo) : QStyledItemDelegate(combo->view()), view_(combo->view()), combo_(combo) {
        auto* view = view_;
        view->installEventFilter(this); view->viewport()->installEventFilter(this);
    }
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(qMax(size.height(), 34));
        return size;
    }
protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        option->state &= ~(QStyle::State_MouseOver | QStyle::State_HasFocus);
        option->state &= ~QStyle::State_Selected;
        if (index.row() == combo_->currentIndex() && index.parent() == combo_->rootModelIndex())
            option->state |= QStyle::State_Selected;
        if (index == hovered_ || (keyboard_ && index == view_->currentIndex())) option->state |= QStyle::State_MouseOver;
    }
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::MouseMove) {
            keyboard_ = false;
            hovered_ = view_->indexAt(static_cast<QMouseEvent*>(event)->position().toPoint());
            view_->viewport()->update();
        } else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide) {
            hovered_ = {}; keyboard_ = false; view_->viewport()->update();
        } else if (event->type() == QEvent::KeyPress) {
            hovered_ = {}; keyboard_ = true; view_->viewport()->update();
        }
        return QStyledItemDelegate::eventFilter(object, event);
    }
private:
    QAbstractItemView* view_;
    QComboBox* combo_;
    QModelIndex hovered_;
    bool keyboard_ = false;
};
class ComboPopupSurface final : public QObject {
public:
    ComboPopupSurface(QWidget* popup, QComboBox* combo) : QObject(popup), popup_(popup), combo_(combo) { popup->installEventFilter(this); }
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Show) {
            QTimer::singleShot(0, this, [this] {
                if (!popup_->isVisible()) return;
                const auto bounds = combo_->screen()->availableGeometry();
                const int below = combo_->mapToGlobal(QPoint(0, combo_->height())).y() + 6;
                const int above = combo_->mapToGlobal(QPoint(0, 0)).y() - popup_->height() - 6;
                if (below + popup_->height() <= bounds.bottom() + 1) popup_->move(popup_->x(), below);
                else if (above >= bounds.top()) popup_->move(popup_->x(), above);
            });
        }
        if (event->type() == QEvent::Paint) {
            // The list draws the only border. A second rounded border plus an
            // integer window mask clipped its antialiased corners on Windows.
            QPainter painter(popup_);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(popup_->rect(), Qt::transparent);
            return true; // Suppress the native rectangular popup panel.
        }
        return false;
    }
private:
    QWidget* popup_;
    QComboBox* combo_;
};
}

void styleComboPopup(QComboBox* combo)
{
    new ComboWheelGuard(combo);
    auto* style = new ComboListStyle; style->setParent(combo); combo->setStyle(style);
    auto* list = new QListView(combo);
    list->setUniformItemSizes(true);
    list->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    combo->setView(list);
    combo->setMaxVisibleItems(8);
    // The native combo delegate paints a menu frame over QSS item styling.
    // A standard view delegate keeps hover/selection in the shared theme.
    combo->setItemDelegate(new ComboItemDelegate(combo));
    combo->view()->setMouseTracking(true);
    combo->view()->viewport()->setMouseTracking(true);
    auto* popup = combo->view()->window();
    // Windows only composites a translucent QWidget window when it is
    // frameless; otherwise transparent rounded corners can appear black.
    popup->setWindowFlag(Qt::FramelessWindowHint, true);
    popup->setWindowFlag(Qt::NoDropShadowWindowHint, true);
    popup->setAttribute(Qt::WA_TranslucentBackground);
    popup->setObjectName("ThemedComboPopup");
    auto palette = popup->palette();
    for (auto role : {QPalette::Window, QPalette::Base, QPalette::Button}) palette.setColor(role, QColor("#191e1c"));
    popup->setPalette(palette);
    if (auto* frame = qobject_cast<QFrame*>(popup)) frame->setFrameShape(QFrame::NoFrame);
    if (popup->layout()) {
        popup->layout()->setContentsMargins(0, 0, 0, 0);
        popup->layout()->setSpacing(0);
    }
    new ComboPopupSurface(popup, combo);
}

QString uiStyleSheet()
{
    static QPointer<ButtonFocusIndicator> focusIndicator;
    if(!focusIndicator && qApp)focusIndicator=new ButtonFocusIndicator(qApp);
    return QStringLiteral(R"(
QWidget { color: #edf5f2; font-family: "Segoe UI"; font-size: 10pt; }
QDialog, QWidget#RoomBrowser { background: #0c1110; }
QFileDialog QAbstractItemView {
    background: #151d1b; alternate-background-color: #18221e; color: #edf5f2;
    selection-background-color: #21645b; selection-color: #ffffff;
    border: 1px solid #35473f; border-radius: 6px; outline: 0;
}
QFileDialog QAbstractItemView::item { min-height: 28px; padding: 2px 4px; }
QFileDialog QAbstractItemView::item:hover { background: #20312c; }
QFileDialog QAbstractItemView::item:selected { background: #21645b; color: #ffffff; }
QFileDialog QHeaderView { background: #151d1b; }
QFileDialog QToolButton {
    background: #151d1b; color: #edf5f2; border: 1px solid #293631;
    border-radius: 6px; padding: 4px; min-width: 24px; min-height: 24px;
}
QFileDialog QToolButton:hover, QFileDialog QToolButton:checked { background: #20312c; border-color: #52746a; }
QFileDialog QToolButton[showKeyboardFocus="true"]:focus { border-color: #60786f; }
QFileDialog QToolButton#backButton { qproperty-icon: url(:/screenshare/ui/icons/chevron-left.svg); }
QFileDialog QToolButton#forwardButton { qproperty-icon: url(:/screenshare/ui/icons/chevron-right.svg); }
QFileDialog QToolButton#toParentButton { qproperty-icon: url(:/screenshare/ui/icons/chevron-up.svg); }
QScrollBar:horizontal { background: #101815; height: 10px; margin: 0; border: 0; }
QScrollBar::handle:horizontal { background: #40534a; border-radius: 5px; min-width: 24px; }
QScrollBar::handle:horizontal:hover { background: #60786f; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; border: 0; }
QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }
QAbstractScrollArea::corner { background: #151d1b; }
QFileDialog QSplitter::handle { background: #0c1110; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
QScrollBar:vertical { background: #101815; width: 10px; margin: 0; border: 0; }
QScrollBar::handle:vertical { background: #40534a; border-radius: 5px; min-height: 24px; }
QScrollBar::handle:vertical:hover { background: #60786f; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
QScrollBar#StreamSectionBar:disabled,
QScrollBar#StreamSectionBar::handle:vertical:disabled { background: transparent; }
QLineEdit, QComboBox, QSpinBox {
    background: #151d1b; color: #edf5f2; border: 1px solid #293631;
    border-radius: 6px; padding: 8px; min-height: 20px;
}
QComboBox { border-radius: 10px; padding-right: 36px; combobox-popup: 0; }
QFrame#ThemedComboPopup { background: transparent; border: 0; }
QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: top right; width: 32px; border: 0; }
QComboBox::down-arrow { image: url(:/screenshare/ui/icons/chevron-down.svg); width: 16px; height: 16px; }
QComboBox::down-arrow:on { image: url(:/screenshare/ui/icons/chevron-up.svg); }
QComboBox QAbstractItemView { background: #191e1c; color: #edf5f2; selection-background-color: #21645b; border: 1px solid #3c4b45; border-radius: 8px; padding: 4px; outline: 0; }
QComboBox QScrollBar:vertical { background: #191e1c; width: 10px; margin: 0; border: 0; }
QComboBox QScrollBar::handle:vertical { background: #727a76; min-height: 24px; border-radius: 5px; }
QComboBox QScrollBar::add-line:vertical, QComboBox QScrollBar::sub-line:vertical { height: 0; border: 0; }
QComboBox QScrollBar::add-page:vertical, QComboBox QScrollBar::sub-page:vertical { background: transparent; }
QComboBox QAbstractItemView::item { min-height: 34px; padding: 0 10px; border: 0; border-radius: 4px; }
QComboBox QAbstractItemView::item:hover { background: #2b3330; color: #ffffff; }
QComboBox QAbstractItemView::item:selected { background: #183d35; color: #8ce4d5; border: 0; }
QComboBox QAbstractItemView::item:selected:hover { background: #25584b; color: #c7fff2; }
QSpinBox { padding-right: 30px; }
QSpinBox::up-button, QSpinBox::down-button { subcontrol-origin: padding; width: 28px; border: 0; background: #20312c; }
QSpinBox::up-button { subcontrol-position: top right; border-top-right-radius: 6px; }
QSpinBox::down-button { subcontrol-position: bottom right; border-bottom-right-radius: 6px; }
QSpinBox::up-arrow { image: url(:/screenshare/ui/icons/chevron-up.svg); width: 14px; height: 14px; }
QSpinBox::down-arrow { image: url(:/screenshare/ui/icons/chevron-down.svg); width: 14px; height: 14px; }
QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: #365047; }
QCheckBox { spacing: 9px; min-height: 28px; padding: 0; outline: 0; }
QCheckBox::indicator { subcontrol-position: center left; }
QCheckBox::indicator { width: 18px; height: 18px; border: 1px solid #60786f; border-radius: 5px; background: #151d1b; }
QCheckBox::indicator:checked { background: #38d8c8; border-color: #38d8c8; image: url(:/screenshare/ui/icons/check.svg); }
QCheckBox::indicator:hover { border-color: #8aa99d; }
QCheckBox[showKeyboardFocus="true"]:focus { color: #ffffff; }
QPushButton { background: #151d1b; color: #edf5f2; border: 1px solid #293631; border-radius: 6px; padding: 9px 14px; }
QPushButton:hover { background: #20312c; border-color: #52746a; }
QPushButton:disabled { color: #73877f; background: #111815; }
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QPushButton[showKeyboardFocus="true"]:focus { border-color: #60786f; outline: 0; }
QLineEdit, QSpinBox { selection-background-color: #365047; selection-color: #edf5f2; }
QTableWidget { background: #151d1b; alternate-background-color: #18221e; gridline-color: #293631; border: 1px solid #293631; }
QHeaderView::section { background: #151d1b; color: #a3b5af; border: 0; padding: 8px; }
QTableWidget::item { padding: 6px; }
QTableWidget::item:selected { background: #21645b; }
QTabWidget::pane { border: 1px solid #293631; }
QTabBar::tab { background: #151d1b; padding: 10px 18px; }
QTabBar::tab:selected { border-bottom: 2px solid #38d8c8; }
QLabel#PageHeading { font-size: 23pt; font-weight: 650; }
QLabel#SessionTitle { font-size: 18pt; font-weight: 650; }
QWidget#RoomSession, QWidget#SessionDashboard, QWidget#SessionSettings { background: #0c1110; color: #edf5f2; }
QWidget#SessionSettingsOverlay { background: rgba(0,0,0,150); }
QWidget#SessionSettings { border-left: 1px solid #293631; }
QTabWidget#SessionSettingsTabs::pane { border: 0; border-top: 1px solid #293631; }
QTabWidget#SessionSettingsTabs QTabBar::tab { background: transparent; color: #a3b5af; padding: 12px 16px; border-top-left-radius: 8px; border-top-right-radius: 8px; border-bottom: 2px solid transparent; }
QPushButton#sessionMute { background: transparent; border: 0; padding: 0; }
QPushButton#sessionMute:hover { background: #263d33; }
QPushButton#sessionSettingsBack { background: transparent; border: 0; padding: 0; }
QPushButton#sessionSettingsBack:hover { background: #263d33; }
QTabWidget#SessionSettingsTabs QTabBar::tab:selected { color: #38d8c8; border-bottom-color: #38d8c8; }
QTabWidget#SessionSettingsTabs QTabBar::tab:hover { background: #192b24; }
QFrame#SettingsDivider { background: #293631; border: 0; }
QPushButton#sessionStreamAdvanced { background: transparent; border: 0; text-align: left; padding: 0; color: #c5d1cb; }
QPushButton#sessionStreamAdvanced:hover { background: #263d33; }
QWidget#SessionAdvancedContent { background: transparent; }
QDialog#RoomPasswordDialog, QDialog#SourcePickerDialog, QDialog#SessionDetailsPopup, QDialog#RemoveViewerDialog { background: rgba(0,0,0,150); color: #edf5f2; }
QWidget#SessionPopupPanel { background: #151d1b; border: 1px solid #35473f; border-radius: 10px; }
QDialog[homeDialog="true"] { background: rgba(0,0,0,136); }
QDialog[homeDialog="true"] QWidget#SessionPopupPanel { background: #252c2a; border: 1px solid #485751; border-radius: 12px; }
QDialog[homeDialog="true"] QWidget#FormCard { background: transparent; border: none; }
QDialog[homeDialog="true"] QLabel#SectionHeading { font-size: 17pt; font-weight: 600; }
QLineEdit#roomInvite:focus { border-color: #64c5b5; }
QPushButton#pasteInvite { background: transparent; color: #83e8db; border: 1px solid transparent; padding: 0; border-radius: 5px; }
QPushButton#pasteInvite:hover { background: #243d36; }
QPushButton#pasteInvite:pressed { background: #2a5149; }
QPushButton#pasteInvite[showKeyboardFocus="true"]:focus { border-color: #64c5b5; }
QPushButton#pasteInvite:disabled { color: #879d95; }
QPushButton[homeClose="true"] { padding: 0; background: transparent; border: 1px solid transparent; }
QPushButton[homeClose="true"]:hover, QPushButton[homeClose="true"][showKeyboardFocus="true"]:focus { background: #35473f; border-color: #526960; }
QTabWidget#SessionDetailsTabs::pane { border: 0; border-top: 1px solid #293631; }
QTabWidget#SessionDetailsTabs QTabBar::tab { background: transparent; color: #a3b5af; padding: 10px 18px; border-bottom: 2px solid transparent; }
QTabWidget#SessionDetailsTabs QTabBar::tab:selected { color: #8ce4d5; border-bottom-color: #38d8c8; }
QTabWidget#SessionDetailsTabs QTabBar::tab:hover { background: #20312c; }
QScrollArea#SessionDetailsScroll, QWidget#SessionDetailsOverview, QWidget#DetailsMetrics, QWidget#DetailsSection { background: transparent; border: 0; }
QLabel#DetailsSectionTitle { color: #edf5f2; font-size: 11pt; font-weight: 600; }
QLabel#DetailsCaption, QLabel#DetailsHint, QLabel#detailsNotice, QLabel#roomReportResult { color: #a3b5af; }
QLabel[detailValue="true"] { color: #edf5f2; font-weight: 600; }
QLabel#roomReportResult[reportError="true"] { color: #ffafa6; }
QLabel#MetricCaption, QLabel#SessionElapsed { color: #a3b5af; font-size: 9pt; }
QLabel#MetricValue, QLabel#SessionHealth { color: #edf5f2; font-size: 10pt; font-weight: 600; }
QLabel#PeerName { font-size: 12pt; font-weight: 600; }
QLabel#PeerAvatar { background: #16675c; border-radius: 20px; color: #edf5f2; font-size: 15pt; }
QPushButton#confirmSourceSelection { background: #126c61; color: #ffffff; }
QScrollArea#SessionControlsScroll { background: #121a17; border: 0; }
QSlider#sessionVolume::groove:horizontal, QSlider#defaultVolumeSlider::groove:horizontal, QSlider#voiceVolume::groove:horizontal { height: 4px; background: #40534a; border-radius: 2px; }
QSlider#sessionVolume::sub-page:horizontal, QSlider#defaultVolumeSlider::sub-page:horizontal, QSlider#voiceVolume::sub-page:horizontal { background: #38d8c8; border-radius: 2px; }
QSlider#sessionVolume::handle:horizontal, QSlider#defaultVolumeSlider::handle:horizontal, QSlider#voiceVolume::handle:horizontal { background: #38d8c8; width: 14px; margin: -5px 0; border-radius: 7px; }
QWidget#roomVoice QPushButton { padding: 0; color: #83e8db; border: 1px solid #395f52; background: #1a3029; border-radius: 8px; }
QWidget#roomVoice QPushButton#voiceLevels { border-top-right-radius: 0; border-bottom-right-radius: 0; }
QWidget#roomVoice QPushButton#voiceMic { border-left: 0; border-radius: 0; background: #252e2b; color: #f3c3b9; }
QWidget#roomVoice QPushButton#voiceMic[transmitting="true"] { background: #1a3029; color: #83e8db; }
QWidget#roomVoice QPushButton#leaveVoice { border-left: 0; border-top-left-radius: 0; border-bottom-left-radius: 0; background: #322421; }
QWidget#roomVoice QPushButton#leaveVoice:hover { background: #633932; }
QWidget#roomVoice QPushButton#voiceMic:hover, QWidget#roomVoice QPushButton#voiceLevels:hover, QWidget#roomVoice QPushButton#joinVoice:hover { background: #305548; }
QWidget#roomVoice QPushButton[showKeyboardFocus="true"]:focus { border: 1px solid #83d8c4; }
QLabel#SharedAvatar[speaking="true"] { border: 2px solid #82e6d0; }
QLabel#voiceAvatar { background: #30483f; border-radius: 13px; color: #e6f2ed; font-weight: 600; }
QWidget#SessionCard { background: #121a17; border: 1px solid #293631; border-radius: 8px; }
QWidget#roomLocalShareTile { background: #172b24; border: 1px solid #416c5b; border-radius: 7px; }
QWidget#roomLocalShareTile[liveShare="true"] { background: #18332b; border: 1px solid #427865; }

QWidget#shareTileDivider { background: #497263; border: none; }
QPushButton#shareRoomScreen, QPushButton#stopSharedScreen { color: #b5ead8; background: transparent; border: 1px solid transparent; border-radius: 5px; padding: 0 10px; }
QPushButton#stopSharedScreen { padding: 0; }
QPushButton#shareRoomScreen:hover, QPushButton#stopSharedScreen:hover { background: #244439; }
QPushButton#shareRoomScreen[showKeyboardFocus="true"]:focus, QPushButton#stopSharedScreen[showKeyboardFocus="true"]:focus { background: #305346; border-color: transparent; }
QPushButton#stopSharedScreen:hover { background: #513634; }
QPushButton#roomAudience { background: transparent; border: 1px solid transparent; color: #bfdfd2; padding: 0 4px; border-radius: 5px; }
QPushButton#roomAudience:hover, QPushButton#roomAudience[showKeyboardFocus="true"]:focus { background: #305346; border-color: transparent; }
QPushButton#roomAudience::menu-indicator { image: none; width: 0; }
QPushButton#roomScreenPicker { padding: 0 4px; }
QPushButton#roomScreenPicker[joinedControls="true"] { border-top-right-radius: 0; border-bottom-right-radius: 0; }
QPushButton#screenInputChevron { background: #1b342c; color: #bae4d4; border: 1px solid #578b77; border-left: 0; border-radius: 0; border-top-right-radius: 6px; border-bottom-right-radius: 6px; padding: 0; }
QPushButton#screenInputChevron:hover, QPushButton#screenInputChevron[showKeyboardFocus="true"]:focus { background: #284c40; border-color: #87d9c4; }
QWidget#roomActionBar { background: #121b18; border: 1px solid #2a3731; border-radius: 9px; }
QWidget#roomActionBar QPushButton#sessionFullscreen { padding: 0; border-top-left-radius: 0; border-bottom-left-radius: 0; }
QPushButton#sessionPictureInPicture { padding: 0; border: 1px solid #345148; background: #1b332c; border-top-right-radius: 0; border-bottom-right-radius: 0; }
QPushButton#sessionPictureInPicture:hover, QPushButton#sessionPictureInPicture[showKeyboardFocus="true"]:focus { background: #295247; border-color: #6fbda9; }
QLabel#roomHostBadge { background: #1a2c25; color: #9bd8ba; border: 1px solid #304b3c; border-radius: 5px; padding: 1px 5px; }
QLabel#roomHostBadge { font-size: 9pt; }
QPushButton#memberOptions { padding: 0; border-color: transparent; background: transparent; }
QPushButton#memberOptions:hover, QPushButton#memberOptions[showKeyboardFocus="true"]:focus { border-color: #476053; background: #24332b; }
QPushButton#memberOptions::menu-indicator { image: none; width: 0; }
QPushButton#leaveSharedRoom { color: #efbaae; background: #281e1c; border-color: #4b3330; }
QPushButton#leaveSharedRoom:hover { background: #392521; }
QLabel#roomEmptyTitle { color: #c5d5cc; font-size: 12pt; font-weight: 600; }
QPushButton#toggleSharedRoomPeople { padding: 0; border-radius: 10px; color: #acd8bf; background: #1a2c25; border: 1px solid #304b3c; }
QPushButton#toggleSharedRoomPeople:hover, QPushButton#toggleSharedRoomPeople[showKeyboardFocus="true"]:focus { background: #223b30; border-color: #68937e; }
QLabel#SharedAvatar { background: #263c34; border-radius: 15px; color: #e6f2ed; font-weight: 600; }
QLabel#memberName { color: #edf5f2; font-weight: 600; }
QLabel#memberActivity { color: #a3b5af; font-size: 9pt; }
QLabel#memberActivity[live="true"] { color: #80d2ba; font-size: 9pt; }
QLabel#SessionSourceSummary { font-size: 10pt; color: #c5d1cb; }
QLabel#roomPhase, QLabel#SessionConnection { color: #7bdbb8; }
QPushButton#stopRoom, QPushButton#confirmViewerRemoval { background: #a52b2b; color: #ffffff; border: 1px solid #c44747; padding: 10px 16px; }
QPushButton#stopRoom:hover, QPushButton#confirmViewerRemoval:hover { background: #bf3535; }
QPushButton#stopRoom:pressed, QPushButton#confirmViewerRemoval:pressed { background: #872222; }
QPushButton#confirmViewerRemoval:disabled { background: #4a2524; color: #b49896; border-color: #68413e; }
QPushButton#acceptPeerRequest, QPushButton#controllerAction, QPushButton#applyStream { background: #126c61; color: #ffffff; }
QPushButton#acceptPeerRequest:hover, QPushButton#controllerAction:hover, QPushButton#applyStream:hover, QPushButton#confirmSourceSelection:hover,
QPushButton#createV2Room:hover, QPushButton#joinV2Room:hover, QPushButton#joinWithPassword:hover { background: #177d70; color: #ffffff; }
QPushButton#acceptPeerRequest:pressed, QPushButton#controllerAction:pressed, QPushButton#applyStream:pressed, QPushButton#confirmSourceSelection:pressed,
QPushButton#createV2Room:pressed, QPushButton#joinV2Room:pressed, QPushButton#joinWithPassword:pressed { background: #0d5149; color: #ffffff; }
QPushButton#controllerAction:disabled, QPushButton#confirmSourceSelection:disabled { background: #263c35; color: #a3b5af; }
QPushButton#PeerCapability, QPushButton#removeRoomViewer { padding: 4px; border-radius: 7px; }
QPushButton#removeRoomViewer:hover { background: #442b2b; border-color: #9f5b5b; }
QPushButton#PeerCapability:checked { background: #194b43; border: 1px solid #38d8c8; }
QPushButton#PeerCapability:hover { background: #263c34; }
QPushButton#PeerCapability[pendingRequest="true"] { background: #40351f; border-color: #d6ad59; }
QPushButton#PeerCapability[pendingRequest="true"][requestPulse="true"] { background: #554423; border-color: #efc977; }
QPushButton#PeerCapability[pendingRequest="true"]:hover { background: #655027; }
QMenu#PeerRequestMenu { border-radius: 8px; background: #191e1c; color: #edf5f2; border: 1px solid #3c4b45; padding: 5px; }
QMenu#PeerRequestMenu::item { padding: 9px 14px; border-radius: 4px; }
QMenu#PeerRequestMenu::item:selected { background: #25584b; color: #c7fff2; }
QMenu[roomMenu="true"] { background: #151d1a; color: #edf5f2; border: 1px solid #3c4b45; border-radius: 8px; padding: 4px; }
QMenu#roomMemberMenu { padding: 4px 10px; }
QMenu[roomMenu="true"]::item { padding: 7px 14px; border-radius: 4px; }
QMenu[roomMenu="true"]::item:selected { background: #254438; }
QMenu[roomInputPopup="true"] { padding: 1px; }
QWidget#roomInputMenuBody { background: transparent; color: #edf5f2; }
QPushButton#denyViewerInput { padding: 1px 8px; }
QListWidget#roomAudienceNames { background: #151d1a; color: #edf5f2; border: none; }
QListWidget#roomAudienceNames::item { padding: 2px 7px; border-radius: 4px; }
QListWidget#roomAudienceNames::item:selected { background: #23463a; color: #b9f4dc; }
QWidget#roomInputMenuBody QToolButton[popupTabFocus="true"]:focus { border: 1px solid #83d8c4; }
QToolButton[inputChoice="true"] { background: #151d1b; color: #a3b5af; border: 1px solid transparent; border-radius: 8px; padding: 10px 3px; outline: 0; }
QToolButton[inputChoice="true"]:hover { background: #20312c; }
QToolButton[inputChoice="true"][controlState="requested"] { background: #40351f; }
QToolButton[inputChoice="true"][controlState="requested"]:hover { background: #554423; }
QToolButton[inputChoice="true"][controlState="granted"] { background: #17473d; }
QToolButton[inputChoice="true"][controlState="granted"]:hover { background: #25584b; }
QToolButton[inputChoice="true"][keyboardFocus="true"]:focus { border: 2px dashed #edf5f2; padding: 9px 2px; }
QLabel#SectionHeading, QLabel#HomeSectionTitle { color: #edf5f2; font-size: 13pt; font-weight: 650; }
QWidget#FormCard { background: #121a17; border: 1px solid #293631; border-radius: 8px; }
QLabel#OptionLabel { color: #c5d1cb; background: transparent; }
QPushButton#SegmentButton { background: #101815; border: 1px solid #30413a; border-radius: 7px; padding: 8px 12px; }
QPushButton#SegmentButton:checked { background: #17473d; border-color: #38d8c8; color: #8ce4d5; }
QPushButton#SegmentButton:hover { background: #263d33; }
QPushButton#SegmentButton:checked:hover { background: #25584b; }
QListWidget#SourceCards { background: transparent; border: 0; outline: 0; }
QPushButton#PresetCard { background: #101815; border: 1px solid #30413a; border-radius: 7px; padding: 0; }
QPushButton#PresetCard:checked { background: #153b34; border-color: #38d8c8; }
QPushButton#PresetCard:hover { background: #263d33; }
QPushButton#PresetCard:checked:hover { background: #204c42; }
QLabel#PresetTitle { font-weight: 600; }
QLabel#PresetDescription { font-size: 11px; }
QWidget#DisclosureCard { background: transparent; border: 0; }
QPushButton#OptionsDisclosure { background: transparent; color: #c5d1cb; border: 0; border-radius: 6px; padding: 0; text-align: left; }
QPushButton#OptionsDisclosure:hover { background: #263d33; }
QPushButton#roomBack { background: transparent; border: 0; padding: 6px 10px; color: #b7c8c0; font-size: 14px; }
QPushButton#roomBack:hover { background: #20312c; }
QPushButton#roomBack[compactBack="true"] { padding: 0; border: 1px solid #41524b; background: #252c29; }
QPushButton#roomBack[compactBack="true"]:hover { background: #33443e; }
QLineEdit#roomName { min-height: 22px; }
QPushButton#decreasePeople, QPushButton#increasePeople {
    padding: 0; background: #28312e; border: 1px solid #41524b; font-size: 18px;
}
QPushButton#decreasePeople { border-top-right-radius: 0; border-bottom-right-radius: 0; }
QPushButton#increasePeople { border-top-left-radius: 0; border-bottom-left-radius: 0; }
QPushButton#decreasePeople:hover, QPushButton#increasePeople:hover { background: #33443e; }
QPushButton#decreasePeople:pressed, QPushButton#increasePeople:pressed { background: #20463b; }
QPushButton#decreasePeople:disabled, QPushButton#increasePeople:disabled { color: #7b8d85; }
QSpinBox#createPeopleLimit { padding: 0; border-radius: 0; border: 1px solid #41524b; border-left: 0; border-right: 0; }
QSpinBox#createPeopleLimit::up-button, QSpinBox#createPeopleLimit::down-button { width: 0; }
QSpinBox#createPeopleLimit:focus, QPushButton#roomBack[compactBack="true"][showKeyboardFocus="true"]:focus,
QPushButton#decreasePeople[showKeyboardFocus="true"]:focus, QPushButton#increasePeople[showKeyboardFocus="true"]:focus {
    border-color: #83e8db;
}
QLabel#FormHint { color: #a3b5af; }
QLabel#gameMouseHint { color: #a3b5af; }
QLabel#InputShortcutsTitle { color: #a3b5af; font-size: 12px; font-weight: 600; }
QLabel#InputShortcutAction { color: #b7c8c0; font-size: 12px; }
QLabel[controlShortcutKey="true"] { color: #d8e7df; background: #1b2822; border: 1px solid #35473f; border-radius: 4px; padding: 2px 6px; font-size: 12px; font-weight: 600; }
QLabel#browserError, QLabel#profileError, QLabel#playbackError { color: #ffafa6; }
QLabel#browserError[joinPending="true"] { color: #a3b5af; }
QPushButton#createV2Room, QPushButton#joinV2Room, QPushButton#joinWithPassword {
    background: #126c61; color: #ffffff; font-weight: 650; min-height: 24px;
}
QWidget#AppShellWindow,
QStackedWidget#AppPageStack,
QWidget#HomeWindow,
QWidget#HomeContent {
    background: transparent;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QFrame#AppShellFrame {
    background: #0c1110;
    border: 1px solid #2d3533;
    border-radius: 12px;
}
QFrame#AppShellFrame[maximized="true"] {
    border-radius: 0;
}
QFrame#AppShellFrame[chromeHidden="true"] {
    background: #000000;
    border: 0;
    border-radius: 0;
}
QWidget#AppTitleBar {
    background: #101815;
    border: 0;
}
QLabel#TitleBrand { font-size: 11pt; font-weight: 700; margin-left: 8px; margin-right: 8px; }
QLabel#TitleVersion { color: #a3b5af; font-size: 11pt; }
QPushButton#TitleProfile, QPushButton#TitleSettings { font-size: 11pt; background: transparent; border: 0; }
QPushButton#TitleProfile[showKeyboardFocus="true"]:focus, QPushButton#TitleSettings[showKeyboardFocus="true"]:focus { background: #305346; border: 0; }
QPushButton#TitleProfile:hover, QPushButton#TitleSettings:hover { background: #24362f; border: 0; }
QPushButton#TitleProfile:pressed, QPushButton#TitleSettings:pressed { background: #304a40; }
QWidget#Toast {
    background: rgba(24, 27, 26, 240);
    border: 1px solid #3a4543;
    border-radius: 10px;
}
QLabel#ToastText {
    color: #eef3f1;
    font-size: 10pt;
    font-weight: 600;
    background: transparent;
    border: 0;
}
QPushButton#ViewerControlToggle {
    background: #20282a;
    color: #b7c5c1;
    border: 1px solid #2d3533;
    border-radius: 6px;
    padding: 2px 12px;
    font-size: 9pt;
}
QPushButton#ViewerControlToggle:hover {
    border-color: #3a4543;
}
QPushButton#ViewerControlToggle:checked {
    background: #2a6f56;
    color: #ffffff;
    border-color: #38b27e;
}
QPushButton#ViewerControlToggle:disabled {
    color: #5b6663;
    border-color: #232b29;
}
QLabel#ActiveViewerRequest {
    color: #f0b429;
    font-weight: 600;
}
QPushButton#WindowControlButton,
QPushButton#WindowCloseButton {
    background: transparent;
    border: 0;
    border-radius: 6px;
    padding: 0;
}
QPushButton#WindowControlButton:hover {
    background: #222a28;
}
QPushButton#WindowControlButton:pressed {
    background: #28322f;
}
QPushButton#WindowCloseButton:hover {
    background: #c64a4a;
}
QPushButton#WindowCloseButton:pressed {
    background: #a83b3b;
}
QFrame#HomeTopBar {
    background: #0c1110;
    border: 0;
}
QWidget#HomeContent {
    background: #0c1110;
}
QWidget#RoomWindow,
QWidget#RoomContent,
QFrame#RoomTopBar {
    background: #171a19;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QLabel#HomeBrand {
    color: #f4fbf9;
    font-size: 19pt;
    font-weight: 750;
    letter-spacing: 0;
}
QWidget#HomeBrandBlock {
    background: transparent;
    border: 0;
}
QLabel#HomeVersion {
    background: #1d2826;
    color: #7be1d8;
    border: 1px solid #2b514d;
    border-radius: 7px;
    padding: 3px 8px;
    font-size: 9.5pt;
    font-weight: 720;
}
QFrame#HomeDivider {
    color: #2d3533;
    background: #2d3533;
    border: 0;
}
QFrame#HomePanel {
    background: transparent;
    border: 0;
}
QLabel#HomeEmptyState { color: #d2dfda; font-size: 12pt; font-weight: 600; }
QLabel#HomeRoomCount { background: #20302b; color: #bdd5cc; border-radius: 11px; padding: 0 8px; }
QFrame#HomeRoomList { background: #141b19; border: 1px solid #2b3834; border-radius: 12px; }
QScrollArea#HomeRoomScroll, QScrollArea#HomeRoomScroll > QWidget, QScrollArea#HomeRoomScroll > QWidget > QWidget {
    background: transparent; border: none;
}
QFrame#HomeRoomRow { background: transparent; border-bottom: 1px solid #25312d; }
QFrame#HomeRoomRow:hover { background: #1a2824; }
QLabel#HomeInfoPrimary { color: #f4fbf9; font-size: 10.5pt; font-weight: 600; }
QLabel#HomeInfoSecondary, QLabel#HomeHostNickname { color: #a4b7af; font-size: 9.5pt; }
QLabel#HomeViewerCount, QLabel#HomePublicStatus { color: #b7c8c1; }
QLabel#HomeLockedStatus { color: #e7c68a; }
QPushButton#HomePrimary, QPushButton#HomeSecondary {
    border-radius: 13px; padding: 0;
    background: qlineargradient(x1:0,y1:0,x2:1,y2:1,stop:0 #18211e,stop:1 #1b2a26);
    border: 1px solid #33443e;
}
QPushButton#HomePrimary {
    background: qlineargradient(x1:0,y1:0,x2:1,y2:1,stop:0 #12332d,stop:1 #15423a);
    border-color: #2d665c;
}
QPushButton#HomePrimary:hover, QPushButton#HomeSecondary:hover,
QPushButton#HomePrimary[showKeyboardFocus="true"]:focus, QPushButton#HomeSecondary[showKeyboardFocus="true"]:focus {
    border-color: #6edbca;
}
QPushButton#HomePrimary:pressed { background: #1b4b41; }
QPushButton#HomeSecondary:pressed { background: #21362f; }
QLabel#HomeActionTitlePrimary, QLabel#HomeActionTitle { color: #eff5f3; font-size: 14pt; font-weight: 600; }
QLabel#HomeActionDetailPrimary, QLabel#HomeActionDetail { color: #bfceca; font-size: 10pt; }
QScrollArea#PreferenceScroll, QWidget#PreferenceBody { background: transparent; border: 0; }
QWidget#PreferenceGroup { background: #252c29; border: 1px solid #394640; border-radius: 9px; }
QFrame#PreferenceDivider { background: #36423e; border: 0; }
QLabel#shortcutHelp, QLabel#micTestStatus { color: #b5c6bf; }
QProgressBar#micTestLevel { border: none; border-radius: 2px; background: #43534d; }
QProgressBar#micTestLevel::chunk { border-radius: 2px; background: #83e8db; }
QLabel#shortcutHelp[warning="true"] { color: #ffb5ab; }
QWidget#ProfilePreferences QPushButton[recording] { padding: 0 4px; color: #83e8db; background: #1a2421; border: 1px solid #44544f; }
QWidget#ProfilePreferences QPushButton[recording]:hover,
QWidget#ProfilePreferences QPushButton[recording="true"],
QWidget#ProfilePreferences QPushButton[recording][showKeyboardFocus="true"]:focus { background: #25433b; border-color: #68d9c5; }
QWidget#ProfilePreferences QPushButton[clearShortcut="true"] { padding: 0; background: transparent; border: 0; }
QWidget#ProfilePreferences QPushButton[clearShortcut="true"]:hover,
QWidget#ProfilePreferences QPushButton[clearShortcut="true"][showKeyboardFocus="true"]:focus { background: #503933; }
QWidget#ProfilePreferences QPushButton[preferenceNav="true"] {
    text-align: left; padding: 0 12px; background: transparent; border: 1px solid transparent; border-radius: 6px;
}
QWidget#ProfilePreferences QPushButton[preferenceNav="true"]:hover { background: #31443c; }
QWidget#ProfilePreferences QPushButton[preferenceNav="true"]:checked {
    background: #25433b; border-color: #3a675a; color: #83e8db;
}
QWidget#ProfilePreferences QPushButton[preferenceNav="true"][showKeyboardFocus="true"]:focus { border-color: #83e8db; }
QWidget#ProfilePreferences QPushButton#preferencesBack { padding: 0; border-radius: 6px; }
QSpinBox#profileVolume { padding: 6px 4px; }
QSpinBox#profileVolume::up-button, QSpinBox#profileVolume::down-button { width: 0; }
QWidget#ProfilePreferences QCheckBox[roomSwitch="true"] { padding: 0; spacing: 0; }
QPushButton#HomeGhost {
    background: transparent;
    color: #9faaa6;
    border: 0;
    border-radius: 8px;
    padding: 8px 12px;
    font-weight: 700;
}
QPushButton#HomeGhost:hover {
    background: #232827;
    color: #edf5f2;
}
QPushButton#HomeTinyButton,
QPushButton#clearRoomSearch {
    background: transparent;
    color: #ffffff;
    border: 1px solid #3c615d;
    border-radius: 7px;
    padding: 7px 10px;
    font-weight: 720;
}
QPushButton#HomeTinyButton { background: #20332e; color: #d5f4ea; border-color: #34554b; font-weight: 500; padding: 0; }
QPushButton#HomeTinyButton:hover, QPushButton#HomeTinyButton[showKeyboardFocus="true"]:focus {
    background: #22483e; border-color: #62b6a6;
}
QPushButton#HomeTinyButton:pressed { background: #193b33; }
QPushButton#clearRoomSearch:hover {
    background: #203331;
}
QPushButton#HomeTinyButton:disabled { background: #1a2421; color: #9bada6; border-color: #26332f; }
QPushButton#clearRoomSearch:disabled {
    color: #a3b5af;
    border: 1px solid #2d3c3a;
}
QDialog#UpdateDialog {
    background: transparent;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QFrame#UpdateDialogFrame {
    background: #1a1f1e;
    border: 1px solid #303b38;
    border-radius: 10px;
}
QFrame#UpdateHeader {
    background: transparent;
    border: 0;
}
QScrollArea#UpdateBodyScroll,
QFrame#UpdateBodyContent,
QScrollArea#UpdateBodyScroll > QWidget > QWidget {
    background: transparent;
    border: 0;
}
QLabel#UpdateDownloadBadge {
    background: transparent;
    border: 3px solid #28ded3;
    border-radius: 27px;
}
QFrame#UpdateNotesFrame {
    background: #1d2422;
    border: 1px solid #303b38;
    border-radius: 8px;
}
QFrame#UpdateNoteRow {
    background: transparent;
    border: 0;
}
QFrame#UpdateSeparator,
QFrame#UpdateNoteDivider {
    background: #2c3533;
    border: 0;
    color: #2c3533;
}
QLabel#UpdateBullet {
    background: #28ded3;
    border: 0;
    border-radius: 4px;
}
QLabel#UpdateTitle {
    background: transparent;
    color: #f4fbf9;
    font-size: 20pt;
    font-weight: 780;
}
QLabel#UpdateVersion {
    background: transparent;
    color: #d9e4e1;
    font-size: 12.5pt;
    font-weight: 540;
}
QLabel#UpdateBody,
QLabel#UpdateNote,
QLabel#UpdateSecurity {
    background: transparent;
    color: #c4cfcb;
    font-size: 11pt;
    font-weight: 540;
}
QLabel#UpdateNote {
    color: #d7e0dd;
    font-size: 12pt;
}
QFrame#UpdateSecurityRow {
    background: transparent;
    border: 0;
}
QLabel#UpdateSecurity {
    color: #b8c4c0;
    font-size: 11.5pt;
}
QLabel#UpdateSecurityIcon {
    background: transparent;
    border: 0;
}
QLabel#UpdateStatus {
    background: transparent;
    color: #82dad2;
    font-size: 9.5pt;
    font-weight: 600;
}
QPushButton#UpdateCloseButton {
    background: transparent;
    border: 0;
    border-radius: 6px;
    padding: 0;
}
QPushButton#UpdateCloseButton:hover {
    background: #26302e;
}
QPushButton#UpdatePrimary {
    background: #168f82;
    color: #ffffff;
    border: 0;
    border-radius: 8px;
    padding: 0 18px;
    font-size: 12pt;
    font-weight: 780;
}
QPushButton#UpdatePrimary:hover {
    background: #1aa99a;
}
QPushButton#UpdatePrimary:pressed {
    background: #107468;
}
QPushButton#UpdatePrimary:disabled {
    background: #244743;
    color: #90aaa6;
}
QPushButton#UpdateSecondary {
    background: #202625;
    color: #edf5f2;
    border: 1px solid #353e3c;
    border-radius: 8px;
    padding: 0 18px;
    font-size: 11.5pt;
    font-weight: 740;
}
QPushButton#UpdateSecondary:hover {
    background: #26302e;
}
QPushButton#UpdateSecondary:disabled {
    color: #667470;
}
QProgressBar#UpdateProgress {
    background: #101413;
    border: 1px solid #2f3a37;
    border-radius: 6px;
    min-height: 24px;
    color: #f4fbf9;
    font-size: 9.5pt;
    text-align: center;
}
QProgressBar#UpdateProgress::chunk {
    background: #27c9bd;
    border-radius: 5px;
}
QWidget#RoomTransparentBlock,
QWidget#RoomFieldBlock,
QLabel#RoomIconLabel {
    background: transparent;
    border: 0;
}
QLabel#RoomHeaderTitle {
    background: transparent;
    border: 0;
    color: #f4fbf9;
    font-size: 18pt;
    font-weight: 760;
}
QLabel#RoomFieldTitle {
    background: transparent;
    border: 0;
    color: #b8c4c0;
    font-size: 10pt;
    font-weight: 650;
}
QLabel#RoomSettingLabel {
    background: transparent;
    border: 0;
    color: #c8d2cf;
    font-size: 10pt;
    font-weight: 650;
}
QLabel#RoomInlineStatus,
QLabel#RoomInlineStatusConnecting,
QLabel#RoomInlineStatusLive,
QLabel#RoomInlineStatusError {
    background: transparent;
    border: 0;
    color: #a9b5b1;
    font-size: 9pt;
    font-weight: 620;
}
QLabel#RoomInlineStatusConnecting {
    color: #ffd56a;
}
QLabel#RoomInlineStatusLive {
    color: #92e58e;
}
QLabel#RoomInlineStatusError {
    color: #ff9b94;
}
QLineEdit#RoomLargeInput,
QLineEdit#RoomSettingsInput,
QSpinBox#RoomSettingsInput,
QComboBox#RoomSettingsInput {
    background: #202625;
    color: #eef3f1;
    border: 1px solid #313c3a;
    border-radius: 6px;
    min-height: 34px;
    padding: 2px 10px;
    selection-background-color: #168f82;
}
QLineEdit#RoomLargeInput {
    min-height: 34px;
    font-size: 10pt;
}
QComboBox#RoomSettingsInput {
    padding: 2px 42px 2px 10px;
}
QComboBox#RoomSettingsInput::drop-down {
    subcontrol-origin: border;
    subcontrol-position: top right;
    width: 36px;
    background: #252b2a;
    border-left: 1px solid #313c3a;
    border-top-right-radius: 6px;
    border-bottom-right-radius: 6px;
}
QComboBox#RoomSettingsInput::down-arrow {
    image: url(:/screenshare/ui/icons/chevron-down.svg);
    width: 14px;
    height: 14px;
}
QComboBox#RoomSettingsInput QAbstractItemView {
    background: #202625;
    color: #eef3f1;
    border: 1px solid #313c3a;
    border-radius: 0;
    padding: 0;
    margin: 0;
    selection-background-color: #168f82;
    selection-color: #ffffff;
    outline: 0;
}
QComboBox#RoomSettingsInput QAbstractItemView::item {
    min-height: 30px;
    padding: 0 10px;
    background: #202625;
}
QComboBox#RoomSettingsInput QAbstractItemView::item:hover {
    background: #28302f;
}
QComboBox#RoomSettingsInput QAbstractItemView::item:selected {
    background: #168f82;
    color: #ffffff;
}
QComboBox#RoomSettingsInput QScrollBar:vertical {
    background: #202625;
    border: 0;
    width: 10px;
    margin: 0;
}
QComboBox#RoomSettingsInput QScrollBar::handle:vertical {
    background: #3c4946;
    border-radius: 5px;
    min-height: 24px;
}
QComboBox#RoomSettingsInput QScrollBar::handle:vertical:hover {
    background: #4d5c58;
}
QComboBox#RoomSettingsInput QScrollBar::add-line:vertical,
QComboBox#RoomSettingsInput QScrollBar::sub-line:vertical {
    background: transparent;
    border: 0;
    height: 0;
}
QComboBox#RoomSettingsInput QScrollBar::add-page:vertical,
QComboBox#RoomSettingsInput QScrollBar::sub-page:vertical {
    background: transparent;
}
QLineEdit#RoomLargeInput:disabled {
    color: #77837f;
    background: #1b201f;
}
QLineEdit#RoomLargeInput:focus,
QLineEdit#RoomSettingsInput:focus,
QSpinBox#RoomSettingsInput:focus,
QComboBox#RoomSettingsInput:focus {
    border: 1px solid #4ecfc2;
}
QCheckBox#RoomSwitch {
    background: transparent;
    border: 0;
    padding: 0;
    margin: 0;
    spacing: 0;
}
QCheckBox#RoomSwitch::indicator,
QCheckBox[roomSwitch="true"]::indicator {
    background: transparent;
    border: 0;
    width: 44px;
    height: 24px;
    image: url(:/screenshare/ui/icons/toggle-off.svg);
}
QCheckBox#RoomSwitch::indicator:checked,
QCheckBox[roomSwitch="true"]::indicator:checked {
    image: url(:/screenshare/ui/icons/toggle-on.svg);
}
QFrame#RoomSettingsPanel {
    background: #202625;
    border: 1px solid #303938;
    border-radius: 8px;
}
QWidget#RoomSettingRow,
QWidget#RoomSettingRowLast {
    background: transparent;
}
QWidget#RoomSettingRow {
    border-bottom: 1px solid #2a3331;
}
QWidget#RoomSettingRowLast {
    border: 0;
}
QPushButton#RoomStartButton {
    background: #168f82;
    color: #ffffff;
    border: 0;
    border-radius: 8px;
    padding: 10px 16px;
    font-size: 11pt;
    font-weight: 760;
}
QPushButton#RoomStartButton:hover {
    background: #1aa99a;
}
QPushButton#RoomStartButton:disabled {
    background: #25413d;
    color: #7e9691;
}
QPushButton#RoomSecondaryButton,
QPushButton#RoomSquareButton {
    background: #252b2a;
    color: #edf5f2;
    border: 1px solid #38413f;
    border-radius: 7px;
    padding: 6px 10px;
    font-weight: 700;
}
QPushButton#RoomBackButton {
    background: transparent;
    color: #cdd7d4;
    border: 0;
    border-radius: 7px;
    padding: 7px;
}
QPushButton#RoomSecondaryButton:hover,
QPushButton#RoomSquareButton:hover,
QPushButton#RoomBackButton:hover {
    background: #2c3331;
    border: 1px solid #4a5b58;
}
QWidget#ActiveShareWindow,
QWidget#ActiveContent,
QWidget#ActiveContentPage,
QWidget#ActiveTransparentBlock {
    background: #171a19;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QFrame#ActiveSettingsOverlay {
    background: rgba(4, 8, 9, 150);
    border: 0;
}
QFrame#ActiveCard,
QFrame#ActiveSettingsPanel {
    background: #202625;
    border: 1px solid #303938;
    border-radius: 8px;
}
QFrame#ActiveSettingsPanel {
    background: #1d2322;
    border-radius: 0;
}
QScrollArea#ActiveSettingsScroll,
QWidget#ActiveSettingsForm,
QScrollArea#ActiveSettingsScroll > QWidget,
QScrollArea#ActiveSettingsScroll > QWidget > QWidget {
    background: transparent;
    border: 0;
}
QScrollArea#ActiveSettingsScroll QScrollBar:vertical {
    background: transparent;
    border: 0;
    width: 8px;
    margin: 0;
}
QScrollArea#ActiveSettingsScroll QScrollBar::handle:vertical {
    background: #3c4946;
    border-radius: 4px;
    min-height: 24px;
}
QScrollArea#ActiveSettingsScroll QScrollBar::add-line:vertical,
QScrollArea#ActiveSettingsScroll QScrollBar::sub-line:vertical,
QScrollArea#ActiveSettingsScroll QScrollBar::add-page:vertical,
QScrollArea#ActiveSettingsScroll QScrollBar::sub-page:vertical {
    background: transparent;
    border: 0;
    height: 0;
}
QWidget#ActiveFooter {
    background: transparent;
    border-top: 1px solid #2a3331;
}
QLabel#ActiveTopTitle {
    background: transparent;
    color: #eef3f1;
    font-size: 10.5pt;
    font-weight: 680;
}
QLabel#ActiveTopMuted {
    background: transparent;
    color: #9daaa6;
    font-size: 10pt;
    font-weight: 620;
}
QLabel#ActiveTopSharing,
QLabel#ActiveTopLive,
QLabel#ActiveTopIdle,
QLabel#ActiveTopError {
    background: transparent;
    font-size: 10pt;
    font-weight: 760;
}
QLabel#ActiveTopLive {
    color: #8dde7b;
}
QLabel#ActiveTopSharing,
QLabel#ActiveTopIdle {
    color: #ffd56a;
}
QLabel#ActiveTopError {
    color: #ff9b94;
}
QLabel#ActiveTopControlActive {
    background: #5a1a1a;
    color: #ffd7d2;
    border: 1px solid #ff6a5f;
    border-radius: 11px;
    padding: 3px 12px;
    font-size: 10pt;
    font-weight: 760;
}
QLabel#ActiveHeroTitle {
    background: transparent;
    color: #f4fbf9;
    font-size: 16pt;
    font-weight: 760;
}
QLabel#ActiveSectionTitle {
    background: transparent;
    color: #f4fbf9;
    font-size: 12pt;
    font-weight: 740;
    padding: 0;
    margin: 0;
}
QLabel#ActiveMuted {
    background: transparent;
    color: #a9b5b1;
    font-size: 10pt;
    font-weight: 600;
}
QLabel#ActiveMetricValue {
    background: transparent;
    color: #f1f7f5;
    font-size: 10.5pt;
    font-weight: 730;
}
QLabel#ActiveGoodText,
QLabel#ActiveHealthGood,
QLabel#ActiveViewerDot {
    background: transparent;
    color: #8dde7b;
    font-size: 10.5pt;
    font-weight: 760;
}
QLabel#ActiveHealthWaiting {
    background: transparent;
    color: #ffd56a;
    font-size: 10.5pt;
    font-weight: 760;
}
QLabel#ActiveHealthError {
    background: transparent;
    color: #ff9b94;
    font-size: 10.5pt;
    font-weight: 760;
}
QLabel#ActiveViewerName {
    background: transparent;
    color: #eef3f1;
    font-size: 10pt;
    font-weight: 700;
}
QLabel#ActiveSettingsHeading {
    background: transparent;
    color: #f4fbf9;
    font-size: 10.5pt;
    font-weight: 760;
    margin-top: 8px;
}
QLabel#ActiveSettingsLabel {
    background: transparent;
    color: #a9b5b1;
    font-size: 9pt;
    font-weight: 650;
    margin-top: 2px;
}
QFrame#ActiveDivider {
    background: #2a3331;
    border: 0;
}
QWidget#ActiveMetricRow {
    background: transparent;
    border-top: 1px solid #2a3331;
}
QWidget#ActiveViewerArea {
    background: transparent;
}
QFrame#ActiveStatsTable {
    background: transparent;
    border: 0;
}
QFrame#ActiveMetricTile {
    background: #1b211f;
    border: 1px solid #2b3432;
    border-radius: 7px;
}
QWidget#ActiveMetricCell {
    background: transparent;
    border: 0;
}
QFrame#ActiveVerticalDivider {
    background: #2a3331;
    border: 0;
}
QWidget#ActiveViewerRow {
    background: transparent;
}
QPushButton#ActiveSecondaryButton,
QPushButton#ActiveFooterButton,
QPushButton#ActiveSquareButton {
    background: #1c2221;
    color: #edf5f2;
    border: 1px solid #33403d;
    border-radius: 7px;
    padding: 10px 14px;
    font-weight: 720;
}
QPushButton#ActiveSecondaryButton:hover,
QPushButton#ActiveFooterButton:hover,
QPushButton#ActiveSquareButton:hover {
    background: #26302d;
    border: 1px solid #4a5b58;
}
QPushButton#ActiveSecondaryButton:disabled {
    background: #1a1f1e;
    color: #67736f;
    border: 1px solid #28302f;
}
QPushButton#ActiveFooterButton {
    min-width: 170px;
    min-height: 44px;
}
QPushButton#ActiveStopButton {
    background: #8f2424;
    color: #ffffff;
    border: 1px solid #d04f45;
    border-radius: 8px;
    padding: 12px 22px;
    min-width: 300px;
    min-height: 46px;
    font-size: 11pt;
    font-weight: 770;
}
QPushButton#ActiveStopButton:hover {
    background: #a9302f;
}
QPushButton#ActiveStopButton:disabled {
    background: #4a2524;
    color: #b49896;
    border: 1px solid #6c3835;
}
QCheckBox#ActiveSettingsCheck {
    background: transparent;
    color: #c8d2cf;
    spacing: 10px;
    font-weight: 650;
}
QCheckBox#ActiveSettingsCheck::indicator {
    background: transparent;
    border: 0;
    width: 44px;
    height: 24px;
    image: url(:/screenshare/ui/icons/toggle-off.svg);
}
QCheckBox#ActiveSettingsCheck::indicator:checked {
    image: url(:/screenshare/ui/icons/toggle-on.svg);
}
QCheckBox#ActiveSettingsCheck:disabled {
    color: #7b8783;
}
QWidget#JoinRoomWindow,
QWidget#JoinRoomContent,
QWidget#JoinTransparentBlock {
    background: #171a19;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QLabel#JoinSectionTitle {
    background: transparent;
    color: #f4fbf9;
    font-size: 10.5pt;
    font-weight: 720;
}
QFrame#JoinRoomList,
QFrame#JoinAdvancedPanel {
    background: #202625;
    border: 1px solid #303938;
    border-radius: 8px;
}
QFrame#JoinRoomRow {
    background: transparent;
    border-bottom: 1px solid #2a3331;
}
QFrame#JoinRoomRow:hover {
    background: #242b29;
}
QLabel#JoinRoomName {
    background: transparent;
    color: #f4fbf9;
    font-size: 11.5pt;
    font-weight: 740;
}
QLabel#JoinRoomMeta {
    background: transparent;
    color: #a9b5b1;
    font-size: 9pt;
    font-weight: 600;
}
QLabel#JoinPublicStatus {
    background: transparent;
    color: #84e188;
    font-size: 9pt;
    font-weight: 730;
}
QLabel#JoinLockedStatus {
    background: transparent;
    color: #ffd56a;
    font-size: 9pt;
    font-weight: 730;
}
QPushButton#JoinRoomButton {
    background: #1c2221;
    color: #edf5f2;
    border: 1px solid #168f82;
    border-radius: 7px;
    padding: 8px 12px;
    font-weight: 760;
}
QPushButton#JoinRoomButton:hover {
    background: #203331;
    border: 1px solid #31c6b8;
}
QPushButton#JoinRoomButton:disabled {
    color: #67736f;
    border: 1px solid #28302f;
}
QLabel#JoinStatusIdle,
QLabel#JoinStatusConnecting,
QLabel#JoinStatusLive,
QLabel#JoinStatusError {
    background: transparent;
    border: 0;
    font-size: 9.5pt;
    font-weight: 680;
}
QLabel#JoinStatusIdle {
    color: #8dde7b;
}
QLabel#JoinStatusConnecting {
    color: #ffd56a;
}
QLabel#JoinStatusLive {
    color: #84e188;
}
QLabel#JoinStatusError {
    color: #ff9b94;
}
QWidget#ActiveWatchWindow,
QWidget#ActiveWatchContent {
    background: #171a19;
    color: #eef3f1;
    font-family: "Segoe UI", "Inter", Arial, sans-serif;
    font-size: 10pt;
}
QFrame#WatchPreviewPanel,
QFrame#WatchStatsPanel {
    background: #202625;
    border: 1px solid #303938;
    border-radius: 8px;
}
QFrame#WatchVolumePanel {
    background: transparent;
    border: 1px solid #303938;
    border-radius: 8px;
}
QFrame#WatchPreviewPanel {
    background: #111514;
}
QFrame#WatchPreviewPanel[streamFullscreen="true"] {
    background: #000000;
    border: 0;
    border-radius: 0;
}
QWidget#VideoFrameWidget {
    background: transparent;
    color: #a9b5b1;
}
QLabel#WatchPreviewStatus {
    background: transparent;
    color: #a9b5b1;
    font-size: 12pt;
    font-weight: 650;
}
QWidget#WatchStatRow {
    background: transparent;
    border-bottom: 1px solid #2a3331;
}
QLabel#WatchStatValue {
    background: transparent;
    color: #f1f7f5;
    font-size: 10.5pt;
    font-weight: 740;
}
QPushButton#WatchInlineButton {
    background: transparent;
    color: #edf5f2;
    border: 1px solid #33403d;
    border-radius: 7px;
    padding: 7px 10px;
    font-weight: 720;
}
QPushButton#WatchInlineButton:hover {
    background: #26302d;
    border: 1px solid #4a5b58;
}
QPushButton#WatchLeaveButton {
    background: #9f2727;
    color: #ffffff;
    border: 1px solid #d04f45;
    border-radius: 8px;
    padding: 0 16px;
    font-size: 10.5pt;
    font-weight: 770;
}
QPushButton#WatchLeaveButton:hover {
    background: #b33231;
}
QPushButton#WatchLeaveButton:disabled {
    background: #4a2524;
    color: #b49896;
    border: 1px solid #6c3835;
}
)");
}

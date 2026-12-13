#include "ui/RoomBrowserWindow.h"
#include "ui/AppPreferences.h"
#include "media/audio/WasapiPcmEndpoint.h"
#include "ui/SharedRoomPage.h"
#include <QNetworkReply>
#include <QJsonDocument>
#include "ui/SessionPopup.h"
#include "ui/RoomApplication.h"
#include "shared/RoomLink.h"
#include "shared/RoomEntryError.h"
#include "shared/RoomEndNotice.h"
#include "room/protocol/RoomProtocol.h"
#include "ui/Toast.h"
#include "ui/UiStyle.h"
#include "ui/SourcePickerDialog.h"
#include "ui/SourcePreviewLabel.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/win32_socket_init.h"
#include "rtc_base/logging.h"
#include <QApplication>
#include <QDialog>
#include <QPointer>
#include <QStackedWidget>
#include <QScrollArea>
#include <QSpinBox>
#include <QResizeEvent>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include "ui/HomeWindow.h"
#include <QVBoxLayout>
#include <QButtonGroup>
#include <QClipboard>
#include <QGridLayout>
#include <QListWidget>
#include <QScreen>
#include <QToolButton>
#include <QScrollBar>
#include <QPainter>
#include <QFile>
#include <QSvgRenderer>
#include <QAction>
#include <QThread>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QFrame>
#include <QHideEvent>
#include <QKeyEvent>
#include <atomic>
using namespace screenshare;
using namespace screenshare::room::qt;

namespace {
// One selected source, sampled at a modest cadence while the form is visible.
// This stays independent of the chooser's one-shot thumbnails and never falls
// back to another window or display if the selected source disappears.
class SelectedSourcePreview final : public SourcePreviewLabel {
    QVariantMap source_;
    bool enabled_, suspended_=false;
    QThread* worker_=nullptr;
    uint64_t revision_=0;
    void Refresh() {
        const auto revision=++revision_;
        if(worker_){worker_->requestInterruption();return;}
        if(!enabled_||suspended_||!isVisible()||source_.isEmpty())return;
        const auto source=source_;
        auto pending=std::make_shared<std::atomic_bool>(false);
        worker_=QThread::create([this,source,revision,pending] {
            try {
                CaptureConfig config;ConfigureCapturePreview(config,{640,360});config.allowDisplayFallback=false;
                config.backend=CaptureBackend::WindowsGraphicsCapture;
                config.sourceType=source.contains("window")?CaptureSourceType::Window:CaptureSourceType::Display;
                config.windowHandle=source.value("window").toULongLong();config.displayIndex=source.value("display").toInt();
                DesktopCapturer capture;capture.Start(config);
                while(!QThread::currentThread()->isInterruptionRequested()) {
                    const auto frame=capture.TryCaptureFrame(std::chrono::milliseconds(30));
                    if(capture.sourceState()==CaptureSourceState::Closed)break;
                    if(frame&&!frame->pixels.empty()&&!pending->exchange(true)) {
                        auto image=CapturePreviewImage(*frame,{640,360});
                        QMetaObject::invokeMethod(this,[this,image,revision,pending] {
                            pending->store(false);if(revision!=revision_||!isVisible())return;
                            setPixmap(QPixmap::fromImage(image));setProperty("previewReady",true);
                        },Qt::QueuedConnection);
                    }
                    WaitForCapturePreview(std::chrono::steady_clock::now()+CapturePreviewInterval);
                }
            }catch(...){}
            if(!QThread::currentThread()->isInterruptionRequested())QMetaObject::invokeMethod(this,[this,revision] {
                if(revision==revision_){setText("Preview unavailable. Choose another source");setProperty("previewReady",false);}
            },Qt::QueuedConnection);
        });
        connect(worker_,&QThread::finished,this,[this,revision] {
            auto* worker=worker_;worker_=nullptr;worker->deleteLater();
            if(revision!=revision_)Refresh();
        });worker_->start();
    }
public:
    explicit SelectedSourcePreview(bool enabled):enabled_(enabled) {
        setObjectName("createSourcePreview");setAccessibleName("Selected share source preview");
        setAlignment(Qt::AlignCenter);setFixedHeight(160);setMinimumWidth(0);setWordWrap(true);
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    }
    ~SelectedSourcePreview() override {if(worker_){worker_->requestInterruption();worker_->wait();delete worker_;}}
    void Select(QVariantMap source) {
        source_=std::move(source);setProperty("previewReady",false);
        if(enabled_)setText(source_.isEmpty()?"Choose a source to preview":"Loading preview...");
        else setPixmap(uiIcon(source_.contains("window")?"window":"display").pixmap(80,80));
        Refresh();
    }
    void Suspend(bool suspended){suspended_=suspended;Refresh();}
protected:
    void showEvent(QShowEvent* event) override {QLabel::showEvent(event);Refresh();}
    void hideEvent(QHideEvent* event) override {++revision_;if(worker_)worker_->requestInterruption();QLabel::hideEvent(event);}
};
class ContentButton final : public QPushButton {
public:
    using QPushButton::QPushButton;
    QSize sizeHint() const override { return layout() ? (layout()->sizeHint()+QSize(12,8)).expandedTo(QSize(0,36)) : QPushButton::sizeHint(); }
    QSize minimumSizeHint() const override { return sizeHint(); }
};
QIcon entryIcon(const QString& name, const QByteArray& color = "#b7c8c0") {
    return uiIcon(name,color);
}
QLabel* fieldLabel(const QString& text) {
    auto* label = new QLabel(text); label->setObjectName("OptionLabel"); return label;
}
QString passwordError(const QString& value) {
    if (screenshare::room::wire::ValidRoomPassword(value)) return {};
    return value.toUtf8().size() > 128 ?
        QStringLiteral("This password is too long. Try a shorter password; some letters and symbols take more space.") :
        QStringLiteral("Remove unsupported or control characters from the password.");
}
QWidget* optionField(const QString& text, QWidget* control) {
    auto* field = new QWidget;
    auto* layout = new QVBoxLayout(field); layout->setContentsMargins(0,0,0,0); layout->setSpacing(6);
    auto* label = fieldLabel(text); label->setBuddy(control);
    layout->addWidget(label); layout->addWidget(control); return field;
}
QWidget* peopleLimit(QSpinBox* viewers) {
    auto* editor = new QWidget;
    editor->setFixedWidth(128);
    auto* row = new QHBoxLayout(editor);
    row->setContentsMargins(0,0,0,0);
    row->setSpacing(0);
    auto* less = new QPushButton("−");
    auto* more = new QPushButton("+");
    less->setObjectName("decreasePeople");
    more->setObjectName("increasePeople");
    less->setAccessibleName("Decrease people limit");
    more->setAccessibleName("Increase people limit");
    for (auto* button : {less, more}) {
        button->setFixedSize(38, 40);
        button->setAutoRepeat(true);
    }
    auto* count = new QSpinBox;
    count->setObjectName("createPeopleLimit");
    count->setAccessibleName("People limit");
    count->setToolTip("Total people in the room, including you");
    count->setAlignment(Qt::AlignCenter);
    count->setButtonSymbols(QAbstractSpinBox::NoButtons);
    count->setFixedSize(52, 40);
    count->setRange(viewers->minimum()+1, viewers->maximum()+1);
    row->addWidget(less);
    row->addWidget(count);
    row->addWidget(more);
    QObject::connect(less, &QPushButton::clicked, count, &QSpinBox::stepDown);
    QObject::connect(more, &QPushButton::clicked, count, &QSpinBox::stepUp);
    QObject::connect(count, &QSpinBox::valueChanged, viewers, [=](int value) {
        less->setEnabled(value > count->minimum());
        more->setEnabled(value < count->maximum());
        viewers->setValue(value-1);
    });
    QObject::connect(viewers, &QSpinBox::valueChanged, count, [count](int value) { count->setValue(value+1); });
    count->setValue(viewers->value()+1);
    editor->setFocusProxy(count);
    return optionField("People limit", editor);
}
class HomeDialog : public SessionPopup {
public:
    HomeDialog(QWidget* home, const QString& title, const QString& name) : SessionPopup(title, home) {
        setObjectName(name + "Dialog");
        setProperty("homeDialog", true);
        setAccessibleName(title);
        auto* close = findChild<QPushButton*>();
        close->setObjectName("close" + name);
        close->setProperty("homeClose",true);
        close->setAutoDefault(false);
        close->setFixedSize(32,32);
    }
protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && visiblePanel() &&
            !visiblePanel()->geometry().contains(event->position().toPoint())) reject();
        event->accept();
    }
};

void passwordEye(QLineEdit* field) {
    auto* eye = field->addAction(entryIcon("eye"), QLineEdit::TrailingPosition);
    eye->setObjectName("togglePasswordVisibility"); eye->setCheckable(true); eye->setText("Show password");
    QObject::connect(eye, &QAction::toggled, field, [field, eye](bool visible) {
        field->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        eye->setIcon(entryIcon(visible ? "eye-off" : "eye")); eye->setText(visible ? "Hide password" : "Show password");
    });
}
QWidget* segments(const QStringList& labels, int selected, QWidget* owner, std::function<void(int)> change) {
    auto* widget = new QWidget(owner); widget->setObjectName("SegmentGroup");
    auto* layout = new QHBoxLayout(widget); layout->setContentsMargins(0,0,0,0); layout->setSpacing(6);
    auto* group = new QButtonGroup(widget); group->setExclusive(true);
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels[i]); button->setCheckable(true); button->setChecked(i == selected);
        button->setObjectName("SegmentButton"); button->setMinimumHeight(42);
        const QMap<QString, QString> icons{{"Public","globe"},{"Private","lock"},{"Display","display"},{"Window","window"},{"Gaming","gamepad"},{"Quality","quality"}};
        button->setIcon(entryIcon(icons.value(labels[i]))); button->setIconSize(QSize(20,20));
        group->addButton(button, i); layout->addWidget(button, 1);
    }
    QObject::connect(group, &QButtonGroup::idClicked, owner, std::move(change));
    return widget;
}
QWidget* disclosure(const QString& title, QWidget* content, QWidget* owner) {
    auto* block = new QWidget(owner); block->setObjectName("DisclosureCard");
    auto* layout = new QVBoxLayout(block); layout->setContentsMargins(0,0,0,0); layout->setSpacing(8);
    auto* toggle = new ContentButton; toggle->setText(title); toggle->setCheckable(true);
    toggle->setText({}); toggle->setAccessibleName(title); toggle->setObjectName("OptionsDisclosure");
    auto* row = new QHBoxLayout(toggle); row->setContentsMargins(6,6,6,6); row->setSpacing(8);
    auto* gear = new QLabel; gear->setPixmap(entryIcon("settings").pixmap(18,18));
    auto* label = new QLabel(title); auto* arrow = new QLabel; arrow->setPixmap(entryIcon("chevron-down").pixmap(14,14));
    for (auto* part : {gear,label,arrow}) { part->setAttribute(Qt::WA_TransparentForMouseEvents); row->addWidget(part); }
    label->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Preferred);
    toggle->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Fixed);
    layout->addWidget(toggle,0,Qt::AlignLeft);
    content->setObjectName("AdvancedOptionsContent"); layout->addWidget(content); content->hide();
    QObject::connect(toggle, &QPushButton::toggled, block, [arrow,content](bool open) {
        arrow->setPixmap(entryIcon(open ? "chevron-up" : "chevron-down").pixmap(14,14));
        content->setVisible(open);
    });
    return block;
}
}

// One overlay stays in place through admission, password retries and errors.
// Direct list joins normally finish before we need to show any progress UI.
class HomeJoinDialog final : public HomeDialog {
public:
    HomeJoinDialog(QWidget* home, const QString& id, const QString& draft)
        : HomeDialog(home, id.isEmpty() ? "Join with invite" : "Join room", "JoinRoom"),
          listed(!id.isEmpty()) {
        auto* row = new QHBoxLayout;
        invite = new QLineEdit(listed ? id : draft);
        invite->setObjectName("roomInvite");
        invite->setAccessibleName("Invite link or room ID");
        invite->setPlaceholderText("Invite link or room ID");
        invite->setMaxLength(512);
        row->addWidget(invite,1);
        auto* inlineActions = new QHBoxLayout(invite);
        inlineActions->setContentsMargins(11,0,5,0);
        auto* link = new QLabel;
        link->setPixmap(entryIcon("link").pixmap(16,16));
        link->setAttribute(Qt::WA_TransparentForMouseEvents);
        inlineActions->addWidget(link);
        inlineActions->addStretch();
        paste = new QPushButton(entryIcon("paste","#83e8db"),"Paste");
        paste->setObjectName("pasteInvite");
        paste->setAccessibleName("Paste invite from clipboard");
        paste->setCursor(Qt::PointingHandCursor);
        paste->setFixedSize(74,30);
        inlineActions->addWidget(paste);
        // Leave both decorations clear even as a long invite scrolls under the caret.
        invite->setTextMargins(25,0,paste->width()+3,0);
        connect(paste,&QPushButton::clicked,this,[this] {
            const auto text = QApplication::clipboard()->text().trimmed();
            invite->setFocus();
            if (text.isEmpty()) {
                feedback->setText("No invite text on the clipboard.");
                return;
            }
            invite->setText(text);
            invite->selectAll();
        });
        password = new QLineEdit;
        password->setEchoMode(QLineEdit::Password);
        password->setMaxLength(256);
        password->setPlaceholderText("Room password");
        password->setAccessibleName("Room password");
        password->setObjectName("joinPassword");
        passwordEye(password);
        row->addWidget(password,1);
        password->hide();
        body->addLayout(row);
        if (listed) invite->hide();
        auto* actions = new QHBoxLayout;
        feedback = new QLabel;
        feedback->setObjectName("browserError");
        feedback->setTextFormat(Qt::PlainText);
        feedback->setWordWrap(true);
        actions->addWidget(feedback,1);
        join = new QPushButton("Join");
        join->setObjectName("joinWithPassword");
        join->setFixedSize(116,42);
        actions->addWidget(join);
        body->addLayout(actions);
        for (auto* field : {invite,password}) {
            field->setFixedHeight(40);
            connect(field,&QLineEdit::returnPressed,join,&QPushButton::click);
            connect(field,&QLineEdit::textChanged,this,[this]{feedback->clear();});
        }
        for (auto* button : {paste,join}) button->setAutoDefault(false);
        setPanelSize({465,listed ? 154 : 200});
    }
    void reveal() {
        if (!isVisible()) open();
        if (join->isEnabled()) {
            if (!password->isHidden()) password->setFocus();
            else if (!listed) invite->setFocus();
            else join->setFocus();
        }
    }
    void askPassword(bool retry) {
        auto* title = findChild<QLabel*>("SectionHeading");
        title->setText("Room password");
        setAccessibleName(title->text());
        invite->hide();
        password->clear();
        password->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
        password->show();
        join->setText("Join room");
        setPanelSize({465,200});
        feedback->setText(retry ? "Incorrect password. Try again." : "");
        reveal();
    }
    void updateStatus(const QString& message, bool pending) {
        join->setEnabled(!pending);
        join->setText(pending ? "Joining…" : password->isHidden() ? "Join" : "Join room");
        invite->setReadOnly(pending);
        paste->setEnabled(!pending);
        password->setReadOnly(pending);
        if (pending) {
            password->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
            password->clear();
            if (isVisible()) setFocus();
        }
        feedback->setText(pending ? QString{} : message);
        if (!pending && !message.isEmpty()) reveal();
    }
    const bool listed;
    QLineEdit *invite, *password;
    QPushButton *paste, *join;
    QLabel* feedback;
};

RoomBrowserWindow::RoomBrowserWindow(QUrl origin, QtRoomSession::Factory factory, bool loopback, QString profileFile, bool enumerateSources)
    : origin_(std::move(origin)), factory_(std::move(factory)), loopback_(loopback), enumerateSources_(enumerateSources), profile_(profileFile), directory_(loopback) {
    setWindowTitle("ScreenShare — Rooms"); setStyleSheet(uiStyleSheet()); resize(900, 720);
    setObjectName("RoomBrowser");
    auto* outer = new QHBoxLayout(this); UiSpacing::applyPage(outer);
    entry_ = new QWidget;
    outer->addWidget(entry_);
    auto* layout = new QVBoxLayout(entry_);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(UiSpacing::SectionGap);
    heading_ = new QLabel("Create a room"); heading_->setObjectName("PageHeading"); layout->addWidget(heading_);
    auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    scroll->setObjectName("RoomBrowserScroll");
    auto* content = new QWidget; auto* body = new QVBoxLayout(content); body->setContentsMargins(0,0,0,0); body->setSpacing(UiSpacing::SectionGap);
    scroll->setWidget(content); layout->addWidget(scroll, 1);
    createPanel_ = new QWidget; createColumns_ = new QBoxLayout(QBoxLayout::TopToBottom, createPanel_);
    createColumns_->setSizeConstraint(QLayout::SetMinimumSize);
    createColumns_->setContentsMargins(0,0,0,0); createColumns_->setSpacing(UiSpacing::SectionGap);
    details_ = new QWidget; details_->setObjectName("FormCard"); createColumns_->addWidget(details_, 1);
    auto* fields = new QVBoxLayout(details_);
    fields->setSizeConstraint(QLayout::SetMinimumSize);
    fields->setContentsMargins(UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset);
    fields->setSpacing(UiSpacing::SectionGap);
    auto* detailsHeading = new QLabel("Room details"); detailsHeading->setObjectName("SectionHeading");
    fields->addWidget(detailsHeading); detailsHeading->hide();
    name_ = new QLineEdit("My room"); name_->setObjectName("roomName"); name_->setMaxLength(256);
    viewerLimit_ = new QSpinBox; viewerLimit_->setObjectName("createViewerLimit"); viewerLimit_->setRange(1,63); viewerLimit_->setValue(4);
    auto* capacity = peopleLimit(viewerLimit_);
    auto* first = new QHBoxLayout;
    first->setSpacing(UiSpacing::SectionGap);
    first->addWidget(optionField("Room name", name_), 1);
    first->addWidget(capacity);
    fields->addLayout(first);
    public_ = new QCheckBox(this); public_->setObjectName("publicRoom"); public_->setChecked(true); public_->hide();
    auto* visibility = segments({"Public", "Private"}, 0, details_, [this](int index) { public_->setChecked(index == 0); });
    visibility->setObjectName("RoomVisibility");
    connect(public_, &QCheckBox::toggled, visibility, [visibility](bool enabled) { visibility->findChild<QButtonGroup*>()->button(enabled ? 0 : 1)->setChecked(true); });
    auto* visibilityRow = new QVBoxLayout;
    visibilityRow->setSpacing(6);
    auto* labels = new QHBoxLayout;
    labels->addWidget(fieldLabel("Visibility"), 1);
    auto* hint = new QLabel("Listed on Home");
    hint->setObjectName("FormHint");
    labels->addWidget(hint);
    connect(public_, &QCheckBox::toggled, hint, [hint](bool listed) {
        hint->setText(listed ? "Listed on Home" : "Invite only");
    });
    visibilityRow->addLayout(labels);
    visibilityRow->addWidget(visibility);
    fields->addLayout(visibilityRow);
    password_ = new QLineEdit; password_->setObjectName("roomPassword"); password_->setEchoMode(QLineEdit::Password); password_->setMaxLength(256);
    password_->setPlaceholderText("Add a password");
    passwordEye(password_);
    auto* passwordPanel = optionField("Password (optional)", password_);
    passwordPanel->setObjectName("RoomPasswordPanel");
    fields->addWidget(passwordPanel);
    fields->addStretch();
    auto* stream = new QWidget; stream->setObjectName("FormCard"); createColumns_->addWidget(stream, 1);
    auto* streamFrame = new QVBoxLayout(stream); streamFrame->setContentsMargins(1,1,1,1);
    auto* streamScroll = new QScrollArea; streamScroll->setObjectName("StreamSectionScroll"); streamScroll->setWidgetResizable(true);
    // Keep the content width stable as advanced options add/remove overflow.
    streamScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* streamBar = streamScroll->verticalScrollBar();
    streamBar->setObjectName("StreamSectionBar");
    streamBar->setEnabled(false);
    connect(streamBar, &QScrollBar::rangeChanged, streamBar, [streamBar](int minimum, int maximum) {
        streamBar->setEnabled(maximum > minimum);
    });
    streamScroll->setFrameShape(QFrame::NoFrame); streamScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* streamContent = new QWidget; auto* streamBody = new QVBoxLayout(streamContent);
    streamScroll->setWidget(streamContent); streamFrame->addWidget(streamScroll);
    stream->setMinimumHeight(330);
    streamBody->setContentsMargins(20,16,20,16); streamBody->setSpacing(10);
    auto* sourceHeading = new QHBoxLayout;
    auto* streamHeading = new QLabel("Share source"); streamHeading->setObjectName("SectionHeading"); sourceHeading->addWidget(streamHeading, 1);
    source_ = new QComboBox; source_->setObjectName("captureSource"); source_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    source_->setParent(this); source_->hide();
    streamBody->addLayout(sourceHeading);
    auto* sourcePreview = new SelectedSourcePreview(enumerateSources_);streamBody->addWidget(sourcePreview);
    connect(source_, &QComboBox::currentIndexChanged, this, [this,sourcePreview] {sourcePreview->Select(source_->currentData().toMap());});
    auto* selectedSource = new QLabel; selectedSource->setObjectName("createSourceSummary");
    selectedSource->setTextFormat(Qt::PlainText); selectedSource->setWordWrap(true);
    selectedSource->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    streamBody->addWidget(selectedSource);
    connect(source_, &QComboBox::currentTextChanged, this, [this,selectedSource] {
        selectedSource->setText(source_->currentIndex() < 0 ? "Choose a display or window to share." : source_->currentText());
    });
    auto* chooseSource = new QPushButton("Choose source"); chooseSource->setObjectName("chooseCaptureSource");
    chooseSource->setIcon(entryIcon("display")); streamBody->addWidget(chooseSource);
    connect(chooseSource, &QPushButton::clicked, this, [this,sourcePreview] {
        if (auto* existing = findChild<QDialog*>("SourcePickerDialog")) { existing->open(); return; }
        media::CaptureSelection current;
        const auto data = source_->currentData().toMap();
        if (data.contains("window")) { current.kind = media::CaptureKind::Window; current.window = data["window"].toULongLong(); }
        else current.display = data["display"].toInt();
        auto* picker = new SourcePickerDialog(current, enumerateSources_, this, "Choose share source", "Use selected source");
        picker->setAttribute(Qt::WA_DeleteOnClose);
        sourcePreview->Suspend(true);
        connect(picker,&QDialog::finished,this,[sourcePreview]{sourcePreview->Suspend(false);});
        picker->chosen = [this,picker](media::CaptureSelection selected) {
            const auto data = selected.kind == media::CaptureKind::Window ?
                QVariantMap{{"window",QVariant::fromValue<qulonglong>(selected.window)}} : QVariantMap{{"display",selected.display}};
            auto index = source_->findData(data);
            if (index < 0) { index = source_->count(); source_->addItem(picker->selectedName(),data); }
            else source_->setItemText(index,picker->selectedName());
            source_->setCurrentIndex(index); SetError();
        };
        picker->open();
    });
    const auto preferences = profile_.streamPreferences();
    preset_ = new QComboBox; preset_->setObjectName("createPreset"); preset_->addItems({"Gaming — responsiveness", "Quality — detail"});
    preset_->setCurrentIndex(int(preferences.preset)); preset_->setParent(this); preset_->hide();
    auto* presets = segments({"Gaming", "Quality"}, preset_->currentIndex(), stream, [this](int index) { preset_->setCurrentIndex(index); });
    presets->setObjectName("StreamPresets");
    const QStringList descriptions{"Lower latency, smoother gameplay", "Higher quality, best for work"};
    for (int index = 0; index < 2; ++index) {
        auto* button = qobject_cast<QPushButton*>(presets->findChild<QButtonGroup*>()->button(index));
        const auto title = button->text(); button->setText({}); button->setIcon({});
        button->setObjectName("PresetCard"); button->setAccessibleName(title); button->setAccessibleDescription(descriptions[index]);
        button->setMinimumHeight(60); button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        auto* row = new QHBoxLayout(button); row->setContentsMargins(12,8,12,8); row->setSpacing(12);
        auto* icon = new QLabel; icon->setFixedSize(28,28); row->addWidget(icon);
        auto* text = new QVBoxLayout; text->setSpacing(3); auto* name = new QLabel(title); name->setObjectName("PresetTitle");
        auto* description = new QLabel(descriptions[index]); description->setObjectName("PresetDescription"); description->setWordWrap(true);
        text->addWidget(name); text->addWidget(description); row->addLayout(text,1);
        for (auto* label : {icon,name,description}) label->setAttribute(Qt::WA_TransparentForMouseEvents);
        const auto iconName = index == 0 ? "preset-gaming" : "preset-quality";
        auto refresh = [button,icon,name,description,iconName] {
            const bool selected = button->isChecked();
            icon->setPixmap(entryIcon(iconName, selected ? "#38d8c8" : "#b7c8c0").pixmap(28,28));
            name->setStyleSheet(selected ? "color: #68dfd1; background: transparent; border: 0;" : "color: #edf5f2; background: transparent; border: 0;");
            description->setStyleSheet(selected ? "color: #84c2b9; background: transparent; border: 0;" : "color: #a3b5af; background: transparent; border: 0;");
        };
        connect(button,&QPushButton::toggled,button,refresh); refresh();
    }
    connect(preset_, &QComboBox::currentIndexChanged, presets, [presets](int index) { if(auto* button = presets->findChild<QButtonGroup*>()->button(index)) button->setChecked(true); });
    streamBody->addWidget(optionField("Streaming preset", presets));
    resolution_ = new QComboBox; resolution_->setObjectName("createResolution");
    fps_ = new QComboBox; fps_->setObjectName("createFps");
    bitrate_ = new QComboBox; bitrate_->setObjectName("createBitrate");
    StreamFields{preset_, resolution_, fps_, bitrate_}.populate(preferences);
    audio_ = new QComboBox; audio_->addItems({"Shared source audio", "Microphone", "No shared audio", "System audio"});
    audio_->setToolTip("Window sharing captures the selected app's audio, including its child processes. Display sharing captures system audio.");
    auto* quality = new QGridLayout; quality->setSpacing(12);
    quality->addWidget(optionField("Resolution", resolution_),0,0); quality->addWidget(optionField("Frame rate", fps_),0,1);
    quality->addWidget(optionField("Bitrate", bitrate_),1,0); quality->addWidget(optionField("Shared audio", audio_),1,1);
    quality->setColumnStretch(0,1); quality->setColumnStretch(1,1); streamBody->addLayout(quality);
    streamBody->addWidget(disclosure("Advanced settings", optionField("Viewer limit", viewerLimit_), stream)); streamBody->addStretch();
    body->addWidget(createPanel_,1);
    joinPanel_ = new QWidget; joinBody_ = new QVBoxLayout(joinPanel_); joinBody_->setContentsMargins(0,0,0,0); joinBody_->setSpacing(16);
    roomId_ = new QLineEdit; roomId_->setObjectName("joinRoomId"); roomId_->setMaxLength(512);
    roomId_->setPlaceholderText("Paste a room link or room ID"); joinBody_->addWidget(fieldLabel("Room link"));
    roomId_->addAction(entryIcon("link"), QLineEdit::LeadingPosition);
    auto* linkRow = new QHBoxLayout; linkRow->setSpacing(10); linkRow->addWidget(roomId_, 1);
    auto* paste = new QPushButton("Paste"); paste->setObjectName("pasteRoomLink"); paste->setIcon(entryIcon("paste")); linkRow->addWidget(paste);
    connect(paste, &QPushButton::clicked, this, [this] {
        if (joinState_ != JoinState::Idle) { CancelJoin(); return; }
        roomId_->setText(QApplication::clipboard()->text().trimmed().left(512)); roomId_->setFocus();
    });
    auto* join = new QPushButton("Join room"); join->setObjectName("joinV2Room"); linkRow->addWidget(join); joinBody_->addLayout(linkRow);
    body->addWidget(joinPanel_);
    rooms_ = new RoomDirectoryWidget([this] { directory_.Stop(); directory_.Start(origin_); },
        [this](const QString& id) { JoinListedRoom(id); }, this);
    rooms_->setObjectName("publicRooms"); rooms_->setMinimumHeight(260);
    directoryPanel_ = rooms_; body->addWidget(directoryPanel_,1);
    error_ = new QLabel; error_->setObjectName("browserError"); error_->setTextFormat(Qt::PlainText); error_->setWordWrap(true);
    actionFooter_ = new QWidget;
    auto* actions = new QHBoxLayout(actionFooter_); actions->setContentsMargins(0,0,0,0); actions->addWidget(error_, 1);
    auto* create = new QPushButton("Create && start sharing"); create->setObjectName("createV2Room"); actions->addWidget(create);
    layout->addWidget(actionFooter_);
    error_->ensurePolished();error_->setMinimumHeight(error_->fontMetrics().lineSpacing()*2);
    connect(create, &QPushButton::clicked, this, [this] { Launch(true); });
    for (auto* field : {name_, password_})
        connect(field, &QLineEdit::returnPressed, this, [this,create] { if (createDialog_) create->click(); });
    connect(join, &QPushButton::clicked, this, [this] { Launch(false); });
    directory_.changed = [this](const auto& value) {
        Refresh(value);
        if (directoryChanged) directoryChanged(value);
        if (closing_ && !closedNotified_ && !inRoom() && !directory_.running()) QTimer::singleShot(0, this, [this] { close(); });
    };
    for (auto* optionForm : findChildren<QFormLayout*>()) alignOptionRows(optionForm);
    for (auto* combo : findChildren<QComboBox*>()) styleComboPopup(combo);
    // Measure after parenting/polish, including stylesheet fonts and padding.
    // Reserve the widest action states so progress never moves the invite.
    for(auto* control:{static_cast<QWidget*>(roomId_),static_cast<QWidget*>(paste),static_cast<QWidget*>(join)})control->ensurePolished();
    paste->setText("Cancel");paste->setMinimumWidth(paste->sizeHint().width());paste->setText("Paste");
    join->setText("Cancelling…");join->setMinimumWidth(join->sizeHint().width());join->setText("Join room");
    const auto actionHeight=std::max({42,roomId_->sizeHint().height(),paste->sizeHint().height(),join->sizeHint().height()});
    for(auto* control:{static_cast<QWidget*>(roomId_),static_cast<QWidget*>(paste),static_cast<QWidget*>(join)})control->setFixedHeight(actionHeight);
    create->setEnabled(false); create->setText("Checking service…"); stream->hide();
    OpenCreate();
    // A released single-host service remains usable until its shared-room
    // migration is installed. The feature check carries no credentials.
    auto* network = new QNetworkAccessManager(this);
    auto health = origin_; health.setPath("/v2/health");
    QNetworkRequest request(health); request.setTransferTimeout(5000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("X-ScreenShare-Shared-Rooms","1");
    auto* reply = network->get(request); reply->setReadBufferSize(4097);
    connect(reply,&QNetworkReply::readyRead,reply,[reply]{ if (reply->bytesAvailable()>4096) reply->abort(); });
    connect(reply,&QNetworkReply::finished,this,[this,reply,network,stream,create,detailsHeading,capacity]{
        const bool supported = reply->error()==QNetworkReply::NoError &&
            QJsonDocument::fromJson(reply->read(4096)).object()["sharedRooms"]==true;
        network->deleteLater();
        if (closing_) return;
        checkingService_=false; create->setEnabled(true);
        if (!supported) {
            const bool showingCreate = createDialog_ != nullptr;
            if (createDialog_) createDialog_->accept(); // Keep the draft for the classic form.
            capacity->hide(); detailsHeading->show();
            create->setText("Create && start sharing"); stream->show();
            UpdateEntryLayout();
            if (!createPanel_->isHidden()) RefreshSources();
            if (showingCreate) presentPage(this);
            return;
        }
        sharedAvailable_=true; directory_.UseSharedRooms();
        create->setText("Create room"); stream->hide();
        UpdateEntryLayout();
    });
}
RoomBrowserWindow::~RoomBrowserWindow() = default;
void RoomBrowserWindow::revokeControl() {
    if (active_) active_->revokeControl();
    if (shared_) shared_->revokeControl();
}
void RoomBrowserWindow::resizeEvent(QResizeEvent* event) {
    createColumns_->setDirection(event->size().width() >= 780 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    QWidget::resizeEvent(event);
}
void RoomBrowserWindow::OpenPreferences(bool playback, QWidget* owner) {
    if (closing_ || createDialog_ || joinDialog_) return;
    if (!owner) owner = window();
    if (auto* existing = owner->findChild<QWidget*>("ProfilePreferences")) {
        static_cast<AppPreferences*>(existing)->openGeneral(!playback);
        return;
    }
    auto* dialog = new AppPreferences(owner, profile_, shortcuts_);
    auto* stack = owner->findChild<QStackedWidget*>("AppPageStack");
    QPointer<QWidget> previous = stack ? stack->currentWidget() : nullptr;
    QPointer<QWidget> previousFocus = QApplication::focusWidget();
    const bool keptDirectory = keepDirectoryOnHide;
    if (stack) keepDirectoryOnHide = true;
    dialog->back = [this, stack, dialog, previous, previousFocus, keptDirectory] {
        keepDirectoryOnHide = keptDirectory;
        if (stack) {
            if (stack->currentWidget() == dialog && previous) stack->setCurrentWidget(previous);
            stack->removeWidget(dialog);
        }
        dialog->setObjectName({});
        dialog->hide();
        dialog->deleteLater();
        if (previousFocus && previousFocus->isVisible()) previousFocus->setFocus();
    };
    dialog->nicknameChanged = [this](const QString& name, QLabel* warning) {
        if (active_) {
            active_->profileNicknameResult = [label = QPointer<QLabel>(warning)](const QString& message) {
                if (label) { label->setText(message); label->setVisible(!message.isEmpty()); }
            };
            active_->setProfileNickname(name);
        }
        if (shared_) shared_->setNickname(name);
        if (profileChanged) profileChanged();
    };
    dialog->automaticUpdatesChanged = automaticUpdatesChanged;
    dialog->voiceChanged = [this](bool show) { if (shared_) shared_->setVoiceVisible(show); };
    dialog->listDevices = listDevices;
    if (!loopback_) dialog->micTestDevices = screenshare::media::WasapiVoiceEndpoints;
    if (shared_) dialog->micTestEcho = shared_->micTestEcho();
    dialog->suppressionChanged = [this](auto level) { if (shared_) shared_->setNoiseSuppression(level); };
    dialog->micTestActive = [room = QPointer(shared_.get()), classic = QPointer(active_.get())](bool active, bool restore) -> QString {
        if (room) return room->setMicTestActive(active, restore);
        if (active && classic) {
            const auto& session = classic->session();
            const auto status = session.status();
            if (status.host && (session.audioPending() || status.audio.selected.kind != screenshare::media::AudioKind::None))
                return "Turn off shared audio before testing your microphone.";
        }
        return {};
    };
    dialog->inputChanged = [this](const QByteArray& key) { if (shared_) shared_->setInputDevice(key); };
    dialog->voiceOutputChanged = [this](const QString& id) { if (shared_) shared_->setVoiceOutputDevice(id); };
    dialog->outputChanged = [this](const QString& id, const QString& name) {
        if (shared_) shared_->setOutputDevice(id,name);
        if (active_) active_->setOutputDevice(id,name);
    };
    if (stack) {
        stack->addWidget(dialog); stack->setCurrentWidget(dialog); dialog->show();
    } else dialog->show();
    dialog->openGeneral(!playback);
}
void RoomBrowserWindow::RefreshSources() {
    const auto previous = source_->currentData();
    source_->clear();
    if (!enumerateSources_) source_->addItem("Default display", QVariantMap{{"display", 0}});
    else try {
        for (const auto& display : DesktopCapturer::EnumerateDisplays()) if (display.attachedToDesktop) {
            source_->addItem(QString("Display %1 · %2 × %3").arg(display.index + 1).arg(display.right-display.left).arg(display.bottom-display.top), QVariantMap{{"display", display.index}});
            source_->setItemData(source_->count()-1, QString::fromStdWString(display.outputName), Qt::UserRole+1);
        }
        for (const auto& window : DesktopCapturer::EnumerateWindows())
            source_->addItem(QString::fromStdWString(window.title), QVariantMap{{"window", QVariant::fromValue<qulonglong>(window.handle)}});
    } catch (...) { source_->clear(); }
    if (previous.isValid()) source_->setCurrentIndex(source_->findData(previous));
    if (!source_->count()) SetError("No capture sources available. Refresh to try again.");
}
void RoomBrowserWindow::JoinListedRoom(const QString& id) {
    if (inRoom() || closing_) return;
    SetError();
    if (roomId_->text() != id) password_->clear();
    roomId_->setText(id);
    Launch(false);
}
void RoomBrowserWindow::PromptPassword() {
    if (joinDialog_) {
        joinDialog_->askPassword(passwordRejected_);
        return;
    }
    if(findChild<QDialog*>("RoomPasswordDialog"))return;
    if(presentPage)presentPage(this);else show();
    auto* dialog=new SessionPopup("Room password",this);dialog->setObjectName("RoomPasswordDialog");dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setPanelSize(QSize(480,300));
    connect(dialog,&QDialog::finished,dialog,&QObject::deleteLater);
    auto* body=dialog->body;
    auto* title=new QLabel(passwordRejected_?"Incorrect password. Try again.":"Enter room password");
    title->setObjectName("joinPasswordFeedback");title->setTextFormat(Qt::PlainText);title->setWordWrap(true);
    title->setMinimumHeight(title->fontMetrics().lineSpacing()*2);body->addWidget(title);
    auto* field = new QLineEdit; field->setObjectName("joinPassword"); field->setEchoMode(QLineEdit::Password); field->setMaxLength(256);
    // Keep over-limit pastes invalid instead of silently turning them into a
    // different, admissible 128-byte password before validation.
    field->setPlaceholderText("Password"); passwordEye(field); body->addWidget(field);
    auto* actions = new QHBoxLayout; actions->addStretch();
    auto* cancel = new QPushButton("Cancel"); cancel->setObjectName("cancelRoomPassword");
    auto* join = new QPushButton("Join room"); join->setObjectName("joinWithPassword"); join->setDefault(true);
    for (auto* button : {cancel, join}) { button->setFixedSize(110,42); actions->addWidget(button); }
    body->addLayout(actions);
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(join, &QPushButton::clicked, dialog, [this, dialog, field, title] {
        if (field->text().isEmpty()) { field->setFocus(); return; }
        const auto message=passwordError(field->text());
        if (!message.isEmpty()) { title->setText(message);field->setFocus();return; }
        password_->setText(field->text()); field->clear(); dialog->accept(); Launch(false);
    });
    dialog->open(); field->setFocus();
}
void RoomBrowserWindow::ShowBackButton() {
    auto* button = new QPushButton("Home", this); button->setObjectName("roomBack");
    button->setIcon(entryIcon("back")); button->setIconSize(QSize(24,24)); button->setMinimumHeight(42); button->setFlat(true);
    auto* body = static_cast<QVBoxLayout*>(entry_->layout()); body->removeWidget(heading_);
    auto* header = new QHBoxLayout; header->setSpacing(20); header->addWidget(button); header->addWidget(heading_); header->addStretch();
    body->insertLayout(0,header);
    UpdateEntryLayout();
    connect(button, &QPushButton::clicked, this, [this] {
        password_->clear();
        if (joinState_ != JoinState::Idle) { CancelJoin(true); return; }
        if (back) back();
    });
}
void RoomBrowserWindow::SetError(const QString& message) {
    if (joinDialog_) {
        joinDialog_->updateStatus(message,joinState_ != JoinState::Idle);
        return;
    }
    error_->setText(message);
    error_->setProperty("joinPending", joinState_ != JoinState::Idle);
    error_->style()->unpolish(error_);error_->style()->polish(error_);error_->update();
    actionFooter_->show(); // Reserve feedback space on Join as well as Create.
}
void RoomBrowserWindow::SetJoinState(JoinState state) {
    joinState_ = state;
    const bool pending = state != JoinState::Idle;
    roomId_->setReadOnly(pending); rooms_->setEnabled(!pending);
    auto* join = findChild<QPushButton*>("joinV2Room");
    join->setText(!pending?"Join room":state==JoinState::Joining?"Joining…":"Cancelling…");
    join->setEnabled(!pending);
    auto* cancel = findChild<QPushButton*>("pasteRoomLink");
    cancel->setText(pending?"Cancel":"Paste");cancel->setIcon(entryIcon(pending?"window-close":"paste"));
    cancel->setAccessibleName(pending?"Cancel joining room":"Paste room invite");
    cancel->setToolTip(pending?"Cancel this join attempt":"Paste a room link or room ID");
    cancel->setEnabled(!pending || state==JoinState::Joining);
    SetError(!pending?QString{}:state==JoinState::Joining?"Joining room…":"Cancelling join…");
    if (state==JoinState::Joining && !joinDialog_) cancel->setFocus();
}
void RoomBrowserWindow::CancelJoin(bool returnHome) {
    if (joinState_==JoinState::Idle || !inRoom()) return;
    SetJoinState(returnHome || joinState_==JoinState::ReturningHome ? JoinState::ReturningHome : JoinState::Cancelling);
    passwordRetry_=false;passwordRejected_=false;joinFailure_.clear();password_->clear();
    if (active_) active_->close(); else shared_->close();
}
void RoomBrowserWindow::UpdateEntryLayout() {
    if (createDialog_) return;
    const bool compact = !createPanel_->isHidden() && (checkingService_ || sharedAvailable_);
    entry_->setMaximumWidth(compact ? 548 : QWIDGETSIZE_MAX);
    // The scroll area also hosts the directory and the classic source picker.
    // Limit it to the shared form's natural height, not the previous page's size.
    auto* scroll = findChild<QScrollArea*>("RoomBrowserScroll");
    scroll->setMaximumHeight(compact ? createPanel_->sizeHint().height() : QWIDGETSIZE_MAX);
    layout()->setAlignment(entry_, compact ? Qt::AlignVCenter : Qt::Alignment{});
    if (auto* backButton = findChild<QPushButton*>("roomBack")) {
        backButton->setAccessibleName("Back to Home");
        backButton->setToolTip("Back to Home");
        backButton->setText(compact ? "" : "Home");
        backButton->setIcon(entryIcon(compact ? "chevron-left" : "back"));
        backButton->setProperty("compactBack", compact);
        backButton->style()->unpolish(backButton);
        backButton->style()->polish(backButton);
        backButton->setFixedSize(compact ? QSize(40,40) : QSize(backButton->sizeHint().width(),42));
    }
    findChild<QPushButton*>("createV2Room")->setMinimumWidth(compact ? 132 : 0);
}
void RoomBrowserWindow::OpenCreate(QWidget* home) {
    if (createDialog_ || joinDialog_) return;
    setWindowTitle("ScreenShare — Create room"); heading_->setText("Create a room");
    createPanel_->show(); joinPanel_->hide(); directoryPanel_->hide();
    UpdateEntryLayout();
    password_->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
    findChild<QPushButton*>("createV2Room")->show(); findChild<QPushButton*>("joinV2Room")->hide();
    if (!sharedAvailable_ && !checkingService_) RefreshSources();
    password_->clear(); SetError();
    if (home && (checkingService_ || sharedAvailable_)) {
        ShowCreateDialog(home);
        return;
    }
    if (home) presentPage(this);
    name_->setFocus();
    QTimer::singleShot(0, this, [this] { findChild<QScrollArea*>("RoomBrowserScroll")->verticalScrollBar()->setValue(0); });
}
void RoomBrowserWindow::ShowCreateDialog(QWidget* home) {
    // Share the same editors, validation and service checks with the standalone
    // form. The classic capture picker stays on its full page.
    auto* dialog = new HomeDialog(home, "Create a room", "CreateRoom");
    createDialog_ = dialog;
    const auto inset = details_->layout()->contentsMargins();
    details_->layout()->setContentsMargins(0,0,0,0);
    dialog->body->addWidget(details_);
    dialog->body->addWidget(actionFooter_);
    dialog->ensurePolished();
    dialog->setPanelSize({520, dialog->body->sizeHint().height()});
    connect(dialog, &QDialog::finished, this, [this,dialog,inset](int result) {
        createDialog_ = nullptr;
        dialog->setObjectName({});
        dialog->deleteLater();
        details_->layout()->setContentsMargins(inset);
        createColumns_->insertWidget(0,details_,1);
        entry_->layout()->addWidget(actionFooter_);
        details_->setEnabled(true);
        actionFooter_->setEnabled(true);
        password_->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
        if (result == QDialog::Rejected || sharedAvailable_) password_->clear();
        if (result == QDialog::Rejected && shared_) {
            SetJoinState(JoinState::ReturningHome);
            shared_->close();
        }
    });
    dialog->open();
    name_->setFocus();
    name_->selectAll();
}

void RoomBrowserWindow::OpenHomeJoin(QWidget* home, const QString& roomId) {
    if (closing_ || inRoom() || createDialog_ || joinDialog_) return;
    auto* dialog = new HomeJoinDialog(home,roomId,inviteDraft_);
    joinDialog_ = dialog;
    connect(dialog,&QDialog::finished,this,[this,dialog](int result) {
        joinDialog_ = nullptr;
        dialog->setObjectName({});
        dialog->deleteLater();
        if (result == QDialog::Accepted) inviteDraft_.clear();
        else if (!dialog->listed) inviteDraft_ = dialog->invite->text();
        dialog->password->clear();
        password_->clear();
        if (result == QDialog::Rejected) CancelJoin(true);
    });
    connect(dialog->join,&QPushButton::clicked,this,[this,dialog] {
        if (inRoom() || closing_ || dialog != joinDialog_) return;
        if (!dialog->password->isHidden() && dialog->password->text().isEmpty()) {
            dialog->password->setFocus();
            return;
        }
        roomId_->setText(dialog->invite->text().trimmed());
        password_->setText(dialog->password->text());
        Launch(false);
    });
    if (!dialog->listed) dialog->reveal();
    else {
        dialog->join->click();
        // Fast public joins go straight to the room. Expose Cancel if admission takes longer.
        QTimer::singleShot(300,this,[this,dialog=QPointer<HomeJoinDialog>(dialog)] {
            if (dialog && dialog == joinDialog_ && !closing_ && !dialog->isVisible()) dialog->reveal();
        });
    }
}
void RoomBrowserWindow::OpenJoin(const QString& roomId) {
    setWindowTitle("ScreenShare — Join room"); heading_->setText("Join a room");
    createPanel_->hide(); joinPanel_->show(); directoryPanel_->show();
    UpdateEntryLayout();
    findChild<QPushButton*>("createV2Room")->hide(); findChild<QPushButton*>("joinV2Room")->show();
    password_->clear(); SetError(); roomId_->setText(roomId); roomId_->setFocus();
    QTimer::singleShot(0, this, [this] { findChild<QScrollArea*>("RoomBrowserScroll")->verticalScrollBar()->setValue(0); });
}
void RoomBrowserWindow::Refresh(const RoomDirectory::Status& state) {
    QVector<HomeActiveRoom> rooms;
    for (const auto& room : state.rooms)
        rooms.push_back({room.id,room.name,room.viewers,room.password,0,
            state.phase == RoomDirectory::Phase::Ready && room.status == "open", room.hostNickname, room.limit,
            room.status == "full" ? HomeActiveRoom::Availability::Full : room.status == "reconnecting" ?
                HomeActiveRoom::Availability::Reconnecting : HomeActiveRoom::Availability::Open});
    QString message;
    switch (state.phase) {
    case RoomDirectory::Phase::Stopped: message = "Room list paused."; break;
    case RoomDirectory::Phase::Connecting: message = "Connecting to room list…"; break;
    case RoomDirectory::Phase::Ready: break;
    case RoomDirectory::Phase::Reconnecting: message = "Reconnecting. The room list may be outdated."; break;
    case RoomDirectory::Phase::Failed: message = "Room list unavailable. Refresh to try again."; break;
    }
    rooms_->setPushedRooms(rooms,message,sharedAvailable_);
}
void RoomBrowserWindow::Launch(bool host) {
    if (inRoom() || closing_) return;
    if (host && !sharedAvailable_ && source_->currentIndex() < 0) { SetError("Choose an available capture source before sharing."); return; }
    QString roomName;
    if (host) {
        roomName=screenshare::room::wire::NormalizeRoomName(name_->text());
        if (roomName.isEmpty()) { SetError("Use a room name with 1–64 characters and no control or direction-changing characters.");name_->setFocus();return; }
    }
    const auto invalidPassword=passwordError(password_->text());
    if (!invalidPassword.isEmpty()) { SetError(invalidPassword);if (!joinDialog_) password_->setFocus();return; }
    const auto nickname = RoomProfile::normalizeNickname(profile_.nickname());
    const auto roomId = ParseRoomReference(roomId_->text().trimmed());
    if (!nickname || (!host && !roomId)) { SetError("Enter a valid room ID or room link."); return; }
    if(!host && password_->text().isEmpty()) {
        for(const auto& room:directory_.status().rooms)if(room.id==*roomId && room.password){passwordRejected_=false;PromptPassword();return;}
    }
    QJsonObject input{{"origin", origin_.toString()}, {"host", host}, {"nickname", *nickname}, {"name", host ? roomName : name_->text()},
        {"roomId", host ? QString{} : *roomId}, {"password", password_->text()}, {"public", public_->isChecked()}, {"viewerLimit", viewerLimit_->value()},
        {"capture", QJsonObject::fromVariantMap(source_->currentData().toMap())},
        {"audio", QJsonObject{{"source", audio_->currentIndex() == 0 ? "shared" : audio_->currentIndex() == 1 ? "microphone" : audio_->currentIndex() == 2 ? "none" : "system"}}}};
    // Window handles are strings at the shared configuration boundary.
    auto capture = input["capture"].toObject();
    if (capture.contains("window")) capture["window"] = QString::number(source_->currentData().toMap()["window"].toULongLong());
    input["capture"] = capture;
    const bool sharedRoom = host ? sharedAvailable_ : IsSharedRoomId(*roomId);
    if (sharedRoom) { input.remove("capture"); input["audio"]=QJsonObject{{"source","shared"}}; }
    if (!host) input["decoder"] = profile_.decoder();
    try {
        auto config = ParseRoomSessionConfig(input, loopback_);
        config.media.preferences = profile_.streamPreferences();
        if (host && !sharedRoom) {
            StreamFields{preset_, resolution_, fps_, bitrate_}.apply(config.media.preferences);
        }
        const auto playback = profile_.playback();
        QString outputNotice;
        if (sharedRoom || !host) {
            const auto output = RoomProfile::Device::Output;
            const auto saved = AudioDevices::resolve(output, profile_.deviceKey(output), listDevices);
            if (saved) config.media.playbackDeviceId = *saved;
            else outputNotice = "Saved output unavailable. Using the Windows default.";
        }
        config.media.playbackVolume = playback.volume; config.media.playbackMuted = playback.muted;
        SetError();
        if (sharedRoom) {
            config.media.preferHardwareDecoding = profile_.decoder() != "software";
            LaunchShared(std::move(config),outputNotice); return;
        }
        active_ = std::make_unique<RoomSessionWindow>(std::move(config), factory_, loopback_, &profile_);
        if (sessionChanged) sessionChanged(false);
        if (!host) {
            SetJoinState(JoinState::Joining);
            auto update = active_->session().statusChanged;
            active_->session().statusChanged = [this, update, outputNotice, suppliedPassword = !password_->text().isEmpty(), admitted = false](const auto& status) mutable {
                if (update) update(status);
                if (joinState_==JoinState::Cancelling || joinState_==JoinState::ReturningHome) return;
                if(!closing_ && active_ && status.removedByHost && status.phase==v2::RoomPhase::Stopped && joinFailure_.isEmpty()) {
                    joinFailure_="The host removed you from the room.";
                    QTimer::singleShot(0,this,[this]{if(active_)active_->close();});
                }
                if(!closing_ && active_ && !admitted && (status.phase==v2::RoomPhase::Connecting || status.phase==v2::RoomPhase::Active)) {
                    // Admission opens the viewer once. Later status updates must not
                    // navigate away from profile or application settings.
                    admitted = true;
                    if (joinDialog_) { joinDialog_->accept(); directory_.Stop(); }
                    SetJoinState(JoinState::Idle);
                    if(presentPage)presentPage(active_.get());else {active_->show();hide();}
                    if (!outputNotice.isEmpty()) Toast::show(active_.get(),outputNotice);
                }
                if(!closing_ && active_ && !admitted && status.phase==v2::RoomPhase::Failed && status.error!=v2::RoomError::AdmissionDenied) {
                    joinFailure_=RoomEntryError(status.error);
                    QTimer::singleShot(0,this,[this]{if(active_)active_->close();});
                }
                if (!passwordRetry_ && status.phase == v2::RoomPhase::Failed && status.error == v2::RoomError::AdmissionDenied) {
                    passwordRetry_ = true;
                    passwordRejected_ = suppliedPassword;
                    QTimer::singleShot(0, this, [this] { if (active_) active_->close(); });
                }
            };
        }
        active_->closed = [this] { QTimer::singleShot(0, this, [this] {
            if (!active_) return;
            const auto notice = RoomEndNotice(active_->session().status());
            const auto joining = joinState_;
            const bool leftByUser = active_->leftByUser();
            active_.reset();
            if (sessionChanged) sessionChanged(leftByUser);
            SetJoinState(JoinState::Idle);
            if (closing_) { close(); return; }
            if (joining==JoinState::Cancelling || joining==JoinState::ReturningHome) {
                if (joining==JoinState::ReturningHome && back) back(); else roomId_->setFocus();
                return;
            }
            if (passwordRetry_) {
                passwordRetry_ = false;
                PromptPassword(); return;
            }
            if (!joinFailure_.isEmpty()) {
                const auto failure = joinFailure_;
                joinFailure_.clear();
                if (!joinDialog_ && returnFromSession) { returnFromSession(failure); return; }
                if (!joinDialog_) { if (presentPage) presentPage(this); else show(); }
                SetError(failure);
                return;
            }
            if (joinDialog_) joinDialog_->accept();
            if (returnFromSession) returnFromSession(notice);
            else {
                if (presentPage) presentPage(this); else show();
                if (!notice.isEmpty()) Toast::show(this, notice, 6500);
            }
        }); };
        password_->clear();
        if(host) {
            if (presentPage) presentPage(active_.get());
            else { active_->show(); hide(); }
        }
    } catch (...) { SetJoinState(JoinState::Idle);SetError("Invalid room or capture settings."); }
}
void RoomBrowserWindow::LaunchShared(RoomSessionConfig config, QString outputNotice) {
    const bool creating = config.room.host;
    const bool suppliedPassword = !config.room.password.empty();
    shared_ = std::make_unique<SharedRoomPage>(std::move(config),factory_,loopback_,enumerateSources_,&profile_);
    if (sessionChanged) sessionChanged(false);
    const auto role = RoomProfile::Device::VoiceOutput;
    const auto voice = AudioDevices::resolve(role, profile_.deviceKey(role), listDevices);
    if (voice) shared_->setVoiceOutputDevice(QString::fromStdWString(*voice));
    else outputNotice = outputNotice.isEmpty()
        ? "Saved voice output unavailable. Using the communications default."
        : "Saved outputs unavailable. Using Windows defaults.";
    if (!creating) SetJoinState(JoinState::Joining);
    auto present = [this] {
        if (presentPage) presentPage(shared_.get()); else { shared_->show(); hide(); }
    };
    shared_->admitted = [this,present,outputNotice]{
        if (closing_ || joinState_ == JoinState::Cancelling || joinState_ == JoinState::ReturningHome) return;
        if (createDialog_ || joinDialog_) {
            if (createDialog_) createDialog_->accept(); else joinDialog_->accept();
            directory_.Stop(); // The browser page was never shown, so it has no hide event.
        }
        SetJoinState(JoinState::Idle); present();
        if (!outputNotice.isEmpty()) Toast::show(shared_.get(),outputNotice);
        shortcuts_.triggered = [this](GlobalShortcuts::Action action, bool pressed) {
            if (shared_ && (!closing_ || !pressed)) shared_->shortcut(action, pressed);
        };
        shortcuts_.setActive(true);
        if (auto unavailable = shortcuts_.unavailable(); !unavailable.isEmpty())
            Toast::show(shared_->window(), unavailable + ". Choose another in Settings.", 6500);
    };
    shared_->finished = [this,creating,suppliedPassword](SharedRoomPage::Error error, const QString& notice) {
        QTimer::singleShot(0,this,[this,creating,suppliedPassword,error,notice]{
            const auto joining = joinState_;
            shortcuts_.setActive(false);
            const bool leftByUser = shared_->leftByUser();
            shared_.reset(); SetJoinState(JoinState::Idle);
            if (sessionChanged) sessionChanged(leftByUser);
            if (closing_) { close(); return; }
            if (joining == JoinState::ReturningHome && back) { back(); return; }
            if (joining == JoinState::Cancelling) { roomId_->setFocus(); return; }
            using Error = SharedRoomPage::Error;
            if (error != Error::Cancelled && notice.isEmpty()) {
                if (createDialog_) {
                    details_->setEnabled(true);
                    actionFooter_->setEnabled(true);
                    name_->setFocus();
                } else if (!joinDialog_ && !returnFromSession) {
                    if (presentPage) presentPage(this); else show();
                }
                if (!creating && error == Error::Forbidden && (joinDialog_ || !returnFromSession)) {
                    passwordRejected_=suppliedPassword; PromptPassword(); return;
                }
                auto reason = v2::RoomError::AdmissionUnconfirmed;
                if (error == Error::Full) reason = v2::RoomError::RoomFull;
                if (error == Error::Closed) reason = v2::RoomError::RoomClosed;
                if (error == Error::NotFound) reason = v2::RoomError::RoomNotFound;
                if (error == Error::RateLimited) reason = v2::RoomError::RateLimited;
                const auto failure = RoomEntryError(reason,creating);
                if (!createDialog_ && !joinDialog_ && returnFromSession) returnFromSession(failure);
                else SetError(failure);
                return;
            }
            if (createDialog_) createDialog_->accept();
            if (joinDialog_) joinDialog_->accept();
            if (returnFromSession) returnFromSession(notice);
            else { if (presentPage) presentPage(this); else show(); if (!notice.isEmpty()) Toast::show(this,notice); }
        });
    };
    if (createDialog_) {
        SetError("Creating room…");
        password_->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
        createDialog_->setFocus();
        details_->setEnabled(false);
        actionFooter_->setEnabled(false);
    } else {
        password_->clear();
        if (creating) present();
    }
}
void RoomBrowserWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!closing_) directory_.Start(origin_);
}
void RoomBrowserWindow::hideEvent(QHideEvent* event) {
    if (!keepDirectoryOnHide) directory_.Stop(); QWidget::hideEvent(event);
}
void RoomBrowserWindow::closeEvent(QCloseEvent* event) {
    closing_ = true;
    if (inRoom() || directory_.running()) {
        if (active_) active_->close();
        if (shared_) shared_->close();
        directory_.Stop(); event->ignore(); return;
    }
    event->accept(); if (!closedNotified_) { closedNotified_ = true; if (closed) closed(); }
}
int RunRoomBrowserWindow(const QUrl& origin, bool normalHome, std::function<bool(RoomApplication&)> initializeApp) {
    try { ParseRoomSessionConfig(QJsonObject{{"origin", origin.toString()}, {"host", true}}); }
    catch (...) { QMessageBox::critical(nullptr, "Invalid service", "Use an HTTPS service origin without credentials or a path."); return 1; }
    webrtc::WinsockInitializer winsock;
    if (winsock.error() || !webrtc::InitializeSSL()) return 1;
    struct Ssl { ~Ssl() { webrtc::CleanupSSL(); } } ssl;
    webrtc::LoggingConfig logging; logging.set_min_severity(webrtc::LS_NONE); logging.set_debug_severity(webrtc::LS_NONE); logging.set_log_to_stderr(false);
    webrtc::InitializeLogging(std::move(logging));
    const bool previous = QApplication::quitOnLastWindowClosed(); QApplication::setQuitOnLastWindowClosed(false);
    RoomApplication window(origin, screenshare::media::WindowsRoomRuntimeFactory, false, {}, true, normalHome);
    window.closed = [] { QApplication::quit(); };
    if (initializeApp && !initializeApp(window)) {
        QApplication::setQuitOnLastWindowClosed(previous);
        return 0;
    }
    window.show();
    const int result = QApplication::exec(); QApplication::setQuitOnLastWindowClosed(previous); return result;
}

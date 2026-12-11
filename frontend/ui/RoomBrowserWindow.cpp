#include "ui/RoomBrowserWindow.h"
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
#include <QTabWidget>
#include <QResizeEvent>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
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

RoomBrowserWindow::RoomBrowserWindow(QUrl origin, QtRoomSession::Factory factory, bool loopback, QString profileFile, bool enumerateSources)
    : origin_(std::move(origin)), factory_(std::move(factory)), loopback_(loopback), enumerateSources_(enumerateSources), profile_(profileFile), directory_(loopback) {
    setWindowTitle("ScreenShare — Rooms"); setStyleSheet(uiStyleSheet()); resize(900, 720);
    setObjectName("RoomBrowser");
    auto* layout = new QVBoxLayout(this); UiSpacing::applyPage(layout);
    heading_ = new QLabel("Create a room"); heading_->setObjectName("PageHeading"); layout->addWidget(heading_);
    auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    scroll->setObjectName("RoomBrowserScroll");
    auto* content = new QWidget; auto* body = new QVBoxLayout(content); body->setContentsMargins(0,0,0,0); body->setSpacing(UiSpacing::SectionGap);
    scroll->setWidget(content); layout->addWidget(scroll, 1);
    createPanel_ = new QWidget; createColumns_ = new QBoxLayout(QBoxLayout::TopToBottom, createPanel_);
    createColumns_->setSizeConstraint(QLayout::SetMinimumSize);
    createColumns_->setContentsMargins(0,0,0,0); createColumns_->setSpacing(UiSpacing::SectionGap);
    auto* details = new QWidget; details->setObjectName("FormCard"); detailsBody_ = new QVBoxLayout(details); createColumns_->addWidget(details, 1);
    detailsBody_->setSizeConstraint(QLayout::SetMinimumSize);
    detailsBody_->setContentsMargins(UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset); detailsBody_->setSpacing(UiSpacing::SectionGap);
    auto* detailsHeading = new QLabel("Room details"); detailsHeading->setObjectName("SectionHeading"); detailsBody_->addWidget(detailsHeading);
    name_ = new QLineEdit("My room"); name_->setObjectName("roomName"); name_->setMaxLength(256); detailsBody_->addWidget(optionField("Room name", name_));
    public_ = new QCheckBox(this); public_->setObjectName("publicRoom"); public_->setChecked(true); public_->hide();
    auto* visibility = segments({"Public", "Private"}, 0, details, [this](int index) { public_->setChecked(index == 0); });
    visibility->setObjectName("RoomVisibility");
    connect(public_, &QCheckBox::toggled, visibility, [visibility](bool enabled) { visibility->findChild<QButtonGroup*>()->button(enabled ? 0 : 1)->setChecked(true); });
    detailsBody_->addWidget(optionField("Room visibility", visibility));
    password_ = new QLineEdit; password_->setObjectName("roomPassword"); password_->setEchoMode(QLineEdit::Password); password_->setMaxLength(256);
    password_->setPlaceholderText("Password");
    passwordEye(password_);
    passwordPanel_ = optionField("Password (optional)", password_); passwordPanel_->setObjectName("RoomPasswordPanel"); detailsBody_->addWidget(passwordPanel_);
    viewerLimit_ = new QSpinBox; viewerLimit_->setObjectName("createViewerLimit"); viewerLimit_->setRange(1,63); viewerLimit_->setValue(4);
    detailsBody_->addStretch();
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
    resolution_->addItem("Auto", "auto"); resolution_->addItem("Native source size", "native");
    for (const auto& size : {QSize(1280,720), QSize(1920,1080), QSize(2560,1440), QSize(3840,2160)})
        resolution_->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
    if (preferences.resolution == media::ResolutionMode::Native) resolution_->setCurrentIndex(1);
    if (preferences.resolution == media::ResolutionMode::Fixed) {
        const QSize size(preferences.width, preferences.height);
        int index = resolution_->findData(size);
        if (index < 0) { resolution_->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size); index = resolution_->count()-1; }
        resolution_->setCurrentIndex(index);
    }
    fps_ = new QComboBox; fps_->setObjectName("createFps"); fps_->addItem("Auto", 0);
    for(int value : {30,60,90,120,144,240}) fps_->addItem(QString("%1 FPS").arg(value), value);
    int frameIndex = fps_->findData(preferences.fpsMode == media::SettingMode::Auto ? 0 : preferences.fps);
    if(frameIndex < 0) { fps_->addItem(QString("%1 FPS").arg(preferences.fps), preferences.fps); frameIndex = fps_->count()-1; }
    fps_->setCurrentIndex(frameIndex);
    bitrate_ = new QComboBox; bitrate_->setObjectName("createBitrate"); bitrate_->addItem("Auto", 0);
    for(int value : {2,4,8,12,20,40,80}) bitrate_->addItem(QString("%1 Mbps limit").arg(value), value*1000000);
    const int rate = preferences.bitrateLimitBps.value_or(0);
    int rateIndex = bitrate_->findData(rate);
    if(rateIndex < 0) { bitrate_->addItem(QString("%1 Mbps limit").arg(rate/1000000.0), rate); rateIndex = bitrate_->count()-1; }
    bitrate_->setCurrentIndex(rateIndex);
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
    OpenCreate();
    create->setEnabled(false); create->setText("Checking service…"); stream->hide();
    // A released single-host service remains usable until its shared-room
    // migration is installed. The feature check carries no credentials.
    auto* network = new QNetworkAccessManager(this);
    auto health = origin_; health.setPath("/v2/health");
    QNetworkRequest request(health); request.setTransferTimeout(5000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("X-ScreenShare-Shared-Rooms","1");
    auto* reply = network->get(request); reply->setReadBufferSize(4097);
    connect(reply,&QNetworkReply::readyRead,reply,[reply]{ if (reply->bytesAvailable()>4096) reply->abort(); });
    connect(reply,&QNetworkReply::finished,this,[this,reply,network,stream,create]{
        const bool supported = reply->error()==QNetworkReply::NoError &&
            QJsonDocument::fromJson(reply->read(4096)).object()["sharedRooms"]==true;
        network->deleteLater();
        if (closing_) return;
        checkingService_=false; create->setEnabled(true);
        if (!supported) {
            create->setText("Create && start sharing"); stream->show();
            if (!createPanel_->isHidden()) RefreshSources();
            return;
        }
        sharedAvailable_=true; directory_.UseSharedRooms();
        create->setText("Create room"); stream->hide();
        auto* capacity = new QSpinBox; capacity->setRange(2,64); capacity->setValue(viewerLimit_->value()+1);
        connect(capacity,&QSpinBox::valueChanged,viewerLimit_,[this](int value){viewerLimit_->setValue(value-1);});
        detailsBody_->insertWidget(detailsBody_->count()-1,optionField("People limit",capacity));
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
    if (closing_) return;
    if (!owner) owner = window();
    if (auto* existing = owner->findChild<QWidget*>("ProfilePreferences")) {
        existing->findChild<QTabWidget*>()->setCurrentIndex(playback ? 1 : 0); return;
    }
    auto* dialog = new QWidget(owner); dialog->setObjectName("ProfilePreferences");
    auto* stack = owner->findChild<QStackedWidget*>("AppPageStack");
    QPointer<QWidget> previous = stack ? stack->currentWidget() : nullptr;
    QPointer<QWidget> previousFocus = QApplication::focusWidget();
    const bool keptDirectory = keepDirectoryOnHide;
    if (stack) keepDirectoryOnHide = true;
    auto finish = [this, stack, dialog, previous, previousFocus, keptDirectory] {
        keepDirectoryOnHide = keptDirectory;
        if (stack) {
            if (stack->currentWidget() == dialog && previous) stack->setCurrentWidget(previous);
            stack->removeWidget(dialog);
        }
        dialog->hide(); dialog->deleteLater();
        if (previousFocus && previousFocus->isVisible()) previousFocus->setFocus();
    };
    auto* layout = new QVBoxLayout(dialog); UiSpacing::applyPage(layout);
    auto* headingRow = new QHBoxLayout;
    auto* backButton = new QPushButton; backButton->setObjectName("preferencesBack");
    backButton->setIcon(QIcon(":/screenshare/ui/icons/chevron-left.svg")); backButton->setIconSize(QSize(22,22));
    backButton->setFixedSize(40,40); backButton->setToolTip("Back"); backButton->setAccessibleName("Back to previous page");
    headingRow->addWidget(backButton, 0, Qt::AlignVCenter);
    connect(backButton, &QPushButton::clicked, dialog, finish);
    auto* heading = new QLabel("Settings"); heading->setObjectName("PageHeading"); headingRow->addWidget(heading); headingRow->addStretch(); layout->addLayout(headingRow);
    auto* tabs = new QTabWidget; tabs->setObjectName("PreferencesTabs"); layout->addWidget(tabs);
    auto* profilePage = new QWidget; auto* profileForm = new QFormLayout(profilePage);
    profileForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    profileForm->setContentsMargins(UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset); profileForm->setVerticalSpacing(UiSpacing::SectionGap);
    auto* nickname = new QLineEdit(profile_.nickname()); nickname->setObjectName("profileNickname"); nickname->setMaxLength(32);
    profileForm->addRow("Nickname", nickname);
    auto* nicknameError = new QLabel; nicknameError->setObjectName("profileError"); nicknameError->setWordWrap(true);
    profileForm->addRow(nicknameError);
    tabs->addTab(profilePage, "Profile");
    auto* playbackPage = new QWidget; auto* playbackForm = new QFormLayout(playbackPage);
    playbackForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    playbackForm->setContentsMargins(UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset,UiSpacing::CardInset); playbackForm->setVerticalSpacing(UiSpacing::SectionGap);
    auto* playbackHeading = new QLabel("Playback defaults"); playbackHeading->setObjectName("SectionHeading"); playbackForm->addRow(playbackHeading);
    auto* decoder = new QComboBox; decoder->addItem("Automatic", "auto"); decoder->addItem("Software compatibility", "software");
    styleComboPopup(decoder);
    decoder->setCurrentIndex(decoder->findData(profile_.decoder())); decoder->setObjectName("profileDecoder");
    playbackForm->addRow("Video decoding", decoder);
    auto* volume = new QSpinBox; volume->setRange(0,100); volume->setSuffix(" %"); volume->setValue(profile_.playback().volume); volume->setObjectName("profileVolume");
    playbackForm->addRow("Initial volume", volume);
    auto* muted = new QCheckBox("Start muted"); muted->setChecked(profile_.playback().muted); playbackForm->addRow(muted);
    auto* voice = new QCheckBox("Show voice chat in rooms");
    voice->setObjectName("profileShowVoice");
    voice->setChecked(profile_.showVoice());
    voice->setToolTip("Voice is always opt-in. Turning this off also leaves your current voice chat.");
    playbackForm->addRow("Voice chat",voice);
    tabs->addTab(playbackPage, "Playback");
    alignOptionRows(profileForm); alignOptionRows(playbackForm);
    tabs->setCurrentIndex(playback ? 1 : 0);
    layout->addStretch();
    auto* error = new QLabel; error->setTextFormat(Qt::PlainText); error->setWordWrap(true); error->setObjectName("playbackError"); layout->addWidget(error);
    connect(nickname, &QLineEdit::textChanged, dialog, [this, nickname, nicknameError] {
        if (!RoomProfile::normalizeNickname(nickname->text())) { nicknameError->setText("Use 1–32 characters without control characters."); return; }
        if (!profile_.saveNickname(nickname->text())) { nicknameError->setText("Could not save nickname. Check your settings folder is writable."); return; }
        nicknameError->clear();
        if(active_) {
            active_->profileNicknameResult=[label=QPointer<QLabel>(nicknameError)](const QString& message){if(label)label->setText(message);};
            active_->setProfileNickname(*RoomProfile::normalizeNickname(nickname->text()));
        }
        if (shared_) shared_->setNickname(*RoomProfile::normalizeNickname(nickname->text()));
        if (profileChanged) profileChanged();
    });
    connect(decoder, &QComboBox::currentIndexChanged, dialog, [this, decoder, error] {
        if (!profile_.saveDecoder(decoder->currentData().toString())) { error->setText("Could not save video decoding preference."); return; }
        error->clear();
    });
    auto savePlayback = [this, volume, muted, error] {
        if (!profile_.savePlayback({volume->value(), muted->isChecked()})) error->setText("Could not save playback preferences.");
        else error->clear();
    };
    connect(volume, &QSpinBox::valueChanged, dialog, savePlayback);
    connect(voice,&QCheckBox::toggled,dialog,[this,voice,error](bool show) {
        if (!profile_.saveShowVoice(show)) {
            error->setText("Could not save the voice preference.");
            const QSignalBlocker guard(voice);
            voice->setChecked(!show);
            return;
        }
        if (shared_) shared_->setVoiceVisible(show);
        error->clear();
    });
    connect(muted, &QCheckBox::toggled, dialog, savePlayback);
    if (stack) {
        stack->addWidget(dialog); stack->setCurrentWidget(dialog); dialog->show();
    } else dialog->show();
    if (!playback) nickname->setFocus();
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
    auto* body = static_cast<QVBoxLayout*>(layout()); body->removeWidget(heading_);
    auto* header = new QHBoxLayout; header->setSpacing(20); header->addWidget(button); header->addWidget(heading_); header->addStretch();
    body->insertLayout(0,header);
    connect(button, &QPushButton::clicked, this, [this] {
        password_->clear();
        if (joinState_ != JoinState::Idle) { CancelJoin(true); return; }
        if (back) back();
    });
}
void RoomBrowserWindow::SetError(const QString& message) {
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
    if (state==JoinState::Joining) cancel->setFocus();
}
void RoomBrowserWindow::CancelJoin(bool returnHome) {
    if (joinState_==JoinState::Idle || !inRoom()) return;
    SetJoinState(returnHome || joinState_==JoinState::ReturningHome ? JoinState::ReturningHome : JoinState::Cancelling);
    passwordRetry_=false;passwordRejected_=false;joinFailure_.clear();password_->clear();
    if (active_) active_->close(); else shared_->close();
}
void RoomBrowserWindow::OpenCreate() {
    setWindowTitle("ScreenShare — Create room"); heading_->setText("Create a room");
    createPanel_->show(); joinPanel_->hide(); directoryPanel_->hide();
    detailsBody_->insertWidget(3, passwordPanel_); passwordPanel_->show();
    password_->findChild<QAction*>("togglePasswordVisibility")->setChecked(false);
    findChild<QPushButton*>("createV2Room")->show(); findChild<QPushButton*>("joinV2Room")->hide();
    if (!sharedAvailable_ && !checkingService_) RefreshSources();
    password_->clear(); SetError(); name_->setFocus();
    QTimer::singleShot(0, this, [this] { findChild<QScrollArea*>("RoomBrowserScroll")->verticalScrollBar()->setValue(0); });
}
void RoomBrowserWindow::OpenJoin(const QString& roomId) {
    setWindowTitle("ScreenShare — Join room"); heading_->setText("Join a room");
    createPanel_->hide(); joinPanel_->show(); directoryPanel_->show();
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
    if (!invalidPassword.isEmpty()) { SetError(invalidPassword);password_->setFocus();return; }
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
        if (host) {
            auto& p = config.media.preferences;
            p.preset = media::StreamPreset(preset_->currentIndex());
            p.resolution = resolution_->currentIndex() == 0 ? media::ResolutionMode::Auto :
                resolution_->currentIndex() == 1 ? media::ResolutionMode::Native : media::ResolutionMode::Fixed;
            if (p.resolution == media::ResolutionMode::Fixed) { const auto size = resolution_->currentData().toSize(); p.width = size.width(); p.height = size.height(); }
            p.fpsMode = fps_->currentData().toInt() ? media::SettingMode::Manual : media::SettingMode::Auto;
            if (p.fpsMode == media::SettingMode::Manual) p.fps = fps_->currentData().toInt();
            const int rate = bitrate_->currentData().toInt();
            p.bitrateMode = rate ? media::SettingMode::Manual : media::SettingMode::Auto;
            p.bitrateLimitBps = rate ? std::optional<int>(rate) : std::nullopt;
            media::ValidateStreamPreferences(p);
        }
        const auto playback = profile_.playback();
        config.media.playbackVolume = playback.volume; config.media.playbackMuted = playback.muted;
        SetError();
        if (sharedRoom) {
            config.media.preferHardwareDecoding = profile_.decoder() != "software";
            LaunchShared(std::move(config)); return;
        }
        active_ = std::make_unique<RoomSessionWindow>(std::move(config), factory_, loopback_, &profile_);
        if (!host) {
            SetJoinState(JoinState::Joining);
            auto update = active_->session().statusChanged;
            active_->session().statusChanged = [this, update, suppliedPassword = !password_->text().isEmpty(), admitted = false](const auto& status) mutable {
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
                    SetJoinState(JoinState::Idle);
                    if(presentPage)presentPage(active_.get());else {active_->show();hide();}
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
            const auto notice = active_ ? RoomEndNotice(active_->session().status()) : QString{};
            const auto joining = joinState_;
            active_.reset();
            SetJoinState(JoinState::Idle);
            if (closing_) { close(); return; }
            if (joining==JoinState::Cancelling || joining==JoinState::ReturningHome) {
                if (joining==JoinState::ReturningHome && back) back(); else roomId_->setFocus();
                return;
            }
            if (passwordRetry_) {
                passwordRetry_ = false;
                if (presentPage) presentPage(this); else show();
                PromptPassword(); return;
            }
            if(!joinFailure_.isEmpty()) {if(presentPage)presentPage(this);else show();SetError(joinFailure_);joinFailure_.clear();return;}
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
void RoomBrowserWindow::LaunchShared(RoomSessionConfig config) {
    const bool creating = config.room.host;
    const bool suppliedPassword = !config.room.password.empty();
    shared_ = std::make_unique<SharedRoomPage>(std::move(config),factory_,loopback_,enumerateSources_,&profile_);
    if (!creating) SetJoinState(JoinState::Joining);
    auto present = [this] {
        if (presentPage) presentPage(shared_.get()); else { shared_->show(); hide(); }
    };
    shared_->admitted = [this,present]{
        if (closing_ || joinState_ == JoinState::Cancelling || joinState_ == JoinState::ReturningHome) return;
        SetJoinState(JoinState::Idle); present();
    };
    shared_->finished = [this,creating,suppliedPassword](SharedRoomPage::Error error, const QString& notice) {
        QTimer::singleShot(0,this,[this,creating,suppliedPassword,error,notice]{
            const auto joining = joinState_;
            shared_.reset(); SetJoinState(JoinState::Idle);
            if (closing_) { close(); return; }
            if (joining == JoinState::ReturningHome && back) { back(); return; }
            if (joining == JoinState::Cancelling) { roomId_->setFocus(); return; }
            using Error = SharedRoomPage::Error;
            if (error != Error::Cancelled && notice.isEmpty()) {
                if (presentPage) presentPage(this); else show();
                if (!creating && error == Error::Forbidden) { passwordRejected_=suppliedPassword; PromptPassword(); return; }
                auto reason = v2::RoomError::AdmissionUnconfirmed;
                if (error == Error::Full) reason = v2::RoomError::RoomFull;
                if (error == Error::Closed) reason = v2::RoomError::RoomClosed;
                if (error == Error::NotFound) reason = v2::RoomError::RoomNotFound;
                if (error == Error::RateLimited) reason = v2::RoomError::RateLimited;
                SetError(RoomEntryError(reason,creating)); return;
            }
            if (returnFromSession) returnFromSession(notice);
            else { if (presentPage) presentPage(this); else show(); if (!notice.isEmpty()) Toast::show(this,notice); }
        });
    };
    password_->clear();
    if (creating) present();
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
int RunRoomBrowserWindow(const QUrl& origin, bool normalHome, std::function<void(AppShellWindow&)> initializeShell) {
    try { ParseRoomSessionConfig(QJsonObject{{"origin", origin.toString()}, {"host", true}}); }
    catch (...) { QMessageBox::critical(nullptr, "Invalid service", "Use an HTTPS service origin without credentials or a path."); return 1; }
    webrtc::WinsockInitializer winsock;
    if (winsock.error() || !webrtc::InitializeSSL()) return 1;
    struct Ssl { ~Ssl() { webrtc::CleanupSSL(); } } ssl;
    webrtc::LoggingConfig logging; logging.set_min_severity(webrtc::LS_NONE); logging.set_debug_severity(webrtc::LS_NONE); logging.set_log_to_stderr(false);
    webrtc::InitializeLogging(std::move(logging));
    const bool previous = QApplication::quitOnLastWindowClosed(); QApplication::setQuitOnLastWindowClosed(false);
    RoomApplication window(origin, screenshare::media::WindowsRoomRuntimeFactory, false, {}, true, normalHome);
    if (initializeShell) initializeShell(window.window());
    window.closed = [] { QApplication::quit(); }; window.show();
    const int result = QApplication::exec(); QApplication::setQuitOnLastWindowClosed(previous); return result;
}

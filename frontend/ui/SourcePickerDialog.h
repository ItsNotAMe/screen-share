#pragma once
#include "SourceCards.h"
#include "CapturePreviewImage.h"
#include "SessionPopup.h"
#include "UiStyle.h"
#include "capture/DesktopCapturer.h"
#include "media/CaptureSelection.h"
#include <QDialog>
#include <QButtonGroup>
#include <QCheckBox>
#include <optional>
#include <QPushButton>
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QAction>
#include <QThread>
#include <QImage>
#include <QHash>
#include <functional>

// Shared source chooser for room creation and live source replacement.
class SourcePickerDialog final : public SessionPopup {
public:
    std::function<void(screenshare::media::CaptureSelection)> chosen;
    bool includesAudio() const { return audio_ && audio_->isChecked(); }
    QString selectedName() const { return cards_->currentItem() ? cards_->currentItem()->text() : QString{}; }
    void open() override { SessionPopup::open();search_->setFocus(); }
    SourcePickerDialog(screenshare::media::CaptureSelection current,bool enumerate,QWidget* parent,
                       const QString& title="Change source",const QString& action="Share selected source",bool requireDifferent=false,
                       std::optional<bool> includeAudio=std::nullopt)
        :SessionPopup(title,parent),current_(current),original_(current),enumerate_(enumerate),requireDifferent_(requireDifferent) {
        setObjectName("SourcePickerDialog");
        setPanelSize({780,620});
        auto* tabs=new QHBoxLayout;auto* group=new QButtonGroup(this);
        group->setObjectName("SourceKinds");
        for(int index=0;index<2;++index) {
            auto* button=new QPushButton(index?"Window":"Display");button->setObjectName("SegmentButton");button->setCheckable(true);
            button->setIcon(uiIcon(index?"window":"display"));button->setChecked(index==int(current.kind==screenshare::media::CaptureKind::Window));
            group->addButton(button,index);tabs->addWidget(button,1);
        }
        windows_=current.kind==screenshare::media::CaptureKind::Window;
        connect(group,&QButtonGroup::idClicked,this,[this](int index){windows_=index==1;ShowCards();});
        refresh_=new QPushButton;refresh_->setObjectName("refreshShareSources");refresh_->setIcon(uiIcon("refresh"));refresh_->setAccessibleName("Refresh sources");refresh_->setToolTip("Refresh sources");refresh_->setFixedSize(36,36);heading->insertWidget(1,refresh_);body->addLayout(tabs);
        search_=new QLineEdit;search_->setObjectName("sourceSearch");search_->setAccessibleName("Search share sources");
        search_->setMaxLength(256);search_->addAction(uiIcon("search"),QLineEdit::LeadingPosition);
        clearSearch_=search_->addAction(uiIcon("window-close"),QLineEdit::TrailingPosition);
        clearSearch_->setObjectName("clearSourceSearch");clearSearch_->setText("Clear search");clearSearch_->setToolTip("Clear search");clearSearch_->setVisible(false);
        connect(clearSearch_,&QAction::triggered,this,[this]{search_->clear();search_->setFocus();});
        search_->installEventFilter(this);body->addWidget(search_);
        cards_=new SourceList;cards_->setObjectName("SourceCards");cards_->setItemDelegate(new SourceCardDelegate(cards_));cards_->setMouseTracking(true);
        cards_->setViewMode(QListView::IconMode);cards_->setResizeMode(QListView::Adjust);cards_->setMovement(QListView::Static);cards_->setUniformItemSizes(true);
        cards_->setAccessibleName("Available share sources");
        cards_->setGridSize(QSize(320,200));cards_->setIconSize(QSize(320,180));cards_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);body->addWidget(cards_,1);
        auto* actions=new QHBoxLayout;
        if(includeAudio.has_value()) {
            audio_=new QCheckBox("Share audio");audio_->setObjectName("includeShareAudio");
            audio_->setChecked(*includeAudio);originalAudio_=*includeAudio;
            actions->addWidget(audio_);actions->addStretch();
            connect(audio_,&QCheckBox::toggled,this,[this]{share_->setEnabled(CanConfirm(cards_->currentItem()));});
        }
        auto* cancel=new QPushButton("Cancel");actions->addWidget(cancel);connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
        if(!audio_)actions->addStretch();
        share_=new QPushButton(action);share_->setObjectName("confirmSourceSelection");actions->addWidget(share_);body->addLayout(actions);
        connect(search_,&QLineEdit::textChanged,this,[this]{FilterCards();});
        connect(cards_,&QListWidget::currentItemChanged,this,[this](auto* item){
            share_->setEnabled(CanConfirm(item));
            if(CanShare(item))current_=sources_.at(item->data(Qt::UserRole).toInt()).selection;
        });
        connect(share_,&QPushButton::clicked,this,[this]{
            auto* item=cards_->currentItem();if(!CanConfirm(item))return;
            const auto selection=CanShare(item)?sources_.at(item->data(Qt::UserRole).toInt()).selection:original_;
            if(chosen)chosen(selection);accept();
        });
        connect(cards_,&QListWidget::itemDoubleClicked,share_,[this](auto*){if(share_->isEnabled())share_->click();});
        connect(refresh_,&QPushButton::clicked,this,[this]{Refresh();});Refresh();
    }
    ~SourcePickerDialog() override {if(worker_){worker_->requestInterruption();worker_->wait();delete worker_;}}
protected:
    bool eventFilter(QObject* object,QEvent* event) override {
        if(object==search_ && (event->type()==QEvent::ShortcutOverride || event->type()==QEvent::KeyPress)) {
            const auto key=static_cast<QKeyEvent*>(event)->key();
            if(key==Qt::Key_Return || key==Qt::Key_Enter) {
                if(event->type()==QEvent::KeyPress && CanShare(cards_->currentItem()))cards_->setFocus(Qt::TabFocusReason);
                event->accept();return true;
            }
        }
        return SessionPopup::eventFilter(object,event);
    }
    void done(int result) override {if(worker_)worker_->requestInterruption();SessionPopup::done(result);}
private:
    struct Source {QString name;screenshare::media::CaptureSelection selection;};
    QVector<Source> sources_;
    QHash<int,QIcon> previews_;
    screenshare::media::CaptureSelection current_,original_;
    bool enumerate_,requireDifferent_,windows_=false;
    QCheckBox* audio_=nullptr;bool originalAudio_=false;
    QLineEdit* search_=nullptr;
    QAction* clearSearch_;
    SourceList* cards_;QPushButton *refresh_,*share_;QThread* worker_=nullptr;
    bool CanShare(const QListWidgetItem* item) const {
        bool valid=false;const int index=item?item->data(Qt::UserRole).toInt(&valid):-1;
        return valid && index>=0 && index<sources_.size() && !item->isHidden();
    }
    static bool SameSource(const screenshare::media::CaptureSelection& a,const screenshare::media::CaptureSelection& b) {
        return a.kind==b.kind && (a.kind==screenshare::media::CaptureKind::Window ? a.window==b.window : a.display==b.display);
    }
    bool CanConfirm(const QListWidgetItem* item) const {
        if(!CanShare(item))return requireDifferent_ && audio_ && includesAudio()!=originalAudio_;
        const auto& selected=sources_.at(item->data(Qt::UserRole).toInt()).selection;
        return !requireDifferent_ || !SameSource(original_,selected) || (audio_ && includesAudio()!=originalAudio_);
    }
    void FilterCards() {
        const auto query=search_->text().trimmed();
        clearSearch_->setVisible(!search_->text().isEmpty());
        QListWidgetItem *first=nullptr,*preferred=nullptr;int available=0;
        for(int row=0;row<cards_->count();++row) {
            auto* item=cards_->item(row);++available;
            const bool match=item->text().contains(query,Qt::CaseInsensitive);
            item->setHidden(!match);if(match && !first)first=item;
            if(!preferred && CanShare(item) && SameSource(current_,sources_.at(item->data(Qt::UserRole).toInt()).selection))preferred=item;
        }
        // In a live edit the current window can be missing from enumeration.
        // An audio-only save must not silently switch to the first available window.
        if(!cards_->currentItem() || cards_->currentItem()->isHidden())
            cards_->setCurrentItem(preferred?preferred:(requireDifferent_ && audio_?nullptr:first));
        if(!first)cards_->setCurrentItem(nullptr);
        cards_->setEmptyMessage(first?QString{}:available?(windows_?"No matching windows":"No matching displays"):
            (windows_?"No available windows":"No available displays"));
        share_->setEnabled(CanConfirm(cards_->currentItem()));
    }
    void ShowCards() {
        cards_->clear();share_->setEnabled(false);
        search_->setPlaceholderText(windows_?"Search windows":"Search displays");
        for(int index=0;index<sources_.size();++index) {
            const auto& source=sources_[index];if((source.selection.kind==screenshare::media::CaptureKind::Window)!=windows_)continue;
            auto* item=new QListWidgetItem(previews_.value(index,uiIcon(windows_?"window":"display")),source.name,cards_);
            item->setData(Qt::UserRole,index);item->setToolTip(source.name);item->setData(Qt::AccessibleTextRole,source.name);item->setSizeHint(cards_->gridSize());
            if(SameSource(current_,source.selection))cards_->setCurrentItem(item);
        }
        FilterCards();
    }
    void Refresh() {
        if(worker_)return;sources_.clear();previews_.clear();
        cards_->setProperty("previewCaptureCount",0);cards_->setProperty("previewCaptureFinished",false);
        using namespace screenshare;
        if(!enumerate_)sources_.push_back({current_.kind==media::CaptureKind::Window?"Current window":"Default display",current_});
        else try {
            for(const auto& display:DesktopCapturer::EnumerateDisplays())if(display.attachedToDesktop) {
                media::CaptureSelection source;source.display=display.index;source.fps=current_.fps;
                sources_.push_back({QString("Display %1 · %2 × %3").arg(display.index+1).arg(display.right-display.left).arg(display.bottom-display.top),source});
            }
            for(const auto& window:DesktopCapturer::EnumerateWindows()) {
                media::CaptureSelection source;source.kind=media::CaptureKind::Window;source.window=window.handle;source.fps=current_.fps;
                sources_.push_back({QString::fromStdWString(window.title),source});
            }
        }catch(...){}
        ShowCards();if(!enumerate_||sources_.empty()){cards_->setProperty("previewCaptureFinished",true);return;}
        refresh_->setEnabled(false);const auto sources=sources_;
        worker_=QThread::create([this,sources]{
            for(int index=0;index<sources.size()&&!QThread::currentThread()->isInterruptionRequested();++index)try {
                const auto source=sources[index].selection;CaptureConfig config;ConfigureCapturePreview(config,{320,180});config.allowDisplayFallback=false;
                config.sourceType=source.kind==media::CaptureKind::Window?CaptureSourceType::Window:CaptureSourceType::Display;
                config.windowHandle=source.window;config.displayIndex=source.display;config.backend=CaptureBackend::WindowsGraphicsCapture;
                DesktopCapturer capture;capture.Start(config);const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(1);
                while(!QThread::currentThread()->isInterruptionRequested()&&std::chrono::steady_clock::now()<until) {
                    auto frame=capture.TryCaptureFrame(std::chrono::milliseconds(30));if(!frame||frame->pixels.empty())continue;
                    auto image=CapturePreviewImage(*frame,{320,180});
                    QMetaObject::invokeMethod(this,[this,index,image]{
                        QIcon icon;const auto pixels=QPixmap::fromImage(image);icon.addPixmap(pixels,QIcon::Normal);icon.addPixmap(pixels,QIcon::Selected);previews_.insert(index,icon);
                        cards_->setProperty("previewCaptureCount",previews_.size());
                        for(int row=0;row<cards_->count();++row){auto* item=cards_->item(row);if(item->data(Qt::UserRole).isValid()&&item->data(Qt::UserRole).toInt()==index)item->setIcon(icon);}
                    },Qt::QueuedConnection);break;
                }
            }catch(...){}
        });
        connect(worker_,&QThread::finished,this,[this]{auto* worker=worker_;worker_=nullptr;worker->deleteLater();refresh_->setEnabled(true);cards_->setProperty("previewCaptureFinished",true);});worker_->start();
    }
};

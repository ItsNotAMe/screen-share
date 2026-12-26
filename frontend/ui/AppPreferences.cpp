#include "ui/AppPreferences.h"
#include "ui/DeviceNameCombo.h"
#include "ui/MicTestControl.h"
#include <QStandardItemModel>
#include "ui/UiStyle.h"
#include "ui/GlobalShortcuts.h"
#include <QKeyEvent>
#include <QPointer>
#include <QStyle>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace media = screenshare::media;

void StreamFields::populate(const media::StreamPreferences& preferences) const {
    preset->setCurrentIndex(int(preferences.preset));
    fps->addItem("Auto", 0);
    bitrate->addItem("Auto", 0);
    resolution->addItem("Auto", "auto");
    resolution->addItem("Native source size", "native");
    for (const auto& size : {QSize(1280, 720), QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160)})
        resolution->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
    if (preferences.resolution == media::ResolutionMode::Native)
        resolution->setCurrentIndex(1);
    if (preferences.resolution == media::ResolutionMode::Fixed) {
        const QSize size(preferences.width, preferences.height);
        int index = resolution->findData(size);
        if (index < 0) {
            resolution->addItem(QString("%1 × %2").arg(size.width()).arg(size.height()), size);
            index = resolution->count() - 1;
        }
        resolution->setCurrentIndex(index);
    }
    for (int value : {30, 60, 90, 120, 144, 240})
        fps->addItem(QString("%1 FPS").arg(value), value);
    int frameIndex = fps->findData(preferences.fpsMode == media::SettingMode::Auto ? 0 : preferences.fps);
    if (frameIndex < 0) {
        fps->addItem(QString("%1 FPS").arg(preferences.fps), preferences.fps);
        frameIndex = fps->count() - 1;
    }
    fps->setCurrentIndex(frameIndex);
    for (int value : {2, 4, 8, 12, 20, 40, 80})
        bitrate->addItem(QString("%1 Mbps").arg(value), value * 1000000);
    const int rate = preferences.bitrateLimitBps.value_or(0);
    int rateIndex = bitrate->findData(rate);
    if (rateIndex < 0) {
        bitrate->addItem(QString("%1 Mbps").arg(rate / 1000000.0), rate);
        rateIndex = bitrate->count() - 1;
    }
    bitrate->setCurrentIndex(rateIndex);
}

void StreamFields::apply(media::StreamPreferences& p) const {
    p.preset = media::StreamPreset(preset->currentIndex());
    p.resolution = resolution->currentIndex() == 0   ? media::ResolutionMode::Auto
                   : resolution->currentIndex() == 1 ? media::ResolutionMode::Native
                                                     : media::ResolutionMode::Fixed;
    if (p.resolution == media::ResolutionMode::Fixed) {
        const auto size = resolution->currentData().toSize();
        p.width = size.width();
        p.height = size.height();
    }
    p.fpsMode = fps->currentData().toInt() ? media::SettingMode::Manual : media::SettingMode::Auto;
    if (p.fpsMode == media::SettingMode::Manual)
        p.fps = fps->currentData().toInt();
    const int rate = bitrate->currentData().toInt();
    p.bitrateMode = rate ? media::SettingMode::Manual : media::SettingMode::Auto;
    p.bitrateLimitBps = rate ? std::optional<int>(rate) : std::nullopt;
    media::ValidateStreamPreferences(p);
}

namespace {
void heading(QVBoxLayout* body, const QString& title) {
    auto* label = new QLabel(title);
    label->setObjectName("SectionHeading");
    body->addWidget(label);
}

QVBoxLayout* group(QVBoxLayout* body) {
    auto* card = new QWidget;
    card->setObjectName("PreferenceGroup");
    auto* rows = new QVBoxLayout(card);
    rows->setContentsMargins(16, 0, 16, 0);
    rows->setSpacing(0);
    body->addWidget(card);
    return rows;
}

void row(QVBoxLayout* rows, const QString& title, QWidget* field) {
    if (rows->count()) {
        auto* line = new QFrame;
        line->setObjectName("PreferenceDivider");
        line->setFixedHeight(1);
        rows->addWidget(line);
    }
    auto* layout = new QHBoxLayout;
    layout->setContentsMargins(0, 8, 0, 8);
    layout->setSpacing(12);
    auto* label = new QLabel(title);
    label->setWordWrap(true);
    label->setMinimumHeight(37);
    label->setBuddy(field);
    field->setAccessibleName(title);
    layout->addWidget(label, 1);
    layout->addWidget(field, 0, Qt::AlignVCenter);
    rows->addLayout(layout);
}

QCheckBox* toggle(QVBoxLayout* rows, const QString& name, const QString& title, bool value) {
    auto* box = new QCheckBox;
    box->setObjectName(name);
    box->setProperty("roomSwitch", true);
    box->setFixedSize(44, 24);
    box->setChecked(value);
    row(rows, title, box);
    return box;
}
} // namespace

AppPreferences::AppPreferences(QWidget* owner, RoomProfile& profile, GlobalShortcuts& bindings) : QWidget(owner) {
    setObjectName("ProfilePreferences");
    auto* outer = new QHBoxLayout(this);
    outer->setContentsMargins(24, 20, 24, 16);
    auto* content = new QWidget;
    content->setMaximumWidth(884);
    outer->addWidget(content);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(18);
    auto* header = new QHBoxLayout;
    auto* previous = new QPushButton;
    previous->setObjectName("preferencesBack");
    previous->setIcon(uiIcon("chevron-left"));
    previous->setIconSize({22, 22});
    previous->setFixedSize(38, 38);
    previous->setToolTip("Back");
    previous->setAccessibleName("Back to previous page");
    connect(previous, &QPushButton::clicked, this, [this] {
        if (back)
            back();
    });
    header->addWidget(previous);
    auto* title = new QLabel("Settings");
    title->setObjectName("PageHeading");
    header->addWidget(title, 1);
    layout->addLayout(header);
    auto* columns = new QHBoxLayout;
    columns->setSpacing(24);
    navigation_ = new QVBoxLayout;
    navigation_->setSpacing(4);
    columns->addLayout(navigation_);
    pages_ = new QStackedWidget;
    pages_->setObjectName("PreferencePages");
    columns->addWidget(pages_, 1);
    layout->addLayout(columns, 1);
    general(profile);
    audio(profile);
    sharing(profile);
    shortcuts(bindings);
    navigation_->addStretch();
    error_ = new QLabel;
    error_->setObjectName("playbackError");
    error_->setWordWrap(true);
    error_->setTextFormat(Qt::PlainText);
    error_->hide();
    layout->addWidget(error_);
    connect(pages_, &QStackedWidget::currentChanged, this, [this] { showError({}); });
}

QVBoxLayout* AppPreferences::page(const QString& title, const QString& icon) {
    auto* scroll = new QScrollArea;
    scroll->setObjectName("PreferenceScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* panel = new QWidget;
    panel->setObjectName("PreferenceBody");
    auto* body = new QVBoxLayout(panel);
    body->setContentsMargins(0, 2, 6, 2);
    body->setSpacing(10);
    scroll->setWidget(panel);
    const int index = pages_->addWidget(scroll);
    auto* button = new QPushButton(uiIcon(icon), "  " + title);
    button->setObjectName("preferences" + title);
    button->setAccessibleName(title);
    button->setProperty("preferenceNav", true);
    button->setFixedSize(164, 40);
    button->setIconSize({18, 18});
    button->setCheckable(true);
    button->setChecked(index == 0);
    navigation_->addWidget(button);
    connect(button, &QPushButton::clicked, this, [this, button, index] {
        button->setChecked(true);
        pages_->setCurrentIndex(index);
    });
    connect(pages_, &QStackedWidget::currentChanged, button,
            [button, index](int current) { button->setChecked(index == current); });
    return body;
}

void AppPreferences::openGeneral(bool editName) {
    pages_->setCurrentIndex(0);
    if (editName) {
        nickname_->setFocus();
        nickname_->selectAll();
    }
}

void AppPreferences::showError(const QString& message) {
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
}

void AppPreferences::general(RoomProfile& profile) {
    auto* body = page("General", "user-circle");
    heading(body, "Profile");
    auto* identity = group(body);
    nickname_ = new QLineEdit(profile.nickname());
    nickname_->setObjectName("profileNickname");
    nickname_->setMaxLength(32);
    nickname_->setFixedWidth(222);
    row(identity, "Nickname", nickname_);
    auto* warning = new QLabel;
    warning->setObjectName("profileError");
    warning->setTextFormat(Qt::PlainText);
    warning->setWordWrap(true);
    warning->hide();
    identity->addWidget(warning);
    connect(nickname_, &QLineEdit::textChanged, this, [this, &profile, warning](const QString& value) {
        warning->show();
        auto name = RoomProfile::normalizeNickname(value);
        if (!name) {
            warning->setText("Use 1–32 characters without control characters.");
            return;
        }
        if (!profile.saveNickname(*name)) {
            warning->setText("Could not save nickname.");
            return;
        }
        warning->clear();
        warning->hide();
        if (nicknameChanged)
            nicknameChanged(*name, warning);
    });
    body->addSpacing(2);
    heading(body, "Video playback");
    auto* playback = group(body);
    auto* decoder = new QComboBox;
    decoder->setObjectName("profileDecoder");
    decoder->addItem("Automatic", "auto");
    decoder->addItem("Software compatibility", "software");
    decoder->setCurrentIndex(decoder->findData(profile.decoder()));
    styleComboPopup(decoder);
    decoder->setFixedWidth(222);
    row(playback, "Video decoding", decoder);
    connect(decoder, &QComboBox::currentIndexChanged, this, [this, &profile, decoder] {
        if (!profile.saveDecoder(decoder->currentData().toString())) {
            const QSignalBlocker block(decoder);
            decoder->setCurrentIndex(decoder->findData(profile.decoder()));
            return showError("Could not save video decoding preference.");
        }
        showError({});
    });
    body->addSpacing(2);
    heading(body, "Updates");
    auto* automatic = toggle(group(body), "automaticUpdates", "Install updates automatically on exit", profile.automaticUpdates());
    automatic->setToolTip("Download verified updates in the background and install when ScreenShare closes.");
    connect(automatic, &QCheckBox::toggled, this, [this, &profile, automatic](bool enabled) {
        if (!profile.saveAutomaticUpdates(enabled)) {
            const QSignalBlocker block(automatic);
            automatic->setChecked(!enabled);
            return showError("Could not save update preference.");
        }
        showError({});
        if (automaticUpdatesChanged) automaticUpdatesChanged(enabled);
    });
    body->addStretch();
}

void AppPreferences::audio(RoomProfile& profile) {
    using Device = RoomProfile::Device;
    auto* body = page("Audio", "headphones");
    const int index = pages_->count() - 1;
    auto* test = new MicTestControl;
    test->error = [this](const QString& message) { showError(message); };
    test->finished = [this](bool restore) { if (micTestActive) micTestActive(false, restore); };
    test->startTest = [this, &profile]() -> std::unique_ptr<media::MicrophoneTest> {
        // Never substitute the default microphone for an unavailable selection.
        const auto mic = AudioDevices::resolve(Device::Microphone, profile.deviceKey(Device::Microphone), listDevices);
        const auto output = AudioDevices::resolve(Device::VoiceOutput, profile.deviceKey(Device::VoiceOutput), listDevices);
        if (!mic || !output || !micTestDevices) {
            showError(!mic ? "Select an available microphone first." : "Select an available voice output first.");
            return {};
        }
        if (micTestActive) {
            const auto reason = micTestActive(true, false);
            if (!reason.isEmpty()) {
                showError(reason);
                return {};
            }
        }
        return std::make_unique<media::MicrophoneTest>(micTestDevices(*mic, *output), micTestEcho, profile.noiseSuppression());
    };
    const auto addDevice = [&](QVBoxLayout* rows, Device role) {
        auto* combo = new DeviceNameCombo;
        const bool input = role == Device::Microphone;
        const bool chatOutput = role == Device::VoiceOutput;
        combo->setObjectName(input ? "profileMicrophone" : chatOutput ? "profileVoiceOutput" : "profileOutput");
        combo->setFixedWidth(270);
        styleComboPopup(combo);
        row(rows, input ? "Microphone" : chatOutput ? "Voice output" : "Stream output", combo);
        combo->refresh = [this, &profile, role, combo, input, chatOutput] {
            const QSignalBlocker block(combo);
            const auto saved = profile.deviceKey(role);
            combo->clear();
            const QString system = chatOutput ? "Default communications" : "Windows default";
            combo->addItem(system, QString());
            int selected = 0;
            bool failed = false;
            try {
                QHash<QString,int> duplicates;
                for (const auto& device : listDevices(role)) {
                    auto name = QString::fromStdWString(device.name);
                    const int number = ++duplicates[name];
                    if (number > 1) name += QString(" (%1)").arg(number);
                    if (device.isDefault) combo->setItemText(0,system + " · " + name);
                    combo->addItem(name, QString::fromStdWString(device.id));
                    if (AudioDevices::key(device.id) == saved) selected = combo->count() - 1;
                }
            } catch (...) {
                failed = true;
            }
            if (failed || (!selected && !saved.isEmpty())) {
                if (!saved.isEmpty()) selected = combo->count();
                combo->addItem(failed ? "Device list unavailable" :
                               input ? "Saved mic unavailable" : "Unavailable · " + system);
                auto* model = qobject_cast<QStandardItemModel*>(combo->model());
                if (model) model->item(combo->count()-1)->setEnabled(false);
            }
            combo->setCurrentIndex(selected);
        };
        connect(pages_, &QStackedWidget::currentChanged, combo, [combo,index](int page) {
            if (page == index) combo->refresh();
        });
        connect(combo, &QComboBox::activated, this, [this, &profile, combo, role, input, test] {
            const auto id = combo->currentData().toString();
            const auto key = AudioDevices::key(id.toStdWString());
            const bool changed = profile.deviceKey(role) != key;
            if (role != Device::Output) test->stop(!input || !changed);
            if (changed && !profile.saveDeviceKey(role,key)) {
                combo->refresh();
                return showError("Could not save the audio device.");
            }
            showError({});
            if (input && changed && inputChanged) inputChanged(key);
            if (role == Device::VoiceOutput && voiceOutputChanged) voiceOutputChanged(id);
            if (role == Device::Output && outputChanged) outputChanged(id,combo->currentText());
        });
    };
    heading(body, "Voice chat");
    auto* chat = group(body);
    auto* voice = toggle(chat, "profileShowVoice", "Show voice chat in rooms", profile.showVoice());
    voice->setToolTip("Turning this off also leaves your current voice chat.");
    connect(voice, &QCheckBox::toggled, this, [this, &profile, voice](bool show) {
        if (!profile.saveShowVoice(show)) {
            const QSignalBlocker block(voice);
            voice->setChecked(!show);
            return showError("Could not save the voice preference.");
        }
        if (voiceChanged)
            voiceChanged(show);
        showError({});
    });
    addDevice(chat, Device::Microphone);
    addDevice(chat, Device::VoiceOutput);
    auto* suppression = new QComboBox;
    suppression->setObjectName("profileNoiseSuppression");
    suppression->setFixedWidth(270);
    styleComboPopup(suppression);
    using Level = media::NoiseSuppression;
    suppression->addItem("Off", int(Level::Off));
    suppression->addItem("Low", int(Level::Low));
    suppression->addItem("Moderate", int(Level::Moderate));
    suppression->addItem("High", int(Level::High));
    suppression->addItem("Very high", int(Level::VeryHigh));
    suppression->setCurrentIndex(suppression->findData(int(profile.noiseSuppression())));
    row(chat, "Noise suppression", suppression);
    connect(suppression, &QComboBox::activated, this, [this, &profile, suppression, test] {
        const auto level = Level(suppression->currentData().toInt());
        if (!profile.saveNoiseSuppression(level)) {
            suppression->setCurrentIndex(suppression->findData(int(profile.noiseSuppression())));
            return showError("Could not save noise suppression.");
        }
        test->setNoiseSuppression(level);
        if (suppressionChanged) suppressionChanged(level);
        showError({});
    });
    row(chat, "Microphone test", test);
    body->addSpacing(2);
    heading(body, "Playback");
    auto* playback = group(body);
    addDevice(playback, Device::Output);
    auto* volumeRow = new QWidget;
    auto* inlineVolume = new QHBoxLayout(volumeRow);
    inlineVolume->setContentsMargins(0, 0, 0, 0);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setObjectName("defaultVolumeSlider");
    slider->setAccessibleName("Initial volume");
    slider->setRange(0, 100);
    slider->setTracking(false);
    auto* volume = new QSpinBox;
    volume->setObjectName("profileVolume");
    volume->setAccessibleName("Initial volume in percent");
    volume->setRange(0, 100);
    volume->setSuffix("%");
    volume->setButtonSymbols(QAbstractSpinBox::NoButtons);
    volume->setAlignment(Qt::AlignCenter);
    volume->setFixedWidth(68);
    const auto initial = profile.playback();
    volume->setValue(initial.volume);
    slider->setValue(initial.volume);
    inlineVolume->addWidget(slider, 1);
    inlineVolume->addWidget(volume);
    volumeRow->setFixedWidth(270);
    row(playback, "Initial stream volume", volumeRow);
    auto* muted = toggle(playback, "profileMuted", "Start streams muted", initial.muted);
    connect(slider, &QSlider::valueChanged, volume, &QSpinBox::setValue);
    connect(volume, &QSpinBox::valueChanged, slider, &QSlider::setValue);
    auto save = [this, &profile, muted, volume, slider] {
        if (!profile.savePlayback({volume->value(), muted->isChecked()})) {
            const QSignalBlocker a(volume), b(muted);
            const auto saved = profile.playback();
            volume->setValue(saved.volume);
            slider->setValue(saved.volume);
            muted->setChecked(saved.muted);
            return showError("Could not save playback preferences.");
        }
        showError({});
    };
    connect(volume, &QSpinBox::valueChanged, this, save);
    connect(muted, &QCheckBox::toggled, this, save);
    auto* sounds = toggle(playback, "profileRoomSounds", "Room notification sounds", profile.roomSounds());
    sounds->setToolTip("Hear when someone joins, leaves, watches your screen or requests control.");
    connect(sounds, &QCheckBox::toggled, this, [this, &profile, sounds](bool enabled) {
        if (!profile.saveRoomSounds(enabled)) {
            const QSignalBlocker block(sounds);
            sounds->setChecked(profile.roomSounds());
            return showError("Could not save notification sounds.");
        }
        showError({});
    });
    body->addStretch();
}

void AppPreferences::sharing(RoomProfile& profile) {
    auto* body = page("Sharing", "display");
    heading(body, "Sharing defaults");
    auto* video = group(body);
    StreamFields fields{new QComboBox, new QComboBox, new QComboBox, new QComboBox};
    fields.preset->addItems({"Gaming", "Quality"});
    fields.populate(profile.streamPreferences());
    const auto add = [&](QComboBox* field, const QString& title, const QString& name) {
        field->setObjectName(name);
        field->setFixedWidth(222);
        styleComboPopup(field);
        row(video, title, field);
        connect(field, &QComboBox::currentIndexChanged, this,
                [this, &profile, fields, field, last = field->currentIndex()](int index) mutable {
                    auto prefs = profile.streamPreferences();
                    try {
                        fields.apply(prefs);
                        if (profile.saveStreamPreferences(prefs)) {
                            last = index;
                            return showError({});
                        }
                    } catch (const std::exception&) {
                    }
                    const QSignalBlocker block(field);
                    field->setCurrentIndex(last);
                    showError("Could not save sharing defaults.");
                });
    };
    add(fields.preset, "Preset", "profilePreset");
    add(fields.resolution, "Resolution", "profileResolution");
    add(fields.fps, "Frame rate", "profileFps");
    add(fields.bitrate, "Bitrate limit", "profileBitrate");
    auto* audio = toggle(video, "profileAudio", "Include audio by default", profile.includeAudio());
    connect(audio, &QCheckBox::toggled, this, [this, &profile, audio](bool include) {
        if (!profile.saveIncludeAudio(include)) {
            const QSignalBlocker block(audio);
            audio->setChecked(!include);
            return showError("Could not save the audio preference.");
        }
        showError({});
    });
    body->addStretch();
}

namespace {
class ShortcutButton final : public QPushButton {
  public:
    ShortcutButton(QWidget* field, GlobalShortcuts& keys, GlobalShortcuts::Action action, QLabel* note)
        : QPushButton(field), keys_(&keys), action_(action), note_(note), clear_(new QPushButton(field)) {
        setFixedSize(164, 36);
        setObjectName("bindShortcut" + QString::number(action));
        clear_->setFixedSize(32, 34);
        clear_->setObjectName("clearShortcut" + QString::number(action));
        clear_->setProperty("clearShortcut", true);
        clear_->setIcon(uiIcon("window-close"));
        clear_->setAccessibleName("Clear " + keys.title(action));
        clear_->setToolTip("Clear shortcut");
        connect(clear_, &QPushButton::clicked, this, [this] { finish(keys_->clear(action_)); });
        connect(this, &QPushButton::clicked, this, [this] {
            if (recording_)
                return finish();
            setFocus();
            keys_->setRecording(true);
            recording_ = true;
            refresh();
        });
        refresh();
    }
    QPushButton* clearButton() const { return clear_; }

  private:
    void refresh(const QString& error = {}) {
        const QString keys = keys_->binding(action_);
        setText(recording_ ? "Press keys…" : keys.isEmpty() ? "Set shortcut" : keys);
        setAccessibleName(keys_->title(action_) + ", " + text());
        clear_->setEnabled(!keys.isEmpty());
        clear_->setVisible(!keys.isEmpty());
        setProperty("recording", recording_);
        style()->unpolish(this);
        style()->polish(this);
        const QString feedback = error.isEmpty() ? keys_->unavailable() : error;
        note_->setText(!feedback.isEmpty() ? feedback
                       : recording_
                           ? "Use Ctrl or Alt with a letter or number, or F1–F11. Esc cancels."
                           : "Select a shortcut to change it. Voice shortcuts only work after you join voice.");
        note_->setProperty("warning", !feedback.isEmpty());
        note_->style()->unpolish(note_);
        note_->style()->polish(note_);
    }
    void finish(const QString& error = {}) {
        if (recording_)
            keys_->setRecording(false);
        recording_ = false;
        refresh(error);
    }
    void focusOutEvent(QFocusEvent* e) override {
        if (recording_ && keys_)
            finish();
        QPushButton::focusOutEvent(e);
    }
    void hideEvent(QHideEvent* e) override {
        if (recording_ && keys_)
            finish();
        QPushButton::hideEvent(e);
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (!recording_)
            return QPushButton::keyPressEvent(e);
        e->accept();
        if (e->isAutoRepeat())
            return;
        switch (e->key()) {
        case Qt::Key_Shift:
        case Qt::Key_Control:
        case Qt::Key_Alt:
        case Qt::Key_Meta:
            return;
        case Qt::Key_Escape:
            return finish();
        case Qt::Key_Delete:
        case Qt::Key_Backspace:
            return finish(keys_->clear(action_));
        }
        // Windows registers virtual keys, even when a non-Latin layout or
        // Shift changes the character produced by a letter or digit.
        const auto vk = e->nativeVirtualKey();
        const bool physical = (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9');
        const auto combination = physical ? QKeyCombination(e->modifiers(), Qt::Key(vk)) : e->keyCombination();
        const auto error = keys_->assign(action_, combination);
        if (error.isEmpty())
            finish();
        else
            refresh(error);
    }
    QPointer<GlobalShortcuts> keys_;
    GlobalShortcuts::Action action_;
    QLabel* note_;
    QPushButton* clear_;
    bool recording_ = false;
};
} // namespace

void AppPreferences::shortcuts(GlobalShortcuts& bindings) {
    auto* body = page("Shortcuts", "keyboard");
    heading(body, "Global room shortcuts");
    auto* rows = group(body);
    auto* note = new QLabel;
    note->setWordWrap(true);
    note->setTextFormat(Qt::PlainText);
    note->setObjectName("shortcutHelp");
    for (int i = 0; i < GlobalShortcuts::Count; ++i) {
        const auto action = GlobalShortcuts::Action(i);
        auto* field = new QWidget;
        auto* layout = new QHBoxLayout(field);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        auto* key = new ShortcutButton(field, bindings, action, note);
        layout->addWidget(key);
        layout->addWidget(key->clearButton());
        field->setFixedWidth(202);
        layout->setAlignment(Qt::AlignLeft);
        row(rows, bindings.title(action), field);
    }
    body->addWidget(note);
    body->addStretch();
}

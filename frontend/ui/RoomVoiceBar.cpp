#include "RoomVoiceBar.h"
#include "AudioDevices.h"
#include "media/audio/WasapiPcmEndpoint.h"
#include "RoomInputMenu.h"
#include "Toast.h"
#include "UiStyle.h"
#include "media/audio/SilentPcmCapture.h"
#include "media/audio/DiscardPcmPlayout.h"
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QStyleOptionButton>
#include <QTextBoundaryFinder>
#include <QVBoxLayout>

using namespace screenshare::media;
namespace {
class CountButton final : public QPushButton {
    bool menu_;
    bool compact_ = false;
    int count_ = 0;

public:
    explicit CountButton(bool menu) : QPushButton(menu ? "Voice" : "Join voice"), menu_(menu) {
        setIcon(uiIcon("headphones", "#83e8db"));
    }
    void setCount(int count) {
        if (count_ != count) {
            count_ = count;
            update();
        }
        setAccessibleName(text() + QString(", %1 in voice").arg(count));
    }
    void setCompact(bool compact) {
        compact_ = compact;
        updateGeometry();
        update();
    }
    QSize sizeHint() const override {
        return {compact_ ? 40 : fontMetrics().horizontalAdvance(text()) + 74 + (menu_ ? 19 : 0), 34};
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton opt;
        initStyleOption(&opt);
        opt.text.clear();
        opt.icon = {};
        QPainter p(this);
        style()->drawControl(QStyle::CE_PushButton, &opt, &p, this);
        p.setRenderHint(QPainter::Antialiasing);
        const int y = height() / 2;
        icon().paint(&p, QRect(11, y - 8, 16, 16));
        if (compact_) return;
        p.setPen(palette().buttonText().color());
        p.drawText(rect().adjusted(34, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, text());
        const QRect pill(width() - (menu_ ? 50 : 31), y - 9, 20, 18);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#2d4d42"));
        p.drawRoundedRect(pill, 5, 5);
        p.setPen(QColor("#d9f5eb"));
        p.drawText(pill, Qt::AlignCenter, QString::number(count_));
        if (menu_) uiIcon("chevron-down", "#83e8db").paint(&p, QRect(width() - 24, y - 7, 14, 14));
    }
};
} // namespace

RoomVoiceBar::RoomVoiceBar(Connection& connection, bool loopback, bool visible)
    : connection_(connection), devices_(WasapiVoiceEndpoints()), visible_(visible) {
    if (loopback)
        loopbackDevices_ = PcmEndpointFactories{[] { return std::make_unique<SilentPcmCapture>(); },
                                              [] { return std::make_unique<DiscardPcmPlayout>(); }};
    setObjectName("roomVoice");
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    join_ = new CountButton(false);
    join_->setObjectName("joinVoice");
    levels_ = new CountButton(true);
    levels_->setObjectName("voiceLevels");
    mic_ = new QPushButton;
    mic_->setObjectName("voiceMic");
    leave_ = new QPushButton;
    leave_->setObjectName("leaveVoice");
    leave_->setFixedWidth(40);
    leave_->setIcon(uiIcon("phone-off", "#ffb1a4"));
    leave_->setAccessibleName("Leave voice");
    leave_->setToolTip("Leave voice and stay in the room");
    levels_->setToolTip("Voice volume and push to talk");
    for (auto* button : {join_, levels_, mic_, leave_}) {
        button->setFixedHeight(34);
        button->setIconSize(button == leave_ ? QSize(20, 20) : QSize(16, 16));
        row->addWidget(button);
    }
    menu_ = new RoomInputMenu(this);
    menu_->setObjectName("voiceMixer");
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);
    auto* heading = new QLabel("Voice volume");
    heading->setObjectName("SectionHeading");
    layout->addWidget(heading);
    list_ = new QVBoxLayout;
    list_->setSpacing(6);
    layout->addLayout(list_);
    push_ = new QCheckBox("Push to talk");
    push_->setObjectName("voicePushToTalk");
    push_->setToolTip("Hold the mic button, or hold Space while it has focus.");
    layout->addWidget(push_);
    menu_->setContent(body);
    connect(push_, &QCheckBox::toggled, this, [this] {
        microphone(false);
        render();
    });
    connect(levels_, &QPushButton::clicked, this, [this] { menu_->openBelowRight(this); });
    connect(join_, &QPushButton::clicked, this, [this] {
        if (requested_ || !visible_ || !connection_.Ready() || (canJoin && !canJoin())) return;
        requested_ = true;
        connection_.JoinVoice(true);
        deadline_.start(10000);
        render();
    });
    connect(leave_, &QPushButton::clicked, this, [this] { leave(); });
    connect(mic_, &QPushButton::clicked, this, [this] {
        toggleMic();
    });
    connect(mic_, &QPushButton::pressed, this, [this] {
        if (push_->isChecked()) microphone(true);
    });
    connect(mic_, &QPushButton::released, this, [this] {
        if (push_->isChecked()) microphone(false);
    });
    mic_->installEventFilter(this);
    deadline_.setSingleShot(true);
    connect(&deadline_, &QTimer::timeout, this, [this] {
        leave();
        Toast::show(window(), "Could not join voice. Try again.");
    });
    connect(&poll_, &QTimer::timeout, this, [this] { poll(); });
    connection_.voiceFull = [this] {
        if (requested_ && !session_) {
            disconnectVoice();
            Toast::show(window(), "Voice is full. Up to 8 people can talk at once.");
        }
    };
    connection_.voiceReceived = [this](qint64 from, qint64 to, const QString& sdp, qint64 round) {
        if (session_ && to == self_ && volumes_.contains(from)) session_->Receive(from, sdp.toStdString(), round);
    };
    connection_.voiceRestart = [this](qint64 from, qint64 to, qint64 round) {
        if (!session_ || to != self_ || !volumes_.contains(from) || round <= 0) return;
        session_->Restart(from, round);
        retrying_.remove(from);
        status_.peers.erase(from);
        if (indicatorsChanged) indicatorsChanged();
    };
    render();
}
bool RoomVoiceBar::eventFilter(QObject* obj, QEvent* event) {
    if (obj == mic_ && push_->isChecked() && microphone_ && !shortcutHeld_ &&
        (event->type() == QEvent::FocusOut || event->type() == QEvent::Hide ||
         event->type() == QEvent::WindowDeactivate || event->type() == QEvent::UngrabMouse))
        microphone(false);
    return QWidget::eventFilter(obj, event);
}
void RoomVoiceBar::toggleMic() {
    if (!push_->isChecked()) microphone(!microphone_);
}
void RoomVoiceBar::holdToTalk(bool pressed) {
    // A hold only owns a microphone it opened. Never carry a release across
    // a manual mute, device failure, or a fresh voice session.
    if (!pressed) {
        if (shortcutHeld_) microphone(false);
    } else if (session_ && !microphone_ && !testing_ && visible_ && connection_.Ready()) {
        shortcutHeld_ = true;
        microphone(true);
    }
}
void RoomVoiceBar::setInputDevice(const QByteArray& key) {
    resumeMic_ = false;
    microphone(false);
    // Resolve on the capture worker only after explicit unmute. If a saved
    // microphone is missing, never substitute a different recording device.
    devices_.capture = [key] {
        const auto id = AudioDevices::resolve(RoomProfile::Device::Microphone, key);
        if (!id) throw std::runtime_error("Selected microphone unavailable");
        return WasapiVoiceEndpoints(*id).capture();
    };
    if (session_ && !loopbackDevices_) session_->SetInputDevice(devices_.capture);
}
void RoomVoiceBar::setOutputDevice(const std::wstring& id) {
    devices_.playout = WasapiVoiceEndpoints({},id).playout;
    if (session_ && !loopbackDevices_) session_->SetOutputDevice(devices_.playout);
}
void RoomVoiceBar::setNoiseSuppression(NoiseSuppression level) {
    suppression_ = level;
    if (session_) session_->SetNoiseSuppression(level);
}
void RoomVoiceBar::applyVolumes() {
    if (!session_) return;
    auto levels = volumes_;
    if (testing_) for (auto& [seat, gain] : levels) gain = 0;
    session_->SetPeers(std::move(levels));
}
void RoomVoiceBar::setTesting(bool active, bool restore) {
    if (testing_ == active) return;
    testing_ = active;
    if (active) {
        resumeMic_ = microphone_ && !shortcutHeld_ && !push_->isChecked();
        microphone(false);
    } else {
        if (restore && resumeMic_ && !push_->isChecked()) microphone(true);
        resumeMic_ = false;
    }
    applyVolumes();
}
void RoomVoiceBar::microphone(bool enabled) {
    if (!enabled) shortcutHeld_ = false;
    if (!session_ || enabled == microphone_ || (enabled && testing_)) return;
    microphone_ = enabled;
    status_.localSpeaking = false;
    session_->SetMicrophone(enabled);
    render();
    if (indicatorsChanged) indicatorsChanged();
}
void RoomVoiceBar::setCompact(bool compact) {
    if (compact == compact_) return;
    compact_ = compact;
    for (auto* button : {join_, levels_}) static_cast<CountButton*>(button)->setCompact(compact);
    render();
}
void RoomVoiceBar::render() {
    setVisible(visible_ && supported_ && connection_.Ready());
    join_->setVisible(!session_);
    join_->setEnabled(!requested_ && !retiring_ && names_.size() < VoiceCapacity);
    join_->setToolTip(requested_                       ? "Joining voice…"
                      : names_.size() >= VoiceCapacity ? "Voice is full (8 people)"
                                                       : "Join with microphone muted");
    static_cast<CountButton*>(join_)->setCount(int(names_.size()));
    static_cast<CountButton*>(levels_)->setCount(int(names_.size()));
    for (auto* button : {levels_, mic_, leave_})
        button->setVisible(bool(session_));
    const bool hold = push_->isChecked();
    mic_->setFixedWidth(compact_ ? 40 : mic_->fontMetrics().horizontalAdvance("Hold to talk") + 46);
    mic_->setText(compact_ ? "" : microphone_ ? "Mic on" : hold ? "Hold to talk" : "Muted");
    mic_->setAccessibleName(hold ? "Hold to talk" : microphone_ ? "Mute microphone" : "Unmute microphone");
    mic_->setToolTip(hold ? push_->toolTip() : mic_->accessibleName());
    mic_->setIcon(uiIcon(microphone_ ? "mic" : "mic-off", microphone_ ? "#83e8db" : "#f1b9b1"));
    if (mic_->property("transmitting").toBool() != microphone_) {
        mic_->setProperty("transmitting", microphone_);
        mic_->style()->unpolish(mic_);
        mic_->style()->polish(mic_);
    }
}
void RoomVoiceBar::setPreference(bool show) {
    visible_ = show;
    if (!show) leave();
    render();
}
void RoomVoiceBar::disconnectVoice() {
    resumeMic_ = false;
    retiring_ = 0;
    requested_ = false;
    poll_.stop();
    deadline_.stop();
    menu_->hide();
    microphone(false);
    session_.reset();
    status_ = {};
    retrying_.clear();
    volumes_.clear();
    names_.remove(self_);
    self_ = 0;
    render();
    if (indicatorsChanged) indicatorsChanged();
}
void RoomVoiceBar::leave() {
    const auto old = self_;
    if (requested_) connection_.JoinVoice(false);
    disconnectVoice();
    // Wait for the roster to retire this seat before another join. A rename
    // or screen change already in flight can still contain the old seat.
    retiring_ = old;
    render();
}
void RoomVoiceBar::sync(const Connection::Roster& roster, const QHash<QString, QString>& labels) {
    supported_ = roster.voiceLimit == VoiceCapacity;
    QMap<qint64, QString> names;
    QHash<qint64, QString> members;
    retrySupported_.clear();
    // A reconnect replaces voice seats, but preserves the room identity.
    // Keep local mute/gain only while that member is still in the roster.
    volumeByMember_.removeIf([&](auto it) { return !labels.contains(it.key()); });
    qint64 seat = 0;
    for (const auto& m : roster.members)
        if (m.voice && m.connected) {
            if (m.id == connection_.self()) seat = m.voice;
            names.insert(m.voice, labels.value(m.id, m.name));
            members.insert(m.voice, m.id);
            if (m.voiceRetry) retrySupported_.insert(m.voice);
        }
    retrying_.removeIf([&](auto it) { return !members.contains(it.key()); });
    if (retiring_ != seat) retiring_ = 0;
    if (session_ && seat != self_) disconnectVoice();
    bool rebuild = names_ != names;
    names_ = names;
    if (requested_ && seat && !session_) {
        deadline_.stop();
        self_ = seat;
        try {
            session_ = std::make_unique<Session>(seat, loopbackDevices_.value_or(devices_), echo_, !loopbackDevices_);
            session_->SetNoiseSuppression(suppression_);
            poll_.start(80);
            rebuild = true;
        } catch (...) {
            leave();
            Toast::show(window(), "Could not start voice.");
            return;
        }
    }
    if (rebuild && session_) {
        Session::Volumes next;
        for (auto it = members.cbegin(); it != members.cend(); ++it)
            if (it.key() != self_) next[it.key()] = volumeByMember_.value(it.value(), 100);
        volumes_ = std::move(next);
        applyVolumes();
        updateMixer(members);
    }
    render();
}
void RoomVoiceBar::updateMixer(const QHash<qint64, QString>& members) {
    while (list_->count()) {
        auto* item = list_->takeAt(0);
        delete item->widget();
        delete item;
    }
    if (volumes_.empty()) list_->addWidget(new QLabel("Only you are in voice"));
    for (auto [seat, gain] : volumes_) {
        auto* item = new QWidget;
        auto* row = new QHBoxLayout(item);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(9);
        auto* avatar = new QLabel;
        avatar->setObjectName("voiceAvatar");
        avatar->setTextFormat(Qt::PlainText);
        avatar->setAlignment(Qt::AlignCenter);
        avatar->setFixedSize(26, 26);
        QTextBoundaryFinder boundary(QTextBoundaryFinder::Grapheme, names_[seat]);
        avatar->setText(names_[seat].left(boundary.toNextBoundary()).toUpper());
        auto* name = new QLabel;
        name->setTextFormat(Qt::PlainText);
        name->setFixedWidth(82);
        name->setText(name->fontMetrics().elidedText(names_[seat], Qt::ElideRight, 80));
        name->setToolTip(names_[seat].toHtmlEscaped());
        auto* slider = new QSlider(Qt::Horizontal);
        slider->setObjectName("voiceVolume");
        slider->setAccessibleName(names_[seat] + " voice volume");
        slider->setRange(0, Session::MaxVolume);
        slider->setFixedSize(112, 26);
        slider->setValue(gain);
        auto* amount = new QLabel(QString::number(gain) + "%");
        amount->setFixedWidth(42);
        amount->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
        row->addWidget(avatar);
        row->addWidget(name);
        row->addWidget(slider);
        row->addWidget(amount);
        list_->addWidget(item);
        connect(slider, &QSlider::valueChanged, this, [this, seat, member = members.value(seat), amount](int value) {
            if (!session_ || !volumes_.contains(seat)) return;
            amount->setText(QString::number(value) + "%");
            volumes_[seat] = value;
            volumeByMember_[member] = value;
            applyVolumes();
            if (indicatorsChanged) indicatorsChanged();
        });
    }
    menu_->refreshSize();
}
QString RoomVoiceBar::indicator(qint64 seat) const {
    if (!session_ || !seat) return {};
    if (seat == self_) return !microphone_ ? "Muted" : status_.localSpeaking ? "Speaking" : "Mic on";
    if (!volumes_.contains(seat)) return {};
    if (retrying_.contains(seat)) return "Connecting";
    auto found = status_.peers.find(seat);
    if (found == status_.peers.end()) return "Connecting";
    const auto& peer = found->second;
    if (peer.failed) return "Voice unavailable";
    if (!peer.connected) return "Connecting";
    if (!volumes_.at(seat)) return "Muted for you";
    return peer.muted ? "Muted" : peer.speaking ? "Speaking" : "Mic on";
}
void RoomVoiceBar::poll() {
    if (!session_) return;
    auto next = session_->Poll();
    if (next.failed) {
        leave();
        Toast::show(window(), "Voice stopped. Try joining again.");
        return;
    }
    if (next.microphoneIssue != Session::MicrophoneIssue::None) {
        resumeMic_ = false;
        microphone(false);
        if (next.microphoneIssue == Session::MicrophoneIssue::DeviceChanged)
            Toast::show(window(), push_->isChecked() ? "Microphone changed. Release and hold again to talk."
                                                     : "Microphone changed. Unmute to use the new microphone.");
        else
            Toast::show(window(), "Microphone unavailable. Check Settings → Audio and Windows microphone access.");
    }
    if (next.playbackFailed && !status_.playbackFailed) Toast::show(window(), "Voice output unavailable. Retrying…");
    for (auto& [to, sdp] : next.outgoing)
        if (volumes_.contains(to)) connection_.SendVoice(self_, to, QString::fromStdString(sdp), next.peers.at(to).round);
    bool changed = status_.localSpeaking != next.localSpeaking || status_.peers != next.peers;
    for (const auto& [id, peer] : next.peers) {
        if (!peer.failed || !volumes_.contains(id)) continue;
        if (retrying_.contains(id)) {
            if (!retrying_.value(id).hasExpired()) continue;
            retrying_.remove(id);
            changed = true;
        } else {
            if (status_.peers.contains(id) && status_.peers.at(id).failed) continue;
            // Older services ignore the join capability and never advertise
            // it in the roster. Do not send unknown commands to them.
            if (peer.canRetry && retrySupported_.contains(self_) && retrySupported_.contains(id)) {
                retrying_.insert(id, QDeadlineTimer(5000));
                connection_.RetryVoice(self_, id, peer.round);
                continue;
            }
        }
        Toast::show(window(), "Direct voice connection failed. Leave and rejoin voice to retry.");
    }
    status_ = std::move(next);
    if (changed && indicatorsChanged) indicatorsChanged();
}

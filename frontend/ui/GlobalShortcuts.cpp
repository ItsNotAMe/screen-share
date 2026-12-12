#include "ui/GlobalShortcuts.h"
#include "shared/RoomProfile.h"
#include <QCoreApplication>
#include <QKeySequence>
#include <windows.h>

namespace {
using Action = GlobalShortcuts::Action;
constexpr std::array names{"microphone", "talk", "playback", "player", "share"};

unsigned nativeKey(QKeyCombination keys) {
    const auto key = keys.key();
    const auto mods = keys.keyboardModifiers();
    if (mods & ~(Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier))
        return 0;
    if (key >= Qt::Key_F1 && key <= Qt::Key_F11) {
        if ((key == Qt::Key_F1 && mods == Qt::ShiftModifier) || (key == Qt::Key_F4 && mods == Qt::AltModifier))
            return 0;
        return VK_F1 + (key - Qt::Key_F1);
    }
    if (!(mods & (Qt::ControlModifier | Qt::AltModifier)))
        return 0;
    if (mods == (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier) &&
        (key == Qt::Key_P || key == Qt::Key_F || key == Qt::Key_Q))
        return 0;
    if ((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9))
        return unsigned(key);
    return 0;
}

unsigned nativeModifiers(QKeyCombination keys) {
    auto mods = keys.keyboardModifiers();
    return ((mods & Qt::ControlModifier) ? MOD_CONTROL : 0) | ((mods & Qt::ShiftModifier) ? MOD_SHIFT : 0) |
           ((mods & Qt::AltModifier) ? MOD_ALT : 0);
}

bool stillDown(QKeyCombination keys) {
    const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    const auto mods = nativeModifiers(keys);
    return down(nativeKey(keys)) && (!(mods & MOD_CONTROL) || down(VK_CONTROL)) &&
           (!(mods & MOD_ALT) || down(VK_MENU)) && (!(mods & MOD_SHIFT) || down(VK_SHIFT));
}

int reserve(QKeyCombination keys) {
    // A fresh thread-local ID also invalidates queued events after edits or rejoining.
    static thread_local int next = 0x2000;
    if (++next >= 0xa000)
        next = 0x2000;
    return RegisterHotKey(nullptr, next, nativeModifiers(keys) | MOD_NOREPEAT, nativeKey(keys)) ? next : 0;
}

void drop(int& id) {
    if (id)
        UnregisterHotKey(nullptr, id);
    id = 0;
}
} // namespace

GlobalShortcuts::GlobalShortcuts(RoomProfile& profile) : profile_(profile), held_(stillDown) {
    for (int i = 0; i < Count; ++i) {
        auto keys = QKeyCombination::fromCombined(profile_.shortcut(names[i]));
        if (nativeKey(keys))
            entries_[i].keys = keys;
    }
    release_.setInterval(16);
    QObject::connect(&release_, &QTimer::timeout, &release_, [this] {
        if (!held_(entries_[Talk].keys))
            releaseTalk();
    });
    QCoreApplication::instance()->installNativeEventFilter(this);
}

GlobalShortcuts::~GlobalShortcuts() {
    setActive(false);
    QCoreApplication::instance()->removeNativeEventFilter(this);
}

QString GlobalShortcuts::title(Action action) {
    static constexpr std::array titles{"Toggle microphone", "Push to talk", "Mute stream audio", "Picture-in-picture",
                                       "Share or stop sharing"};
    return titles[action];
}

QString GlobalShortcuts::binding(Action action) const {
    const auto keys = entries_[action].keys;
    if (!nativeKey(keys))
        return {};
    return QKeySequence(keys).toString(QKeySequence::NativeText).replace("+", " + ");
}

QString GlobalShortcuts::unavailable() const {
    if (!active_ || recording_)
        return {};
    QStringList blocked;
    for (int i = 0; i < Count; ++i)
        if (nativeKey(entries_[i].keys) && !entries_[i].registration)
            blocked << binding(Action(i));
    return blocked.isEmpty() ? QString{} : "Shortcut unavailable · " + blocked.join(", ");
}

void GlobalShortcuts::setActive(bool active) {
    if (active_ == active)
        return;
    active_ = active;
    refresh();
}

void GlobalShortcuts::setRecording(bool recording) {
    if (recording_ == recording)
        return;
    recording_ = recording;
    refresh();
}

void GlobalShortcuts::refresh() {
    releaseTalk();
    for (auto& entry : entries_) {
        drop(entry.registration);
        if (active_ && !recording_ && nativeKey(entry.keys))
            entry.registration = reserve(entry.keys);
    }
}

QString GlobalShortcuts::assign(Action action, QKeyCombination keys) {
    if (!nativeKey(keys))
        return "Use Ctrl or Alt with a letter or number, or F1–F11. Avoid reserved shortcuts.";
    for (int i = 0; i < Count; ++i)
        if (action != i && entries_[i].keys == keys)
            return "Already used by " + title(Action(i)) + ".";
    auto& entry = entries_[action];
    if (entry.keys == keys && entry.registration)
        return {};
    int candidate = reserve(keys);
    if (!candidate)
        return "Windows or another app is using that shortcut.";
    if (!profile_.saveShortcut(names[action], keys.toCombined())) {
        drop(candidate);
        return "Could not save shortcut.";
    }
    if (action == Talk)
        releaseTalk();
    drop(entry.registration);
    if (!active_ || recording_)
        drop(candidate);
    entry = {keys, candidate};
    return {};
}

QString GlobalShortcuts::clear(Action action) {
    if (!profile_.saveShortcut(names[action], 0))
        return "Could not clear shortcut.";
    if (action == Talk)
        releaseTalk();
    drop(entries_[action].registration);
    entries_[action] = {};
    return {};
}

void GlobalShortcuts::releaseTalk() {
    if (!release_.isActive())
        return;
    release_.stop();
    if (triggered)
        triggered(Talk, false);
}

bool GlobalShortcuts::nativeEventFilter(const QByteArray&, void* message, qintptr*) {
    const auto* msg = static_cast<MSG*>(message);
    if (msg->message != WM_HOTKEY || msg->hwnd || !active_ || recording_)
        return false;
    for (int i = 0; i < Count; ++i) {
        const auto& entry = entries_[i];
        if (!entry.registration || msg->wParam != WPARAM(entry.registration) ||
            HIWORD(msg->lParam) != nativeKey(entry.keys) || LOWORD(msg->lParam) != nativeModifiers(entry.keys))
            continue;
        if (i == Talk) {
            if (release_.isActive() || !held_(entry.keys))
                return true;
            release_.start();
        }
        if (triggered)
            triggered(Action(i), true);
        return true;
    }
    return false;
}

#pragma once
#include <QAbstractNativeEventFilter>
#include <QTimer>
#include <QKeyCombination>
#include <array>
#include <functional>

class RoomProfile;

// Only explicit room bindings are registered. The emergency revoke and PiP
// escape shortcuts belong to their respective windows and remain independent.
class GlobalShortcuts final : public QObject, public QAbstractNativeEventFilter {
  public:
    enum Action { Microphone, Talk, Playback, Player, Share, Count };
    explicit GlobalShortcuts(RoomProfile&);
    ~GlobalShortcuts() override;
    static QString title(Action);
    QString binding(Action) const;
    QString unavailable() const;
    QString assign(Action, QKeyCombination);
    QString clear(Action);
    void setActive(bool);
    void setRecording(bool);
    std::function<void(Action, bool pressed)> triggered;
    bool nativeEventFilter(const QByteArray&, void*, qintptr*) override;

  private:
    friend struct ShortcutChecks;
    void refresh();
    void releaseTalk();
    RoomProfile& profile_;
    struct Entry {
        QKeyCombination keys;
        int registration = 0;
    };
    std::array<Entry, Count> entries_{};
    QTimer release_;
    std::function<bool(QKeyCombination)> held_;
    bool active_ = false;
    bool recording_ = false;
};

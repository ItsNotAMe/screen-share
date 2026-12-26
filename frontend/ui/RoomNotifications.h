#pragma once
#include <QSet>
#include <QString>
#include <chrono>
#include <functional>

// The room roster and the publisher's audience are separate subscriptions.
// Track identities even while muted so enabling sounds never replays history.
class RoomNotifications {
public:
    enum class Event { Joined, Left, Watching, Control };
    using Clock = std::chrono::steady_clock;
    std::function<bool()> enabled;
    std::function<void(Event)> play;

    void roster(QSet<QString> members, bool baseline, Clock::time_point now = Clock::now()) {
        if (!baseline) {
            if (added(members, members_)) notify(Event::Joined, now);
            else if (added(members_, members)) notify(Event::Left, now);
        }
        members_ = std::move(members);
    }
    void audience(QSet<QString> viewers, Clock::time_point now = Clock::now()) {
        if (added(viewers, viewers_)) notify(Event::Watching, now);
        viewers_ = std::move(viewers);
    }
    void request(const QString& peer, int control, Clock::time_point now = Clock::now()) {
        if (peer == peer_ && control == control_) return;
        peer_ = peer;
        control_ = control;
        if (!peer.isEmpty()) notify(Event::Control, now);
    }
private:
    static bool added(const QSet<QString>& current, const QSet<QString>& previous) {
        for (const auto& id : current) if (!previous.contains(id)) return true;
        return false;
    }
    void notify(Event event, Clock::time_point now) {
        // Collapse bursts such as joining and auto-watching a single share.
        // A control request can interrupt a less important sound.
        if (now < next_ && (event != Event::Control || last_ == Event::Control)) return;
        if (!enabled || !enabled() || !play) return;
        last_ = event;
        next_ = now + std::chrono::milliseconds(700);
        play(event);
    }
    QSet<QString> members_, viewers_;
    QString peer_;
    int control_ = 0;
    Event last_ = Event::Joined;
    Clock::time_point next_{};
};

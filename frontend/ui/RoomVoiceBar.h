#pragma once
#include "media/webrtc/VoiceSession.h"
#include "media/audio/RoomEchoReference.h"
#include "room/qt/SharedRoomConnection.h"
#include <QWidget>
#include <QTimer>
#include <QHash>
#include <QDeadlineTimer>
#include <QSet>
#include <QMap>
class QPushButton;
class QCheckBox;
class QVBoxLayout;
class RoomInputMenu;

class RoomVoiceBar final : public QWidget {
    using Connection = screenshare::room::qt::SharedRoomConnection;
    using Session = screenshare::media::VoiceSession;

public:
    RoomVoiceBar(Connection&, bool loopback, bool visible);
    void setLoopbackAudio(screenshare::media::PcmEndpointFactories devices) {
        if (loopbackDevices_ && !requested_) loopbackDevices_ = std::move(devices);
    }
    void setPreference(bool show);
    void setInputDevice(const QByteArray& key);
    void setOutputDevice(const std::wstring& id);
    void toggleMic();
    void holdToTalk(bool pressed);
    void setCompact(bool compact);
    void sync(const Connection::Roster&, const QHash<QString, QString>& names);
    void disconnectVoice();
    bool active() const { return requested_; }
    void setTesting(bool active, bool restore);
    void setNoiseSuppression(screenshare::media::NoiseSuppression);
    const auto& echoReference() const { return echo_; }
    QString indicator(qint64 seat) const;
    std::function<void()> indicatorsChanged;
    std::function<bool()> canJoin;

private:
    void leave();
    void render();
    void microphone(bool);
    void applyVolumes();
    void poll();
    void updateMixer(const QHash<qint64, QString>& members);
    bool eventFilter(QObject*, QEvent*) override;
    Connection& connection_;
    std::optional<screenshare::media::PcmEndpointFactories> loopbackDevices_;
    screenshare::media::PcmEndpointFactories devices_;
    bool visible_, supported_ = false, requested_ = false, microphone_ = false;
    qint64 self_ = 0;
    bool compact_ = false;
    bool shortcutHeld_ = false;
    bool testing_ = false, resumeMic_ = false;
    screenshare::media::NoiseSuppression suppression_ = screenshare::media::NoiseSuppression::Low;
    qint64 retiring_ = 0;
    QMap<qint64, QString> names_;
    QHash<QString, int> volumeByMember_;
    QSet<qint64> retrySupported_;
    QHash<qint64, QDeadlineTimer> retrying_;
    Session::Volumes volumes_;
    Session::Status status_;
    std::unique_ptr<Session> session_;
    std::shared_ptr<screenshare::media::RoomEchoReference> echo_ = std::make_shared<screenshare::media::RoomEchoReference>();
    QTimer poll_, deadline_;
    QPushButton *join_, *levels_, *mic_, *leave_;
    RoomInputMenu* menu_;
    QCheckBox* push_;
    QVBoxLayout* list_;
};

#pragma once
#include "RoomAdmission.h"
#include "api/RoomSession.h"
#include <QElapsedTimer>
#include <QWebSocket>

namespace screenshare::room::qt {
class SharedRoomConnection final : public QObject {
public:
    struct Member { QString id, name, stream; bool connected = false, live = false; int viewers = -1; qint64 previewSeat=0,previewPublication=0,voice=0; bool voiceRetry=false; };
    struct Roster { QString name, moderator; QList<Member> members; bool publicRoom = true; int limit = 0; qint64 policyRevision = 0; int voiceLimit=0; };
    explicit SharedRoomConnection(bool loopback, QObject* parent = nullptr);
    void Start(RoomAdmission::Request);
    void Leave();
    void RemovedByHost();
    void Remove(const QString& peer);
    void Rename(const QString&);
    void JoinVoice(bool);
    void SendVoice(qint64 from, qint64 to, const QString& sdp, qint64 round);
    void RetryVoice(qint64 from, qint64 to, qint64 round);
    std::function<void(qint64,qint64,const QString&,qint64)> voiceReceived;
    std::function<void(qint64,qint64,qint64)> voiceRestart;
    std::function<void()> voiceFull;
    void SendPreview(const QString& stream,int width,int height,const QByteArray& rgb,const QList<qint64>& seats);
    std::function<void(const QString&,const QString&,int,int,const QByteArray&)> previewReceived;
    void SetPolicy(const QString&, bool publicRoom, int limit, qint64 revision);
    bool Ready() const { return ready_; }
    QString self() const { return membership_.selfPeerId; }
    QString room() const { return membership_.roomId; }
    v2::RoomOptions::SharedStream Select(const QString& publisher);
    std::function<void(const Roster&)> changed;
    std::function<void()> reconnecting;
    std::function<void()> policyConflict;
    std::function<void(RoomAdmission::Error, const QString&)> ended;
private:
    void Open();
    void Lost();
    void Finish(RoomAdmission::Error, const QString&);
    void Receive(const QString&);
    RoomAdmission admission_;
    std::future<RoomAdmission::Result> result_;
    RoomSocket::Config membership_;
    QWebSocket* socket_ = nullptr;
    QTimer poll_, retry_, deadline_, heartbeat_;
    QElapsedTimer outage_;
    int attempts_ = 0;
    uint64_t selection_ = 0;
    bool entered_ = false, ready_ = false, finished_ = false;
};
}

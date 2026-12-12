#include "SharedRoomConnection.h"
#include "media/webrtc/VoiceSession.h"
#include "room/protocol/RoomProtocol.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>

namespace screenshare::room::qt {
using Error = RoomAdmission::Error;
using namespace std::chrono_literals;
SharedRoomConnection::SharedRoomConnection(bool loopback, QObject* parent) : QObject(parent), admission_(loopback) {
    retry_.setSingleShot(true); deadline_.setSingleShot(true); heartbeat_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, [this]{ Open(); });
    connect(&deadline_, &QTimer::timeout, this, [this]{ Lost(); });
    connect(&heartbeat_, &QTimer::timeout, this, [this]{
        if (!socket_ || socket_->sendTextMessage("v2:ping") <= 0) { Lost(); return; }
        deadline_.start(10000);
    });
    connect(&poll_, &QTimer::timeout, this, [this] {
        if (result_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
        poll_.stop();
        auto result = result_.get();
        if (!result.membership) { Finish(result.error, {}); return; }
        membership_ = std::move(*result.membership);
        outage_.start(); Open();
    });
}
void SharedRoomConnection::Start(RoomAdmission::Request request) {
    request.shared = true;
    result_ = admission_.Start(std::move(request)); poll_.start(25);
}
void SharedRoomConnection::Open() {
    if (finished_) return;
    // The shared service reserves an entered membership for 90s. Its roster
    // socket can reconnect independently while healthy media keeps flowing.
    const auto window = entered_ ? 90s : 35s;
    if (outage_.isValid() && std::chrono::milliseconds(outage_.elapsed()) >= window) {
        Finish(Error::Unconfirmed, "Lost the connection to the room."); return;
    }
    auto* ws = new QWebSocket(QString{}, QWebSocketProtocol::VersionLatest, this);
    socket_ = ws;
    ws->setMaxAllowedIncomingFrameSize(32768); ws->setMaxAllowedIncomingMessageSize(32768);
    connect(ws, &QWebSocket::textMessageReceived, this, [this,ws](const QString& text){ if (ws == socket_) Receive(text); });
    connect(ws, &QWebSocket::binaryMessageReceived, this, [this]{ Finish(Error::Rejected, "Invalid room response."); });
    connect(ws, &QWebSocket::disconnected, this, [this,ws]{ if (ws == socket_) Lost(); });
    connect(ws, &QWebSocket::errorOccurred, this, [this,ws](auto){ if (ws == socket_) Lost(); });
    auto url = membership_.origin; url.setPath("/v3/rooms/" + room() + "/events");
    QNetworkRequest request(url); request.setRawHeader("Authorization", "Bearer " + membership_.token);
    request.setRawHeader("X-ScreenShare-Previews","1");
    deadline_.start(10000); ws->open(request);
}
void SharedRoomConnection::Lost() {
    if (finished_) return;
    const bool wasReady = ready_;
    ready_ = false; deadline_.stop(); heartbeat_.stop();
    if (socket_) { auto* old = socket_; socket_ = nullptr; old->disconnect(this); old->abort(); old->deleteLater(); }
    if (!outage_.isValid()) outage_.start();
    if (wasReady && reconnecting) reconnecting();
    retry_.start(std::min(4000, 250 << std::min(attempts_++, 4)));
}
void SharedRoomConnection::Finish(Error error, const QString& notice) {
    if (finished_) return;
    finished_ = true; ready_ = false;
    poll_.stop(); retry_.stop(); heartbeat_.stop(); deadline_.stop(); admission_.Cancel();
    if (socket_) { socket_->disconnect(this); socket_->close(); }
    membership_.token.clear();
    if (ended) ended(error, notice);
}
void SharedRoomConnection::Leave() {
    if (ready_ && socket_) socket_->sendTextMessage(QStringLiteral("{\"type\":\"leave\"}"));
    Finish(Error::Cancelled, {});
}
void SharedRoomConnection::RemovedByHost() {
    Finish(Error::Closed, "You were removed from the room.");
}
void SharedRoomConnection::Remove(const QString& peer) {
    if (ready_ && peer != self())
        socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"type","remove"},{"peer",peer}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::Rename(const QString& name) {
    if (ready_) socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"type","rename"},{"name",name}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::JoinVoice(bool join) {
    if (ready_) socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
        {"type","voice"},{"join",join},{"retry",true}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::SendVoice(qint64 from, qint64 to, const QString& sdp, qint64 round) {
    if (ready_) socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
        {"type","voice.sdp"},{"from",from},{"to",to},{"sdp",sdp},{"round",round}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::RetryVoice(qint64 from, qint64 to, qint64 round) {
    if (ready_) socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
        {"type","voice.retry"},{"from",from},{"to",to},{"round",round}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::SendPreview(const QString& stream,int width,int height,const QByteArray& rgb,const QList<qint64>& seats) {
    if(!ready_ || seats.isEmpty())return;
    QJsonArray to;for(auto seat:seats)to.append(seat);
    socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"type","preview"},{"stream",stream},
        {"width",width},{"height",height},{"rgb",QString::fromLatin1(rgb.toBase64())},{"seats",to}}).toJson(QJsonDocument::Compact)));
}
void SharedRoomConnection::SetPolicy(const QString& name, bool publicRoom, int limit, qint64 revision) {
    if (ready_) socket_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"type","settings"},{"name",name},
        {"public",publicRoom},{"limit",limit},{"revision",revision}}).toJson(QJsonDocument::Compact)));
}
v2::RoomOptions::SharedStream SharedRoomConnection::Select(const QString& publisher) {
    return {room().toStdString(), self().toStdString(), publisher.toStdString(), membership_.token.toStdString(), ++selection_};
}
void SharedRoomConnection::Receive(const QString& text) {
    if (text == "v2:pong" && ready_) { deadline_.stop(); heartbeat_.start(15000); return; }
    const auto obj = QJsonDocument::fromJson(text.toUtf8()).object();
    auto invalid = [this]{ Finish(Error::Rejected, "Invalid room response."); };
    if (obj["v"] != 3) { invalid(); return; }
    if (ready_ && obj["type"]=="voice.full") { if (voiceFull) voiceFull(); return; }
    if (ready_ && obj["type"]=="voice.sdp") {
        if (voiceReceived) voiceReceived(obj["from"].toInteger(),obj["to"].toInteger(),obj["sdp"].toString(),obj["round"].toInteger());
        return;
    }
    if (ready_ && obj["type"]=="voice.retry") {
        if (voiceRestart) voiceRestart(obj["from"].toInteger(),obj["to"].toInteger(),obj["round"].toInteger());
        return;
    }
    if(obj["type"]=="preview" && ready_){
        const int w=obj["width"].toInt(-1),h=obj["height"].toInt(-1);
        const auto encoded=obj["rgb"].toString().toLatin1();
        if(w<0 || h<0 || w>96 || h>64 || (!w)!=(!h) || encoded.size()!=4*w*h)return;
        const auto pixels=QByteArray::fromBase64(encoded,QByteArray::AbortOnBase64DecodingErrors);
        if(pixels.size()==3*w*h && previewReceived)previewReceived(obj["peer"].toString(),obj["stream"].toString(),w,h,pixels);
        return;
    }
    if (obj["type"] == "settings.conflict" && ready_) { if (policyConflict) policyConflict(); return; }
    if (obj["type"] == "closed") {
        if (obj["reason"] == "kicked") RemovedByHost();
        else Finish(Error::Closed, "The room has closed.");
        return;
    }
    Roster roster{obj["name"].toString(), obj["moderator"].toString()};
    roster.voiceLimit = obj["voiceLimit"].toInt();
    roster.limit = obj["limit"].toInt(); roster.publicRoom = obj["public"].toBool();
    roster.policyRevision = obj["policyRevision"].toInteger();
    const auto members = obj["members"].toArray();
    if (obj["type"] != "room" || obj["roomId"] != room() || obj["self"] != self() ||
        roster.limit < 2 || roster.limit > 64 || !obj["public"].isBool() || roster.policyRevision < 1 ||
        roster.name.isEmpty() || wire::NormalizeRoomName(roster.name) != roster.name || members.isEmpty() || members.size() > 64) { invalid(); return; }
    static const QRegularExpression idPattern("\\A[A-Za-z0-9_-]{22}\\z"), streamPattern("\\A[a-f0-9]{32}\\z");
    QSet<QString> ids;
    QSet<qint64> voices;
    for (const auto& value : members) {
        const auto m = value.toObject();
        Member member{m["id"].toString(), m["name"].toString(), m["stream"].toString(), m["connected"].toBool(), m["live"].toBool()};
        member.previewSeat=m["previewSeat"].toInteger();member.previewPublication=m["previewPublication"].toInteger();
        if (member.connected && roster.voiceLimit == media::VoiceCapacity) {
            member.voice = m["voice"].toInteger();
            member.voiceRetry = member.voice && m["voiceRetry"].toBool();
            if (member.voice < 0 || voices.contains(member.voice)) { invalid(); return; }
            if (member.voice) voices.insert(member.voice);
            if (voices.size() > roster.voiceLimit) { invalid(); return; }
        }
        // Older shared-room services omit counts. Unknown is distinct from an empty audience.
        if(m.contains("viewers")) {
            member.viewers=m["viewers"].toInt(-1);
            if(member.viewers<0 || member.viewers>=members.size() || (member.stream.isEmpty() && member.viewers)) { invalid(); return; }
        }
        if (!idPattern.match(member.id).hasMatch() || ids.contains(member.id) || member.name.isEmpty() ||
            wire::NormalizeNickname(member.name) != member.name || !m["connected"].isBool() || !m["live"].isBool() || !m["stream"].isString() ||
            (member.stream.isEmpty() ? member.live : !streamPattern.match(member.stream).hasMatch())) { invalid(); return; }
        ids.insert(member.id); roster.members.push_back(member);
    }
    if (!ids.contains(self()) || !ids.contains(roster.moderator)) { invalid(); return; }
    if (!ready_) { entered_ = ready_ = true; attempts_ = 0; outage_.invalidate(); deadline_.stop(); heartbeat_.start(15000); }
    if (changed) changed(roster);
}
}

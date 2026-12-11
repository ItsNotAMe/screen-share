#include "api/RoomSession.h"
#include "RoomMediaSession.h"
#include "RoomSessionCoordinator.h"
#include "RoomSignalCodec.h"
#include "rtc_base/thread.h"
#include "api/units/time_delta.h"
#include <mutex>
#include <algorithm>
#include <deque>
#include <QJsonDocument>
#include <QJsonArray>
#include "room/protocol/RoomProtocol.h"

namespace screenshare::v2 {
using namespace room::qt;
using namespace std::chrono_literals;
struct RoomSession::Impl {
    RoomNetwork network;
    media::SignalingExecutor executor;
    struct State : std::enable_shared_from_this<State> {
        Impl& owner;
        RoomRuntimeFactory factory;
        mutable std::mutex mutex;
        RoomStatus status;
        media::DiagnosticHistory events;
        std::shared_ptr<input::Port> inputPort;
        bool started = false, stopQueued = false, scheduled = false, stopping = false;
        bool settingsQueued = false;
        bool sourceQueued = false;
        std::shared_ptr<std::promise<media::CaptureUpdateResult>> sourceReply;
        std::future<media::CaptureUpdateResult> sourceUpdate;
        bool audioQueued = false;
        std::shared_ptr<std::promise<media::AudioUpdateResult>> audioReply;
        std::future<media::AudioUpdateResult> audioUpdate;
        bool playbackQueued = false;
        std::shared_ptr<std::promise<media::AudioUpdateResult>> playbackReply;
        std::future<media::AudioUpdateResult> playbackUpdate;
        bool mutationQueued = false;
        uint64_t mutationSequence = 0;
        QString mutationId;
        std::shared_ptr<std::promise<RoomUpdateResult>> mutationReply;
        std::chrono::steady_clock::time_point mutationDeadline;
        std::chrono::steady_clock::time_point nextStatusSnapshot{};
        std::promise<void> stoppedPromise;
        std::shared_future<void> stopped = stoppedPromise.get_future().share();
        std::shared_ptr<std::promise<RoomResult>> startReply;
        std::future<RoomAdmission::Result> admission;
        std::future<bool> opening;
        std::shared_future<void> networkStopped, mediaStopped;
        std::unique_ptr<RoomSessionCoordinator> coordinator;
        std::unique_ptr<RoomMediaSession> session;
        std::unique_ptr<RoomRuntime> runtime;
        RoomSocket::Config membership;
        bool connected = false, terminal = false, admittedSnapshot = false, leaving = false, leaveDone = false;
        std::chrono::steady_clock::time_point leaveDeadline;
        std::optional<std::chrono::steady_clock::time_point> recoveryDeadline;
        std::deque<std::chrono::steady_clock::time_point> outageStarts;
        RoomError terminalError = RoomError::Transport;
        State(Impl& o, RoomRuntimeFactory f) : owner(o), factory(std::move(f)) {}
        void Phase(RoomPhase value, RoomError error = RoomError::None) {
            events.Event("room-phase", int(value), int(error));
            std::lock_guard lock(mutex); status.phase = value; status.error = error;
            status.sessionEvents = events.Read();
        }
        void Reply(RoomError error, bool unconfirmed = false) {
            if (startReply) { startReply->set_value({error, unconfirmed}); startReply.reset(); }
        }
        void FinishMutation(RoomUpdateResult result) {
            if (!mutationReply) return;
            auto reply = std::move(mutationReply); mutationId.clear();
            { std::lock_guard lock(mutex); mutationQueued = false; }
            reply->set_value(result);
        }
        void BeginStop(RoomError error = RoomError::None) {
            if (stopping) return;
            stopping = true;
            if(runtime)if(auto port=runtime->Input())port->EndHostInput();
            if (playbackReply) {
                playbackReply->set_value({media::AudioUpdateError::Cancelled}); playbackReply.reset();
                std::lock_guard lock(mutex); playbackQueued = false;
            }
            if (audioReply) {
                audioReply->set_value({media::AudioUpdateError::Cancelled}); audioReply.reset();
                std::lock_guard lock(mutex); audioQueued = false;
            }
            if (sourceReply) {
                sourceReply->set_value({media::CaptureUpdateError::Cancelled}); sourceReply.reset();
                std::lock_guard lock(mutex); sourceQueued = false;
            }
            FinishMutation({RoomUpdateError::Unconfirmed});
            Phase(error == RoomError::None ? RoomPhase::Stopping : RoomPhase::Failed, error);
            Reply(error == RoomError::None ? RoomError::Cancelled : error, admission.valid());
            if (session) session->Stop();
            if (runtime) {
                try { const auto finalStream = runtime->StreamSettings(); std::lock_guard lock(mutex); status.stream = finalStream; }
                catch (...) { events.Event("final-snapshot-failed"); }
            }
            try { if (runtime) mediaStopped = runtime->BeginStop(); }
            catch (...) { Phase(RoomPhase::Failed, RoomError::Media); }
            // A local media failure ends membership too. Closing only the
            // socket leaves a ghost viewer/full room or reconnecting host until
            // the service lease expires. Retain leases for transport recovery.
            if (admittedSnapshot && ((error == RoomError::None && !terminal) || error == RoomError::Media)) {
                leaving = coordinator->Send(1, QJsonDocument(QJsonObject{{"v", 2}, {"type", "peer.leave"},
                    {"roomId", membership.roomId}, {"requestId", "session_leave"}, {"payload", QJsonObject{}}}).toJson(QJsonDocument::Compact));
                leaveDeadline = std::chrono::steady_clock::now() + 1s;
            }
            if (!leaving) networkStopped = coordinator ? coordinator->Stop() : owner.network.StopAll();
            Schedule();
        }
        void Schedule() {
            if (scheduled) return;
            scheduled = true;
            webrtc::Thread::Current()->PostDelayedTask([weak = weak_from_this()] {
                if (auto state = weak.lock()) {
                    state->scheduled = false;
                    try { state->Tick(); }
                    catch (...) { state->BeginStop(RoomError::Media); }
                }
            }, webrtc::TimeDelta::Millis(5));
        }
        void Advance() {
            if (!runtime || stopping) return;
            try {
                runtime->Advance();
                for (const auto& peer : runtime->FailedPeers()) session->FailPeer(peer);
                session->Advance();
            } catch (...) { events.Event("runtime-advance-failed"); terminal = true; terminalError = RoomError::Media; Schedule(); return; }
            const auto current = session->status();
            const auto now = std::chrono::steady_clock::now();
            // Media/control retirement still advances every tick. Building all
            // peer diagnostics belongs at display cadence, not frame cadence.
            if (now >= nextStatusSnapshot) {
                auto stream = runtime->StreamSettings();
                auto capture = runtime->CaptureSelection();
                auto audio = runtime->AudioSelection();
                auto playback = runtime->Playback();
                auto input = runtime->Input();
                std::lock_guard lock(mutex);
                status.stream = std::move(stream); status.capture = std::move(capture);
                status.audio = std::move(audio); status.playback = std::move(playback);
                status.sessionEvents = events.Read(); inputPort = std::move(input);
                nextStatusSnapshot = now + 100ms;
            }
            {
                std::lock_guard lock(mutex);
                status.activePeers = current.activePeers; status.failedPeers = current.failedPeers;
                status.pendingPeers = current.pendingPeers; status.generation = current.generation;
            }
            if (current.state == RoomMediaSession::State::Failed) { terminal = true; terminalError = RoomError::Media; Schedule(); }
        }
        void Event(const RoomSocket::Event& event) {
            if (event.kind != RoomSocket::EventKind::Signal && event.kind != RoomSocket::EventKind::Result)
                events.Event("room-socket", int(event.kind), int(event.error));
            if (stopping) {
                if (event.kind == RoomSocket::EventKind::Closed || event.kind == RoomSocket::EventKind::Error ||
                    (event.kind == RoomSocket::EventKind::Result && event.value["requestId"] == "session_leave")) leaveDone = true;
                return;
            }
            session->OnEvent(event);
            if (event.kind == RoomSocket::EventKind::Snapshot) {
                const auto payload = event.value;
                const auto policy = payload["policy"].toObject();
                std::lock_guard lock(mutex);
                status.revision = event.revision.value_or(0);
                status.hostReconnecting = payload["status"] == "reconnecting";
                status.policy = {policy["name"].toString().toStdString(), policy["visibility"] == "public", policy["viewerLimit"].toInt()};
                status.members.clear();
                for (const auto& item : payload["members"].toArray()) {
                    const auto member = item.toObject();
                    status.members.push_back({member["peerId"].toString().toStdString(), member["nickname"].toString().toStdString(), member["role"] == "host"});
                }
            }
            if (event.kind == RoomSocket::EventKind::Result && mutationReply && event.value["requestId"].toString() == mutationId) {
                const auto payload = event.value["payload"].toObject();
                RoomUpdateResult result;
                if (payload["status"] == "conflict") {
                    result.error = RoomUpdateError::Conflict;
                    result.currentRevision = uint64_t(payload["currentRevision"].toDouble());
                } else if (payload["status"] != "ok")
                    result.error = payload["code"] == "forbidden" ? RoomUpdateError::Forbidden :
                        payload["code"] == "not_found" ? RoomUpdateError::NotFound : RoomUpdateError::Rejected;
                FinishMutation(result);
            }
            if (event.kind == RoomSocket::EventKind::Reconnecting || event.kind == RoomSocket::EventKind::Error || event.kind == RoomSocket::EventKind::Closed)
                FinishMutation({RoomUpdateError::Unconfirmed});
            if (event.kind == RoomSocket::EventKind::Snapshot) { admittedSnapshot = true; connected = true; recoveryDeadline.reset(); Phase(RoomPhase::Active); if (startReply) Schedule(); }
            if (event.kind == RoomSocket::EventKind::Error) {
                if (event.error == RoomSocket::Error::Transport || event.error == RoomSocket::Error::Timeout) {
                    // The next authoritative snapshot ends the outage. Until
                    // then, failed retries share its deadline and limit slot.
                    if (!recoveryDeadline) {
                        const auto now = std::chrono::steady_clock::now();
                        recoveryDeadline = now + 35s;
                        while (!outageStarts.empty() && now - outageStarts.front() >= 1min) outageStarts.pop_front();
                        outageStarts.push_back(now);
                        if (outageStarts.size() > 3) terminal = true;
                    }
                    Phase(RoomPhase::Reconnecting);
                    Schedule();
                }
                else { terminal = true; Schedule(); }
            }
            if (event.kind == RoomSocket::EventKind::Closed) {
                const auto value = event.value["payload"].toObject()["reason"].toString();
                std::optional<RoomCloseReason> reason;
                if (value == "host_left") reason = RoomCloseReason::HostLeft;
                else if (value == "host_expired") reason = RoomCloseReason::HostExpired;
                else if (value == "kicked") reason = RoomCloseReason::RemovedByHost;
                else if (value == "server_shutdown") reason = RoomCloseReason::ServerShutdown;
                {
                    std::lock_guard lock(mutex);
                    status.closeReason = reason;
                    status.removedByHost = reason == RoomCloseReason::RemovedByHost;
                }
                terminal = true; terminalError = RoomError::None; Schedule();
            }
        }
        void Tick() {
            if (playbackReply && playbackUpdate.valid() && playbackUpdate.wait_for(0ms) == std::future_status::ready) {
                auto result = playbackUpdate.get();
                { std::lock_guard lock(mutex); playbackQueued = false; status.playback = runtime->Playback(); }
                playbackReply->set_value(result); playbackReply.reset();
            }
            if (audioReply && audioUpdate.valid() && audioUpdate.wait_for(0ms) == std::future_status::ready) {
                auto result = audioUpdate.get();
                { std::lock_guard lock(mutex); audioQueued = false; status.audio = runtime->AudioSelection(); }
                audioReply->set_value(result); audioReply.reset();
            }
            if (sourceReply && sourceUpdate.valid() && sourceUpdate.wait_for(0ms) == std::future_status::ready) {
                auto result = sourceUpdate.get();
                { std::lock_guard lock(mutex); sourceQueued = false; status.capture = runtime->CaptureSelection(); }
                sourceReply->set_value(result); sourceReply.reset();
            }
            if (mutationReply && std::chrono::steady_clock::now() >= mutationDeadline) FinishMutation({RoomUpdateError::Unconfirmed});
            if (stopping) {
                // Runtime keeps advancing retirement while transport is stopped.
                try { if (runtime) runtime->Advance(); } catch (...) { Phase(RoomPhase::Failed, RoomError::Media); }
                if (leaving && !networkStopped.valid()) {
                    if (!leaveDone && std::chrono::steady_clock::now() < leaveDeadline) { Schedule(); return; }
                    networkStopped = coordinator->Stop();
                }
                if (networkStopped.valid() && networkStopped.wait_for(0ms) != std::future_status::ready) { Schedule(); return; }
                if (mediaStopped.valid() && mediaStopped.wait_for(0ms) != std::future_status::ready) { Schedule(); return; }
                try {
                    if (networkStopped.valid()) networkStopped.get();
                    if (mediaStopped.valid()) mediaStopped.get();
                } catch (...) { Phase(RoomPhase::Failed, RoomError::Media); }
                session.reset(); runtime.reset(); coordinator.reset(); membership = {};
                { std::lock_guard lock(mutex); if (status.error == RoomError::None) status.phase = RoomPhase::Stopped;
                  status.activePeers = status.failedPeers = status.pendingPeers = 0;
                  status.stream.peers.clear(); }
                stoppedPromise.set_value(); return;
            }
            if (terminal) { BeginStop(terminalError); return; }
            if ((coordinator && coordinator->failed()) || (recoveryDeadline && std::chrono::steady_clock::now() >= *recoveryDeadline)) {
                BeginStop(RoomError::Transport); return;
            }
            if (admission.valid() && admission.wait_for(0ms) == std::future_status::ready) {
                auto result = admission.get();
                events.Event("room-admission", int(result.error), result.outcomeUnconfirmed);
                if (result.error != RoomAdmission::Error::None || !result.membership) {
                    auto error = RoomError::Admission;
                    switch (result.error) {
                    case RoomAdmission::Error::Forbidden: error = RoomError::AdmissionDenied; break;
                    case RoomAdmission::Error::NotFound: error = RoomError::RoomNotFound; break;
                    case RoomAdmission::Error::Full: error = RoomError::RoomFull; break;
                    case RoomAdmission::Error::Closed: error = RoomError::RoomClosed; break;
                    case RoomAdmission::Error::RateLimited: error = RoomError::RateLimited; break;
                    case RoomAdmission::Error::Unconfirmed: error = RoomError::AdmissionUnconfirmed; break;
                    default: break;
                    }
                    Reply(error, result.outcomeUnconfirmed); BeginStop(error); return;
                }
                membership = std::move(*result.membership);
                RoomIdentity identity{membership.expectedRole == "host", membership.roomId.toStdString(), membership.selfPeerId.toStdString()};
                { std::lock_guard lock(mutex); status.roomId = identity.roomId; status.peerId = identity.peerId; }
                events.Event("runtime-create");
                runtime = factory(identity, [weak = weak_from_this()](const auto& target, auto signal) {
                    auto state = weak.lock();
                    const bool sent = state && !state->stopping && state->coordinator->Send(1,
                        EncodeRoomSignal(signal, state->membership.roomId, QString::fromStdString(target)));
                    if (state && !sent) state->events.Event("room-signal-send-rejected", int(signal.kind));
                    return sent;
                });
                if (!runtime) { BeginStop(RoomError::Media); return; }
                events.Event("runtime-ready");
                session = std::make_unique<RoomMediaSession>(owner.executor, identity.host, identity.peerId,
                    [this](const auto& peer) { const bool added = runtime->Add(peer); if (!added) events.Event("runtime-peer-add-failed"); return added; },
                    [this](const auto& peer) { runtime->Remove(peer); },
                    [this](const auto& peer, auto signal) { return runtime->Receive(peer, std::move(signal)); },
                    [this](const auto& peer) { return runtime->Ready(peer); });
                Phase(RoomPhase::Connecting);
                opening = coordinator->Open(1, membership, [this](const auto& event) { Event(event); });
            }
            if (opening.valid() && opening.wait_for(0ms) == std::future_status::ready && !opening.get()) {
                BeginStop(RoomError::Transport); return;
            }
            if (connected) { Reply(RoomError::None); connected = false; }
            if (admission.valid() || opening.valid() || startReply || recoveryDeadline || mutationReply || sourceReply || audioReply || playbackReply) Schedule();
        }
    };
    std::shared_ptr<State> state;
    Impl(RoomRuntimeFactory factory, bool loopback) : network(loopback) {
        state = std::make_shared<State>(*this, std::move(factory));
        const auto result = executor.Post([this] {
            state->coordinator = std::make_unique<RoomSessionCoordinator>(executor, network, [weak = std::weak_ptr<State>(state)] {
                if (auto value = weak.lock()) value->Advance();
            });
        }).get();
        if (result.error != media::ExecutorError::None) throw std::runtime_error("Session initialization failed");
    }
};
RoomSession::RoomSession(RoomRuntimeFactory factory, bool loopback) {
    if (!factory) throw std::invalid_argument("Media runtime factory is required");
    impl_ = std::make_unique<Impl>(std::move(factory), loopback);
}
RoomSession::~RoomSession() {
    if (impl_->executor.IsCurrent()) std::terminate();
    Stop().wait(); impl_->executor.Stop(); impl_->state.reset();
}
std::future<RoomResult> RoomSession::Start(RoomOptions options) {
    auto reply = std::make_shared<std::promise<RoomResult>>(); auto future = reply->get_future();
    auto state = impl_->state;
    {
        std::lock_guard lock(state->mutex);
        if (state->started || state->stopQueued) { reply->set_value({RoomError::Busy}); return future; }
        state->started = true; state->status.phase = RoomPhase::Admitting;
        state->status.host = options.host;
        // Publication is ordered with concurrent Stop under the same mutex.
        impl_->executor.Post([state, reply, options = std::move(options)] {
            state->startReply = reply;
            try {
            if (options.sharedStream) {
                const auto& route = *options.sharedStream;
                RoomSocket::Config socket;
                socket.origin = QUrl(QString::fromStdString(options.origin));
                if (socket.origin.scheme() != "https" && socket.origin.scheme() != "http") {
                    state->BeginStop(RoomError::Admission); return;
                }
                socket.origin.setScheme(socket.origin.scheme() == "https" ? "wss" : "ws");
                socket.roomId = QString::fromStdString(options.roomId);
                socket.selfPeerId = QString::fromStdString(route.self);
                socket.expectedRole = options.host ? "host" : "viewer";
                socket.sharedRoom = QString::fromStdString(route.room);
                socket.publisher = QString::fromStdString(route.publisher);
                socket.token = QByteArray::fromStdString(route.token);
                socket.selection = route.selection;
                std::promise<RoomAdmission::Result> admitted;
                state->admission = admitted.get_future();
                admitted.set_value({0, RoomAdmission::Error::None, false, std::move(socket)});
                state->Schedule(); return;
            }
            RoomAdmission::Request request;
            request.origin = QUrl(QString::fromStdString(options.origin)); request.create = options.host;
            request.roomId = QString::fromStdString(options.roomId); request.nickname = QString::fromStdString(options.nickname);
            request.name = QString::fromStdString(options.name); request.password = QString::fromStdString(options.password);
            request.visibility = options.publicRoom ? "public" : "unlisted"; request.viewerLimit = options.viewerLimit;
            state->admission = state->owner.network.Admit(std::move(request)); state->Schedule();
            } catch (...) { state->BeginStop(RoomError::Admission); }
        });
    }
    return future;
}
std::future<StreamUpdateResult> RoomSession::UpdateStreamPreferences(media::StreamPreferences preferences) {
    auto reply = std::make_shared<std::promise<StreamUpdateResult>>(); auto future = reply->get_future();
    try { media::ValidateStreamPreferences(preferences); }
    catch (const std::invalid_argument&) { reply->set_value({StreamUpdateError::Invalid}); return future; }
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (state->stopQueued || state->status.phase != RoomPhase::Active) {
        reply->set_value({StreamUpdateError::Unavailable}); return future;
    }
    if (state->settingsQueued) { reply->set_value({StreamUpdateError::Busy}); return future; }
    state->settingsQueued = true;
    // One bounded settings command plus Start/Stop cannot exhaust the executor.
    impl_->executor.Post([state, reply, preferences] {
        StreamUpdateResult result{StreamUpdateError::Unavailable};
        StreamStatus stream;
        try {
            if (!state->stopping && state->runtime) {
                result = state->runtime->UpdateStreamPreferences(preferences);
                stream = state->runtime->StreamSettings();
            }
        } catch (...) { result.error = StreamUpdateError::Rejected; }
        { std::lock_guard lock(state->mutex); state->settingsQueued = false;
          if (result.error == StreamUpdateError::None) state->status.stream = std::move(stream); }
        reply->set_value(result);
    });
    return future;
}
std::future<RoomUpdateResult> RoomSession::UpdateNickname(std::string nickname, uint64_t revision) {
    return SubmitUpdate(std::move(nickname), {}, revision);
}
std::future<media::CaptureUpdateResult> RoomSession::SwitchCaptureSource(media::CaptureSelection selection) {
    try { media::ValidateCaptureSelection(selection); }
    catch (...) { return media::CaptureUpdateReady(media::CaptureUpdateError::Invalid); }
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (state->stopQueued || state->status.phase != RoomPhase::Active) return media::CaptureUpdateReady(media::CaptureUpdateError::Unavailable);
    if (state->sourceQueued) return media::CaptureUpdateReady(media::CaptureUpdateError::Busy);
    state->sourceQueued = true;
    auto reply = std::make_shared<std::promise<media::CaptureUpdateResult>>(); auto future = reply->get_future();
    impl_->executor.Post([state, reply, selection] {
        if (state->stopping || !state->runtime) {
            { std::lock_guard lock(state->mutex); state->sourceQueued = false; }
            reply->set_value({media::CaptureUpdateError::Unavailable}); return;
        }
        state->sourceReply = reply;
        try { state->sourceUpdate = state->runtime->SwitchCaptureSource(selection); }
        catch (...) { state->sourceUpdate = media::CaptureUpdateReady(media::CaptureUpdateError::Failed); }
        if (!state->sourceUpdate.valid()) state->sourceUpdate = media::CaptureUpdateReady(media::CaptureUpdateError::Failed);
        state->Schedule();
    });
    return future;
}
std::future<RoomUpdateResult> RoomSession::UpdateRoomPolicy(RoomPolicy policy, uint64_t revision) {
    return SubmitUpdate({}, std::move(policy), revision);
}
std::future<media::AudioUpdateResult> RoomSession::SwitchAudioSource(media::AudioSelection selection) {
    try { media::ValidateAudioSelection(selection); }
    catch (...) { return media::CaptureUpdateReady(media::AudioUpdateError::Invalid); }
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (state->stopQueued || state->status.phase != RoomPhase::Active) return media::CaptureUpdateReady(media::AudioUpdateError::Unavailable);
    if (state->audioQueued) return media::CaptureUpdateReady(media::AudioUpdateError::Busy);
    state->audioQueued = true;
    auto reply = std::make_shared<std::promise<media::AudioUpdateResult>>(); auto future = reply->get_future();
    impl_->executor.Post([state, reply, selection = std::move(selection)] {
        if (state->stopping || !state->runtime) {
            { std::lock_guard lock(state->mutex); state->audioQueued = false; }
            reply->set_value({media::AudioUpdateError::Unavailable}); return;
        }
        state->audioReply = reply;
        try { state->audioUpdate = state->runtime->SwitchAudioSource(selection); }
        catch (...) { state->audioUpdate = media::CaptureUpdateReady(media::AudioUpdateError::Failed); }
        if (!state->audioUpdate.valid()) state->audioUpdate = media::CaptureUpdateReady(media::AudioUpdateError::Failed);
        state->Schedule();
    });
    return future;
}
std::future<media::AudioUpdateResult> RoomSession::UpdatePlayback(media::PlaybackSelection selection) {
    try { media::ValidatePlaybackSelection(selection); }
    catch (...) { return media::CaptureUpdateReady(media::AudioUpdateError::Invalid); }
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (state->stopQueued || state->status.phase != RoomPhase::Active) return media::CaptureUpdateReady(media::AudioUpdateError::Unavailable);
    if (state->playbackQueued) return media::CaptureUpdateReady(media::AudioUpdateError::Busy);
    state->playbackQueued = true;
    auto reply = std::make_shared<std::promise<media::AudioUpdateResult>>(); auto future = reply->get_future();
    impl_->executor.Post([state, reply, selection = std::move(selection)] {
        if (state->stopping || !state->runtime) {
            { std::lock_guard lock(state->mutex); state->playbackQueued = false; }
            reply->set_value({media::AudioUpdateError::Unavailable}); return;
        }
        state->playbackReply = reply;
        try { state->playbackUpdate = state->runtime->UpdatePlayback(selection); }
        catch (...) { state->playbackUpdate = media::CaptureUpdateReady(media::AudioUpdateError::Failed); }
        if (!state->playbackUpdate.valid()) state->playbackUpdate = media::CaptureUpdateReady(media::AudioUpdateError::Failed);
        state->Schedule();
    });
    return future;
}
std::future<RoomUpdateResult> RoomSession::RemoveViewer(std::string peerId) {
    return SubmitUpdate({}, {}, 0, std::move(peerId));
}
std::future<RoomUpdateResult> RoomSession::SubmitUpdate(std::optional<std::string> nickname, std::optional<RoomPolicy> policy, uint64_t revision,
                                                     std::optional<std::string> removePeer) {
    auto reply = std::make_shared<std::promise<RoomUpdateResult>>(); auto future = reply->get_future();
    // Bound allocations and reject revisions before converting to JSON doubles.
    if (revision > 9007199254740991ULL || (nickname && nickname->size() > 1024) || (policy && policy->name.size() > 1024) ||
        (removePeer && removePeer->size() > 128)) {
        reply->set_value({RoomUpdateError::Invalid}); return future;
    }
    if ((nickname && QString::fromStdString(*nickname).toStdString() != *nickname) ||
        (policy && QString::fromStdString(policy->name).toStdString() != policy->name) ||
        (removePeer && QString::fromStdString(*removePeer).toStdString() != *removePeer)) {
        reply->set_value({RoomUpdateError::Invalid}); return future;
    }
    QJsonObject payload;
    if (removePeer) payload["peerId"] = QString::fromStdString(*removePeer);
    else payload["expectedRevision"] = double(revision);
    if (nickname) payload["nickname"] = QString::fromStdString(*nickname);
    if (policy) {
        payload["name"] = QString::fromStdString(policy->name);
        payload["visibility"] = policy->publicRoom ? "public" : "unlisted";
        payload["viewerLimit"] = policy->viewerLimit;
    }
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (state->stopQueued || state->status.phase != RoomPhase::Active) {
        reply->set_value({RoomUpdateError::Unavailable}); return future;
    }
    bool host = false;
    for (const auto& member : state->status.members) if (member.peerId == state->status.peerId) host = member.host;
    if ((policy || removePeer) && !host) { reply->set_value({RoomUpdateError::Forbidden}); return future; }
    if (state->mutationQueued) { reply->set_value({RoomUpdateError::Busy}); return future; }
    const auto id = QString("mutation_%1").arg(++state->mutationSequence);
    const auto validation = room::wire::ValidateClientCommand(QJsonDocument(QJsonObject{
        {"v", 2}, {"type", removePeer ? "peer.disconnect" : nickname ? "profile.update" : "room.update"}, {"roomId", QString::fromStdString(state->status.roomId)},
        {"requestId", id}, {"payload", payload}}).toJson(QJsonDocument::Compact));
    if (!validation.ok) { reply->set_value({RoomUpdateError::Invalid}); return future; }
    if (removePeer) {
        const auto target = std::find_if(state->status.members.begin(), state->status.members.end(),
            [&](const auto& member) { return member.peerId == *removePeer; });
        if (target == state->status.members.end()) { reply->set_value({RoomUpdateError::NotFound}); return future; }
        if (target->host || *removePeer == state->status.peerId) { reply->set_value({RoomUpdateError::Forbidden}); return future; }
    }
    state->mutationQueued = true;
    impl_->executor.Post([state, reply, id, bytes = QJsonDocument(validation.message).toJson(QJsonDocument::Compact)] {
        state->mutationReply = reply; state->mutationId = id;
        try {
            if (state->stopping || !state->coordinator->Send(1, bytes)) {
                state->FinishMutation({RoomUpdateError::Unavailable}); return;
            }
            state->mutationDeadline = std::chrono::steady_clock::now() + 10s;
            state->Schedule();
        } catch (...) { state->FinishMutation({RoomUpdateError::Unconfirmed}); }
    });
    return future;
}
std::shared_future<void> RoomSession::Stop() {
    auto state = impl_->state;
    std::lock_guard lock(state->mutex);
    if (!state->stopQueued) {
        state->stopQueued = true;
        if(state->inputPort)state->inputPort->EndHostInput();
        impl_->executor.Post([state] { state->BeginStop(); });
    }
    return state->stopped;
}
RoomStatus RoomSession::Status() const {
    std::lock_guard lock(impl_->state->mutex); return impl_->state->status;
}
std::shared_ptr<input::Port> RoomSession::Input() const {
    std::lock_guard lock(impl_->state->mutex); return impl_->state->inputPort;
}
}

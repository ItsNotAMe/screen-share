#include "api/RoomSession.h"
#include "media/webrtc/WindowsRoomRuntime.h"
#include "media/ReceiverTelemetry.h"
#include "media/ReceiverBufferInterval.h"
#include "media/HostShareTelemetry.h"
#include "media/PeerConnectionLifecycle.h"
#include "media/capture/WindowsCaptureSource.h"
#include <QCoreApplication>
#include <iostream>
#include <limits>

namespace {
void VerifyRoomCaptureOutputSize() {
    using namespace screenshare;
    using namespace screenshare::media;
    const auto requireSize = [](const CaptureConfig& config, int sourceWidth, int sourceHeight,
                                int expectedWidth, int expectedHeight) {
        if (config.OutputSize(sourceWidth, sourceHeight) != std::pair{expectedWidth, expectedHeight})
            throw std::runtime_error("Capture chose incorrect output dimensions for " +
                std::to_string(sourceWidth) + "x" + std::to_string(sourceHeight));
    };
    const auto room = ConfigureWindowsRoomCapture({});
    requireSize(room, 5120, 1440, 3840, 1080);
    requireSize(room, 7680, 4320, 3840, 2160);
    requireSize(room, 2160, 3840, 1214, 2160);
    requireSize(room, 3840, 2160, 3840, 2160);
    requireSize(room, 1537, 865, 1536, 864);

    CaptureConfig resized;
    resized.targetWidth = 1920;
    resized.targetHeight = 1080;
    requireSize(ConfigureWindowsRoomCapture(resized), 5120, 1440, 1920, 1080);
    resized.targetWidth = 5120;
    resized.targetHeight = 2880;
    requireSize(ConfigureWindowsRoomCapture(resized), 1920, 1080, 3840, 2160);
    requireSize(CaptureConfig{}, 5120, 1440, 5120, 1440);
    resized.targetWidth = 640;
    resized.targetHeight = 360;
    resized.fitWithinTarget = true;
    requireSize(resized, 1280, 720, 640, 360);
    requireSize(resized, 300, 200, 300, 200);
}

void VerifyFirstOfferDeadline() {
    using namespace screenshare::media;
    using namespace std::chrono_literals;
    const PeerConnectionLifecycle::Time joined{};
    const auto offer = joined + 5min;
    PeerConnectionLifecycle viewer(1, joined, PeerConnectionLifecycle::StartMode::AwaitingOffer);
    if (viewer.Tick(offer) != PeerLifecycleAction::None || viewer.Connected(1, offer) || viewer.OfferReceived(2, offer))
        throw std::runtime_error("Waiting viewer expired or accepted a premature connection or stale offer");
    if (!viewer.OfferReceived(1, offer) || viewer.OfferReceived(1, offer + 19s) ||
        viewer.Tick(offer + 19999ms) != PeerLifecycleAction::None ||
        viewer.Tick(offer + 20s) != PeerLifecycleAction::Close ||
        viewer.failure() != PeerLifecycleFailure::DirectConnectTimeout || viewer.OfferReceived(1, offer + 21s))
        throw std::runtime_error("First offer did not establish a single bounded connection deadline");
}
}

// Links the complete shipped Windows runtime through the application core.
// No capture/audio devices are opened before authenticated admission.
int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        VerifyRoomCaptureOutputSize();
        VerifyFirstOfferDeadline();
        using namespace screenshare::media;
        using namespace std::chrono_literals;
        auto require = [](bool value) { if (!value) throw std::runtime_error("Media telemetry protocol check failed"); };
        const auto now = ReceiverTelemetryInbox::Clock::now();
        HostShareInbox hostShare;hostShare.Bind("media_1");
        HostShareMessage share{"media_1",1,HostShareState::VideoPaused};
        const auto shareWire=EncodeHostShare(share);
        require(hostShare.Receive(shareWire,now) && hostShare.Read(now).state==HostShareState::VideoPaused);
        require(shareWire[3]==1 && hostShare.maximum()==QualityLimit::Auto);
        HostShareInbox tiers;tiers.Bind("media_1");
        auto limited=EncodeHostShare({"media_1",2,HostShareState::Live,QualityLimit::P720});
        require(limited[3]==2 && tiers.Receive(limited,now) && tiers.maximum()==QualityLimit::P720);
        require(!tiers.Receive(shareWire,now) && tiers.maximum()==QualityLimit::P720);
        limited.back()=255;require(!DecodeHostShare(limited));
        limited.pop_back();require(!DecodeHostShare(limited));
        tiers.Bind("media_2");require(tiers.maximum()==QualityLimit::Auto);
        require(!hostShare.Receive(shareWire,now+2s)); // Replays cannot renew a paused state.
        require(!hostShare.Read(now+3s).state && hostShare.Read(now+3s).stale && hostShare.Read(now+3s).ageSeconds==3);
        for(size_t length=0;length<shareWire.size();++length)require(!DecodeHostShare(std::span(shareWire).first(length)));
        auto invalidShare=shareWire;invalidShare.push_back(0);require(!DecodeHostShare(invalidShare));
        for(size_t index:{size_t(0),size_t(3),size_t(4),size_t(5)}) {
            invalidShare=shareWire;invalidShare[index]=255;require(!DecodeHostShare(invalidShare));
        }
        invalidShare=shareWire;std::fill(invalidShare.begin()+6,invalidShare.begin()+14,0);require(!DecodeHostShare(invalidShare));
        share.sequence=2;
        invalidShare=EncodeHostShare(share);invalidShare[5]=255;
        require(!hostShare.Receive(invalidShare,now+4s)); // Invalid messages cannot consume the valid sequence.
        require(hostShare.Receive(EncodeHostShare(share),now+4s));
        for(auto state:{HostShareState::Live,HostShareState::VideoPaused,HostShareState::SourceUnavailable,HostShareState::SourceMinimized,HostShareState::Recovering}) {
            share.state=state;++share.sequence;
            const auto decoded=DecodeHostShare(EncodeHostShare(share));
            require(decoded && decoded->state==state && decoded->sequence==share.sequence && decoded->connection==share.connection);
        }
        hostShare.Bind("media_2");require(!hostShare.Read(now+5s).state && !hostShare.Read(now+5s).stale);
        require(!hostShare.Receive(EncodeHostShare(share),now+5s)); // Old connection cannot overwrite the replacement.
        share.connection="media_2";share.sequence=1;
        require(hostShare.Receive(EncodeHostShare(share),now+5s));
        require(!hostShare.Receive(EncodeHostShare(share),now+6s));
        HostShareInbox bounded;bounded.Bind("media_2");
        for(uint64_t sequence=1;sequence<=8;++sequence) {share.sequence=sequence;require(bounded.Receive(EncodeHostShare(share),now));}
        share.sequence=9;require(!bounded.Receive(EncodeHostShare(share),now));
        require(bounded.Receive(EncodeHostShare(share),now+1s));
        share.connection=std::string(128,'x');require(EncodeHostShare(share).size()==142);
        share.connection.push_back('x');require(EncodeHostShare(share).empty());
        share.connection="media_2";share.sequence=0;require(EncodeHostShare(share).empty());
        share.sequence=1;share.state=HostShareState(255);require(EncodeHostShare(share).empty());
        ReceiverBufferInterval buffering;
        require(!buffering.Sample("stream", 1, 100, now));
        require(buffering.Sample("stream", 4, 130, now + 1s) == 100);
        require(buffering.Sample("stream", 4.3, 160, now + 2s) == 10); // Recovery is not hidden by lifetime history.
        require(!buffering.Sample("stream", 4.3, 160, now + 2500ms)); // No emitted frames is unknown, not zero.
        require(!buffering.Sample("stream", 4.6, 190, now + 6s)); // Stale interval.
        require(!buffering.Sample("new-stream", 4.9, 220, now + 7s));
        require(!buffering.Sample("new-stream", 0.1, 10, now + 8s)); // Counter reset.
        require(buffering.Sample("new-stream", 0.1, 20, now + 9s) == 0);
        require(!buffering.Sample("new-stream", std::numeric_limits<double>::infinity(), 30, now + 10s));
        require(!buffering.Sample("new-stream", 0.2, 30, now + 11s));
        PresentationTelemetry local;
        require(!local.Read(now));
        local.Publish({5, 2, 1, 3}, now);
        require(local.Read(now + 2999ms)->presented == 5 && !local.Read(now + 3s));
        local.Publish({99, 2, 2, 3}, now + 2s);
        require(!local.Read(now + 3s)); // Invalid updates cannot refresh the last sample.
        local.Publish({6, 3, 0, 1}, now + 4s);
        require(local.Read(now + 4s)->presented == 6);
        ReceiverTelemetryMessage message{"media_1", 1, {320, 180, 42, 30000}};
        const auto wire = EncodeReceiverTelemetry(message);
        require(wire.size() == 33);
        auto decoded = DecodeReceiverTelemetry(wire);
        require(decoded && decoded->video.framesDecoded == 42 && decoded->video.fpsMilli == 30000);
        auto extended = message;
        extended.video.presentation = ReceiverPresentationObservation{20, 7, 1, 3};
        extended.video.decoderDrops = 4; extended.video.jitterBufferMeanMs = 12;
        extended.video.decoder = CodecImplementation::MfH264Software;
        const auto full = EncodeReceiverTelemetry(extended);
        require(full.size() == 60 && full[3] == 2);
        auto fullDecoded = DecodeReceiverTelemetry(full);
        auto recent = extended; recent.video.jitterBufferRecentMs = 0;
        const auto recentWire = EncodeReceiverTelemetry(recent);
        require(recentWire.size() == 64 && recentWire[3] == 3);
        require(DecodeReceiverTelemetry(recentWire)->video.jitterBufferRecentMs == 0);
        recent.video.jitterBufferRecentMs = 123;
        require(DecodeReceiverTelemetry(EncodeReceiverTelemetry(recent))->video.jitterBufferRecentMs == 123);
        recent.video.jitterBufferRecentMs = 60001; require(EncodeReceiverTelemetry(recent).empty());
        for (size_t length = 0; length < recentWire.size(); ++length) require(!DecodeReceiverTelemetry(std::span(recentWire).first(length)));
        auto invalidRecent = recentWire; invalidRecent[5] &= ~16; require(!DecodeReceiverTelemetry(invalidRecent));
        require(fullDecoded && fullDecoded->video.presentation->presented == 20 && fullDecoded->video.presentation->dropped == 7 &&
            fullDecoded->video.presentation->queued == 1 && fullDecoded->video.presentation->outcome == 3 &&
            fullDecoded->video.decoderDrops == 4 && fullDecoded->video.jitterBufferMeanMs == 12 &&
            fullDecoded->video.decoder == CodecImplementation::MfH264Software);
        for (size_t length = 0; length < full.size(); ++length) require(!DecodeReceiverTelemetry(std::span(full).first(length)));
        for (const auto index : {3u, 5u, 42u, 43u, 52u}) {
            auto invalid = full; invalid[index] = 255; require(!DecodeReceiverTelemetry(invalid));
        }
        for (uint8_t mask : {uint8_t(2), uint8_t(4), uint8_t(8)}) {
            auto invalid = full; invalid[5] &= ~mask; require(!DecodeReceiverTelemetry(invalid));
        }
        extended.video.presentation->presented = UINT64_MAX; require(EncodeReceiverTelemetry(extended).empty());
        extended.video.presentation->presented = 0; extended.video.presentation->queued = 2;
        require(EncodeReceiverTelemetry(extended).empty()); extended.video.presentation->queued = 0;
        extended.video.jitterBufferMeanMs = 60001; require(EncodeReceiverTelemetry(extended).empty());
        ReceiverTelemetryInbox remote; remote.Bind(message.connection);
        require(remote.Receive(full, now)); require(remote.Read(now).observation->presentation.has_value());
        require(!remote.Read(now + 3s).observation && remote.Read(now + 3s).stale);
        auto noRenderer = message; noRenderer.sequence = 2;
        require(remote.Receive(EncodeReceiverTelemetry(noRenderer), now + 4s));
        require(remote.Read(now + 4s).observation && !remote.Read(now + 4s).observation->presentation);
        remote.Bind("replacement"); require(!remote.Receive(full, now + 4s) && !remote.Read(now + 4s).observation);
        for (size_t length = 0; length < wire.size(); ++length) require(!DecodeReceiverTelemetry(std::span(wire).first(length)));
        auto bad = wire; bad.push_back(0); require(!DecodeReceiverTelemetry(bad));
        bad = wire; bad[3] = 2; require(!DecodeReceiverTelemetry(bad));
        bad = wire; bad[5] = 2; require(!DecodeReceiverTelemetry(bad));
        bad = wire; bad[5] = 0; require(!DecodeReceiverTelemetry(bad));
        bad = wire; bad[14] = 0; bad[15] = 1; require(!DecodeReceiverTelemetry(bad));
        message.video.fpsMilli = 240001; require(EncodeReceiverTelemetry(message).empty());
        message.video.fpsMilli = 0; auto zero = DecodeReceiverTelemetry(EncodeReceiverTelemetry(message));
        require(zero && zero->video.fpsMilli == 0);
        message.video.fpsMilli.reset(); require(!DecodeReceiverTelemetry(EncodeReceiverTelemetry(message))->video.fpsMilli);
        ReceiverTelemetryInbox inbox; inbox.Bind("media_1");
        require(!inbox.Read(now).observation && !inbox.Read(now).stale);
        require(inbox.Receive(wire, now));
        require(!inbox.Receive(wire, now + 1s));
        require(inbox.Read(now + 2999ms).observation.has_value());
        require(inbox.Read(now + 3s).stale && !inbox.Read(now + 3s).observation);
        inbox.Bind("media_1_restart_2"); require(!inbox.Read(now + 3s).stale);
        require(!inbox.Receive(wire, now + 3s));
        message.connection = "media_1_restart_2"; message.sequence = 1;
        require(inbox.Receive(EncodeReceiverTelemetry(message), now + 4s));
        message.sequence = 2; require(inbox.Receive(EncodeReceiverTelemetry(message), now + 4s));
        message.sequence = 1; require(!inbox.Receive(EncodeReceiverTelemetry(message), now + 4s));
        message.sequence = 3; require(inbox.Receive(EncodeReceiverTelemetry(message), now + 4s));
        message.sequence = 4; require(!inbox.Receive(EncodeReceiverTelemetry(message), now + 4s));
        require(inbox.Receive(EncodeReceiverTelemetry(message), now + 5s));
        screenshare::media::WindowsRoomRuntimeOptions options;
        screenshare::v2::RoomSession session(screenshare::media::WindowsRoomRuntimeFactory(options));
        auto stopped = session.Stop();
        if (stopped.wait_for(std::chrono::seconds(5)) != std::future_status::ready) return 1;
        stopped.get();
        if (session.Status().phase != screenshare::v2::RoomPhase::Stopped) return 1;
        auto rejected = session.Start({});
        if (rejected.get().error != screenshare::v2::RoomError::Busy) return 1;
        std::cout << "{\"passed\":true,\"windows_runtime_linked\":true}\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

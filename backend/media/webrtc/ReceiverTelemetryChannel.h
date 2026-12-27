#pragma once
#include "media/ReceiverTelemetry.h"
#include "media/HostShareTelemetry.h"
#include "media/ViewerQuality.h"
#include "media/ReceiverBufferInterval.h"
#include "api/data_channel_interface.h"
#include "api/make_ref_counted.h"
#include "api/peer_connection_interface.h"
#include "api/stats/rtc_stats_collector_callback.h"
#include "api/stats/rtcstats_objects.h"
#include <cmath>
#include <memory>
#include <mutex>

namespace screenshare::media {
struct ReceiverStatsMailbox {
    std::mutex mutex;
    bool pending = false;
    uint64_t serial = 0;
    std::optional<ReceiverVideoObservation> video;
    std::chrono::steady_clock::time_point sampled{}, next{};
    ReceiverBufferInterval buffering;
};
class ReceiverStatsCallback : public webrtc::RTCStatsCollectorCallback {
    std::shared_ptr<ReceiverStatsMailbox> mailbox_;
public:
    explicit ReceiverStatsCallback(std::shared_ptr<ReceiverStatsMailbox> mailbox) : mailbox_(std::move(mailbox)) {}
    void OnStatsDelivered(const webrtc::scoped_refptr<const webrtc::RTCStatsReport>& report) override {
        std::optional<ReceiverVideoObservation> video;
        std::string stream;
        std::optional<double> delay;
        std::optional<uint64_t> emitted;
        unsigned videoReceivers = 0;
        for (const auto* inbound : report->GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
            if (!inbound->kind || *inbound->kind != "video") continue;
            if (++videoReceivers > 1) { video.reset(); break; }
            if (!inbound->frame_width || !inbound->frame_height || !inbound->frames_decoded) continue;
            // The room contract has one video track. Never silently select an
            // arbitrary receiver if the runtime unexpectedly supplies several.
            if (video) { video.reset(); break; }
            ReceiverVideoObservation value{*inbound->frame_width, *inbound->frame_height, *inbound->frames_decoded};
            value.decoderDrops = inbound->frames_dropped;
            if (inbound->jitter_buffer_delay && inbound->jitter_buffer_emitted_count && *inbound->jitter_buffer_emitted_count) {
                stream = inbound->id(); delay = *inbound->jitter_buffer_delay; emitted = *inbound->jitter_buffer_emitted_count;
                const double mean = *inbound->jitter_buffer_delay * 1000 / *inbound->jitter_buffer_emitted_count;
                if (std::isfinite(mean) && mean >= 0 && mean <= 60000) value.jitterBufferMeanMs = uint32_t(std::lround(mean));
            }
            if (inbound->decoder_implementation == "Media Foundation H264 (CPU NV12)") value.decoder = CodecImplementation::MfH264Software;
            if (inbound->decoder_implementation == "Media Foundation H264 (D3D11 NV12)") value.decoder = CodecImplementation::MfH264Hardware;
            if (inbound->frames_per_second && std::isfinite(*inbound->frames_per_second) &&
                *inbound->frames_per_second >= 0 && *inbound->frames_per_second <= 240)
                value.fpsMilli = uint32_t(std::lround(*inbound->frames_per_second * 1000));
            if (ValidReceiverVideo(value)) video = value;
        }
        std::lock_guard lock(mailbox_->mutex);
        const auto now = std::chrono::steady_clock::now();
        if (video && delay && emitted) video->jitterBufferRecentMs = mailbox_->buffering.Sample(stream, *delay, *emitted, now);
        else mailbox_->buffering.Reset();
        mailbox_->pending = false; mailbox_->video = video; ++mailbox_->serial;
        mailbox_->sampled = now;
    }
};
// Owned by one native Entry. All methods and observer callbacks run on signaling;
// stats callbacks retain only a mailbox, never this observer or its native peer.
class ReceiverTelemetryChannel final : public webrtc::DataChannelObserver {
    bool host_;
    QualityExchange quality_;
    std::shared_ptr<ViewerQuality> viewer_;
    std::string connection_;
    webrtc::scoped_refptr<webrtc::DataChannelInterface> channel_;
    ReceiverTelemetryInbox inbox_;
    HostShareInbox hostShare_;
    std::optional<HostShareState> lastShare_;
    std::optional<QualityLimit> lastMaximum_;
    uint64_t shareSequence_ = 0;
    std::chrono::steady_clock::time_point nextShare_{}, earliestShare_{};
    std::shared_ptr<ReceiverStatsMailbox> mailbox_ = std::make_shared<ReceiverStatsMailbox>();
    uint64_t sent_ = 0;
    uint32_t hdrSequence_ = 0;
    std::chrono::steady_clock::time_point hdrDeadline_{};
    bool hdr_ = false;
    std::shared_ptr<PresentationTelemetry> presentation_;
public:
    explicit ReceiverTelemetryChannel(bool host, std::shared_ptr<PresentationTelemetry> presentation = {},
                                      std::shared_ptr<ViewerQuality> viewer = {})
        : host_(host), quality_(host), viewer_(host ? nullptr : std::move(viewer)), presentation_(std::move(presentation)) {}
    bool WantsHdr() const { return hdr_ && std::chrono::steady_clock::now() < hdrDeadline_; }
    QualityLimit Limit() const { return quality_.limit(); }
    ~ReceiverTelemetryChannel() override { if (channel_) channel_->UnregisterObserver(); }
    void Attach(webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) {
        if (channel_) channel_->UnregisterObserver();
        channel_ = std::move(channel); channel_->RegisterObserver(this);
    }
    void OnStateChange() override {}
    void OnMessage(const webrtc::DataBuffer& buffer) override {
        if (!buffer.binary) return;
        std::span<const uint8_t> bytes(buffer.data.cdata<uint8_t>(), buffer.data.size());
        // Unordered channel. A delayed request cannot undo a newer opt-out.
        if (host_ && bytes.size()==9 && bytes[0]=='H' && bytes[1]=='D' && bytes[2]=='R' && bytes[3]==1 && bytes[4]<=1) {
            uint32_t sequence = 0;
            for (size_t i=5;i<9;++i) sequence = (sequence<<8) | bytes[i];
            if (sequence > hdrSequence_) {
                hdrSequence_ = sequence;
                hdr_ = bytes[4]!=0;
                hdrDeadline_ = std::chrono::steady_clock::now()+std::chrono::seconds(6);
            }
        } else if (bytes.size() >= 2 && bytes[0] == 'S' && bytes[1] == 'Q') {
            quality_.Receive(bytes, QualityExchange::Clock::now());
        } else if (host_) inbox_.Receive(bytes);
        else if (hostShare_.Receive(bytes) && viewer_) viewer_->maximum = hostShare_.maximum();
    }
    ReceiverVideoStatus Status() const { return inbox_.Read(); }
    HostShareStatus RemoteShare() const { return hostShare_.Read(); }
    void Advance(const std::string& connection, webrtc::PeerConnectionInterface& peer, bool ready,
                 HostShareState share = HostShareState::Live, QualityLimit maximum = QualityLimit::Auto) {
        using namespace std::chrono_literals;
        if (connection != connection_) {
            // This observer belongs to one peer generation. An ICE restart
            // changes the negotiation ID, not the viewer or its quality cap.
            if (!connection_.empty() && !connection.empty()) {
                quality_.RestartIce(connection);
            } else {
                quality_.Bind(connection);
                if (viewer_) viewer_->maximum = QualityLimit::Auto;
            }
            connection_ = connection; inbox_.Bind(connection); sent_ = 0;
            lastMaximum_.reset();
            hostShare_.Bind(connection);lastShare_.reset();shareSequence_=0;nextShare_={};earliestShare_={};
            // A late callback from an earlier ICE negotiation cannot publish
            // into the new generation's mailbox or send under its identifier.
            mailbox_ = std::make_shared<ReceiverStatsMailbox>();
        }
        if (!ready || connection.empty() || !channel_ || channel_->state() != webrtc::DataChannelInterface::kOpen) return;
        const auto now = std::chrono::steady_clock::now();
        if ((host_ || viewer_) && channel_->buffered_amount() == 0) {
            if (viewer_) {
                const bool request = viewer_->hdrRequested && !viewer_->hdrFailed;
                if (request!=hdr_ || (request && now>=hdrDeadline_)) {
                    const uint32_t s = ++hdrSequence_;
                    const uint8_t packet[]{'H','D','R',1,uint8_t(request),uint8_t(s>>24),uint8_t(s>>16),uint8_t(s>>8),uint8_t(s)};
                    if (channel_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(packet,sizeof(packet)),true))) {
                        hdr_ = request;
                        hdrDeadline_ = now+1s;
                    }
                }
            }
            const auto bytes = quality_.Poll(viewer_ ? viewer_->requested.load() : QualityLimit::Auto, now);
            if (!bytes.empty()) channel_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(bytes.data(), bytes.size()), true));
        }
        if (host_) {
            // Latest state only, at most four sends/second and a one-second
            // heartbeat. SCTP pressure never creates an application backlog.
            const auto ceiling = quality_.supported() ? std::optional(maximum) : std::nullopt;
            if ((!lastShare_ || *lastShare_!=share || lastMaximum_!=ceiling || now>=nextShare_) && now>=earliestShare_ &&
                channel_->buffered_amount()==0 && shareSequence_!=UINT64_MAX) {
                const auto bytes=EncodeHostShare({connection_,++shareSequence_,share,ceiling});
                lastMaximum_=ceiling;
                lastShare_=share;nextShare_=now+1s;earliestShare_=now+250ms;
                channel_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(bytes.data(),bytes.size()),true));
            }
            return;
        }
        bool request = false;
        std::optional<ReceiverVideoObservation> video;
        uint64_t serial;
        {
            std::lock_guard lock(mailbox_->mutex);
            if (!mailbox_->pending && now >= mailbox_->next) {
                mailbox_->pending = true; mailbox_->next = now + 1s; request = true;
            }
            serial = mailbox_->serial;
            if (now - mailbox_->sampled < 3s) video = mailbox_->video;
        }
        if (request) peer.GetStats(webrtc::make_ref_counted<ReceiverStatsCallback>(mailbox_).get());
        // No application send queue or retransmission. Under SCTP pressure keep
        // only the newest local sample; stale samples are never sent later.
        if (video && serial > sent_ && channel_->buffered_amount() == 0) {
            if (presentation_) video->presentation = presentation_->Read();
            const auto bytes = EncodeReceiverTelemetry({connection_, serial, *video});
            sent_ = serial; // A rejected send is dropped, not retried every tick.
            if (!bytes.empty()) channel_->Send(webrtc::DataBuffer(webrtc::CopyOnWriteBuffer(bytes.data(), bytes.size()), true));
        }
    }
};
}

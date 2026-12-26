#pragma once
#include "p2p/base/basic_packet_socket_factory.h"
#include "test/network/simulated_network.h"
#include "rtc_base/task_utils/repeating_task.h"
#include "rtc_base/thread.h"
#include "rtc_base/time_utils.h"
#include <atomic>
#include <map>
#include <functional>
#include <mutex>

namespace proof {
// Test-only ingress link. SRTP, DTLS/SCTP, STUN and RTCP remain real packets;
// neither the crypto nor signaling is replaced. No machine-wide shaping.
struct LinkControl {
    struct Settings { webrtc::BuiltInNetworkBehaviorConfig network; unsigned duplicateEvery = 0; uint64_t revision = 1; };
    mutable std::mutex mutex;
    Settings settings;
    const uint64_t seed;
    std::atomic<uint64_t> received{0}, delivered{0}, deliveredBytes{0}, lost{0}, overflow{0}, duplicated{0}, reordered{0};
    std::atomic<uint64_t> queued{0}, bytes{0}, peakQueued{0}, peakBytes{0}, liveSockets{0}, peakSockets{0}, socketSerial{0};
    std::atomic<uint64_t> maximumSchedulingDelayUs{0};
    std::atomic<uint64_t> maximumResidenceUs{0};
    std::atomic<bool> invalid{false};
    explicit LinkControl(uint64_t value) : seed(value) { settings.network.link_capacity = webrtc::DataRate::KilobitsPerSec(20000); settings.network.queue_length_packets = 256; }
    Settings Read() const { std::lock_guard lock(mutex); return settings; }
    void Set(webrtc::BuiltInNetworkBehaviorConfig config, unsigned duplicateEvery = 0) {
        std::lock_guard lock(mutex); settings.network = config; settings.duplicateEvery = duplicateEvery; ++settings.revision;
    }
    static void Peak(std::atomic<uint64_t>& peak, uint64_t value) {
        auto old = peak.load(); while (old < value && !peak.compare_exchange_weak(old, value)) {}
    }
};

// One simulated router for every UDP socket on the publisher's network
// thread. Account sends at enqueue time, just as with a real downstream
// bottleneck. A dropped packet must still look sent to congestion control.
class SharedUplink {
    std::shared_ptr<LinkControl> control_;
    webrtc::SimulatedNetwork network_;
    std::map<uint64_t,std::function<void()>> pending_;
    uint64_t revision_ = 0;
    void Configure() {
        const auto config = control_->Read();
        if (revision_ == config.revision) return;
        network_.SetConfig(config.network, webrtc::Timestamp::Micros(webrtc::TimeMicros()));
        revision_ = config.revision;
    }
public:
    explicit SharedUplink(std::shared_ptr<LinkControl> control)
        : control_(std::move(control)), network_(control_->Read().network, control_->seed) {}
    void Enqueue(size_t size, std::function<void()> transmit) {
        Configure();
        const auto id = ++control_->received;
        if (pending_.size() >= 1024 || !network_.EnqueuePacket(
                webrtc::PacketInFlightInfo(size, webrtc::TimeMicros(), id))) {
            ++control_->overflow;
            return;
        }
        pending_.emplace(id, std::move(transmit));
    }
    void Pump() {
        Configure();
        for (const auto& delivery : network_.DequeueDeliverablePackets(webrtc::TimeMicros())) {
            auto packet = pending_.extract(delivery.packet_id);
            if (packet.empty()) control_->invalid = true;
            else if (delivery.receive_time_us == webrtc::PacketDeliveryInfo::kNotReceived) ++control_->lost;
            else packet.mapped()();
        }
    }
};

class ImpairedPacketSocket final : public webrtc::AsyncPacketSocket {
    struct Packet { std::vector<uint8_t> data; webrtc::SocketAddress source; webrtc::ReceivedIpPacket::DecryptionInfo decryption; uint64_t sequence; int64_t enqueuedUs; };
    std::unique_ptr<webrtc::AsyncPacketSocket> socket_;
    std::shared_ptr<LinkControl> control_;
    webrtc::SimulatedNetwork network_;
    std::map<uint64_t, Packet> packets_;
    std::shared_ptr<SharedUplink> uplink_;
    uint64_t next_ = 0, revision_ = 0, sequence_ = 0, lastDelivered_ = 0, bytes_ = 0;
    unsigned duplicateEvery_ = 0;
    bool closed_ = false, forwarding_ = false;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    webrtc::RepeatingTaskHandle pump_;
    void Configure() {
        const auto config = control_->Read();
        if (config.revision == revision_) return;
        network_.SetConfig(config.network, webrtc::Timestamp::Micros(webrtc::TimeMicros()));
        duplicateEvery_ = config.duplicateEvery; revision_ = config.revision;
    }
    void Enqueue(const webrtc::ReceivedIpPacket& packet, uint64_t sequence) {
        constexpr size_t maxBytes = 2 * 1024 * 1024;
        if (packets_.size() >= 256 || packet.payload().size() > 65536 || bytes_ + packet.payload().size() > maxBytes) { ++control_->overflow; return; }
        const auto id = ++next_;
        if (!network_.EnqueuePacket(webrtc::PacketInFlightInfo(packet.payload().size(), webrtc::TimeMicros(), id, packet.ecn()))) { ++control_->overflow; return; }
        Packet stored{{packet.payload().begin(), packet.payload().end()}, packet.source_address(), packet.decryption_info(), sequence, webrtc::TimeMicros()};
        bytes_ += stored.data.size(); control_->bytes += stored.data.size(); ++control_->queued;
        packets_.emplace(id, std::move(stored));
        LinkControl::Peak(control_->peakQueued, control_->queued); LinkControl::Peak(control_->peakBytes, control_->bytes);
    }
    void Pump() {
        if (closed_) return;
        if (uplink_) return uplink_->Pump();
        Configure();
        const auto alive = alive_;
        for (const auto& delivery : network_.DequeueDeliverablePackets(webrtc::TimeMicros())) {
            auto at = packets_.find(delivery.packet_id);
            if (at == packets_.end()) { control_->invalid = true; continue; }
            auto packet = std::move(at->second); packets_.erase(at);
            bytes_ -= packet.data.size(); control_->bytes -= packet.data.size(); --control_->queued;
            if (delivery.receive_time_us == webrtc::PacketDeliveryInfo::kNotReceived) { ++control_->lost; continue; }
            if (packet.sequence < lastDelivered_) ++control_->reordered;
            lastDelivered_ = std::max(lastDelivered_, packet.sequence);
            ++control_->delivered; control_->deliveredBytes += packet.data.size();
            LinkControl::Peak(control_->maximumResidenceUs,
                uint64_t(std::max<int64_t>(0, delivery.receive_time_us - packet.enqueuedUs)));
            // Match upstream LinkEmulation::Process: the model owns arrival
            // timestamps. Polling wake-up jitter must not become an additional,
            // unconfigured congestion signal. Record that lateness separately.
            LinkControl::Peak(control_->maximumSchedulingDelayUs,
                uint64_t(std::max<int64_t>(0, webrtc::TimeMicros() - delivery.receive_time_us)));
            NotifyPacketReceived(webrtc::ReceivedIpPacket(packet.data, packet.source,
                webrtc::Timestamp::Micros(delivery.receive_time_us), delivery.ecn, packet.decryption));
            if (!*alive) return;
        }
    }
    void Retire() {
        if (closed_) return;
        closed_ = true; *alive_ = false; pump_.Stop();
        control_->queued -= packets_.size(); control_->bytes -= bytes_; packets_.clear(); bytes_ = 0;
    }
public:
    ImpairedPacketSocket(std::unique_ptr<webrtc::AsyncPacketSocket> socket, std::shared_ptr<LinkControl> control,
                         std::shared_ptr<SharedUplink> uplink = {})
        : socket_(std::move(socket)), control_(std::move(control)), network_(control_->Read().network, control_->seed + control_->socketSerial++),
          uplink_(std::move(uplink)) {
        LinkControl::Peak(control_->peakSockets, ++control_->liveSockets);
        socket_->RegisterReceivedPacketCallback([this](auto*, const auto& packet) {
            if (closed_) return;
            if (uplink_) return NotifyPacketReceived(packet);
            Configure(); ++control_->received; const auto sequence = ++sequence_;
            Enqueue(packet, sequence);
            if (duplicateEvery_ && sequence % duplicateEvery_ == 0) { Enqueue(packet, sequence); ++control_->duplicated; }
        });
        socket_->SubscribeSentPacket(this, [this](auto*, const auto& packet) { if (!forwarding_) NotifySentPacket(this, packet); });
        socket_->SubscribeReadyToSend(this, [this](auto*) { NotifyReadyToSend(this); });
        socket_->SubscribeAddressReady(this, [this](auto*, const auto& address) { NotifyAddressReady(this, address); });
        socket_->SubscribeConnect(this, [this](auto*) { NotifyConnect(this); });
        socket_->SubscribeCloseEvent(this, [this](auto*, int error) { NotifyClosed(error); });
        pump_ = webrtc::RepeatingTaskHandle::DelayedStart(webrtc::Thread::Current(), webrtc::TimeDelta::Millis(1),
            [this] { Pump(); return webrtc::TimeDelta::Millis(1); }, webrtc::TaskQueueBase::DelayPrecision::kHigh);
    }
    ~ImpairedPacketSocket() override {
        Retire(); socket_->DeregisterReceivedPacketCallback();
        socket_->UnsubscribeSentPacket(this); socket_->UnsubscribeReadyToSend(this); socket_->UnsubscribeAddressReady(this);
        socket_->UnsubscribeConnect(this); socket_->UnsubscribeCloseEvent(this); socket_->Close(); --control_->liveSockets;
    }
    webrtc::SocketAddress GetLocalAddress() const override { return socket_->GetLocalAddress(); }
    webrtc::SocketAddress GetRemoteAddress() const override { return socket_->GetRemoteAddress(); }
    int Send(const void* data, size_t size, const webrtc::AsyncSocketPacketOptions& options) override { return socket_->Send(data, size, options); }
    int SendTo(const void* data, size_t size, const webrtc::SocketAddress& address, const webrtc::AsyncSocketPacketOptions& options) override {
        // Connectivity checks probe unusable routes too. Return native
        // errors directly to ICE instead of queuing probes as media.
        const auto kind = options.info_signaled_after_sent.packet_type;
        if (!uplink_ || kind == webrtc::PacketType::kIceConnectivityCheck ||
            kind == webrtc::PacketType::kIceConnectivityCheckResponse || kind == webrtc::PacketType::kStunMessage)
            return socket_->SendTo(data, size, address, options);
        const auto* bytes = static_cast<const uint8_t*>(data);
        webrtc::SentPacketInfo sent(options.packet_id, webrtc::TimeMillis(), options.info_signaled_after_sent);
        webrtc::CopySocketInformationToPacketInfo(size, *this, &sent.info);
        uplink_->Enqueue(size, [this, alive=alive_, address, options, payload=std::vector<uint8_t>(bytes,bytes+size)] {
            if (!*alive) return;
            forwarding_ = true;
            if (socket_->SendTo(payload.data(), payload.size(), address, options) != int(payload.size()))
                control_->invalid = true;
            else control_->deliveredBytes += payload.size();
            forwarding_ = false;
        });
        NotifySentPacket(this, sent);
        return int(size);
    }
    int Close() override { Retire(); return socket_->Close(); }
    State GetState() const override { return socket_->GetState(); }
    int GetOption(webrtc::Socket::Option option, int* value) override { return socket_->GetOption(option, value); }
    int SetOption(webrtc::Socket::Option option, int value) override { return socket_->SetOption(option, value); }
    int GetError() const override { return socket_->GetError(); }
    void SetError(int error) override { socket_->SetError(error); }
};

class ImpairedPacketFactory final : public webrtc::BasicPacketSocketFactory {
    std::shared_ptr<LinkControl> control_;
    // An ICE restart can gather a second set before the old sockets retire.
    const unsigned socketLimit_;
    std::shared_ptr<SharedUplink> uplink_;
public:
    ImpairedPacketFactory(webrtc::SocketFactory* sockets, std::shared_ptr<LinkControl> control, bool overlapRestart = false)
        : BasicPacketSocketFactory(sockets), control_(std::move(control)), socketLimit_(overlapRestart ? 16 : 8) {}
    void ShareUplink() { uplink_ = std::make_shared<SharedUplink>(control_); }
    std::unique_ptr<webrtc::AsyncPacketSocket> CreateUdpSocket(const webrtc::Environment& env, const webrtc::SocketAddress& address, uint16_t low, uint16_t high) override {
        if (control_->liveSockets >= (uplink_ ? 4 * socketLimit_ : socketLimit_)) { control_->invalid = true; return {}; }
        auto socket = BasicPacketSocketFactory::CreateUdpSocket(env, address, low, high);
        return socket ? std::make_unique<ImpairedPacketSocket>(std::move(socket), control_, uplink_) : nullptr;
    }
    // This scenario deliberately tests UDP. A TCP/DTLS fallback must not bypass
    // the impairment and turn a failed path into an apparent successful test.
    std::unique_ptr<webrtc::AsyncListenSocket> CreateServerTcpSocket(const webrtc::Environment&, const webrtc::SocketAddress&, uint16_t, uint16_t, int) override { return {}; }
    std::unique_ptr<webrtc::AsyncPacketSocket> CreateClientTcpSocket(const webrtc::Environment&, const webrtc::SocketAddress&, const webrtc::SocketAddress&, const webrtc::PacketSocketTcpOptions&) override { return {}; }
    std::unique_ptr<webrtc::AsyncPacketSocket> CreateClientUdpSocket(const webrtc::Environment&, const webrtc::SocketAddress&, const webrtc::SocketAddress&, uint16_t, uint16_t, const webrtc::PacketSocketTcpOptions&) override { return {}; }
};
}

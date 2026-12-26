#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace screenshare::media {
// Resolution ceilings are local to one outbound video source. No peer can
// request a new frame rate, bitrate, capture source or host settings revision.
enum class QualityLimit : uint8_t { Auto, P1080, P720, P480 };
// Auto is always available. A share below 480p has no manual tiers.
inline QualityLimit HighestQuality(int width, int height) {
    const int edge = std::min(width, height);
    if (edge >= 1080) return QualityLimit::P1080;
    if (edge >= 720) return QualityLimit::P720;
    if (edge >= 480) return QualityLimit::P480;
    return QualityLimit::Auto;
}
// Tiers are numbered from highest to lowest. Keep the preference when a
// smaller share temporarily makes the selected tier unavailable.
inline QualityLimit EffectiveQuality(QualityLimit choice, QualityLimit ceiling) {
    return ceiling != QualityLimit::Auto && choice >= ceiling ? choice : QualityLimit::Auto;
}
struct ViewerQuality {
    std::atomic<QualityLimit> requested{QualityLimit::Auto};
    std::atomic<QualityLimit> maximum{QualityLimit::Auto};
};

// Unordered, lossy telemetry channel. A viewer probes with Auto and retries
// only until its latest request is echoed. Version 2 also opts the viewer
// into resolution updates on the host's share heartbeat. Older peers ignore it.
class QualityExchange {
public:
    using Clock = std::chrono::steady_clock;
    explicit QualityExchange(bool host) : host_(host) {}
    void Bind(const std::string& connection) {
        if (connection_ == connection) return;
        connection_ = connection;
        sequence_ = 0;
        limit_ = QualityLimit::Auto;
        pending_ = supported_ = false;
        next_ = earliest_ = {};
    }
    QualityLimit limit() const { return limit_; }
    bool supported() const { return supported_; }
    bool Receive(std::span<const uint8_t> bytes, Clock::time_point now) {
        if (connection_.empty() || connection_.size() > 128 || bytes.size() != 13 + connection_.size() ||
            bytes[0] != 'S' || bytes[1] != 'Q' || bytes[2] != 2 || bytes[3] != uint8_t(!host_) ||
            bytes[4] > uint8_t(QualityLimit::P480) ||
            !std::equal(bytes.begin() + 13, bytes.end(), connection_.begin())) return false;
        uint64_t sequence = 0;
        for (size_t i = 5; i < 13; ++i) sequence = (sequence << 8) | bytes[i];
        if (!sequence) return false;
        const auto limit = QualityLimit(bytes[4]);
        if (!host_) {
            if (sequence != sequence_ || limit != limit_) return false;
            pending_ = false;
        } else {
            if (sequence < sequence_ || (sequence == sequence_ && limit != limit_) || now < earliest_) return false;
            // Bound expensive encoder size changes, even for a broken client.
            if (limit != limit_) earliest_ = now + std::chrono::milliseconds(500);
            limit_ = limit;
            sequence_ = sequence;
            pending_ = true;
        }
        supported_ = true;
        return true;
    }
    std::vector<uint8_t> Poll(QualityLimit requested, Clock::time_point now) {
        if (connection_.empty() || connection_.size() > 128) return {};
        if (!host_ && (!sequence_ || requested != limit_)) {
            ++sequence_;
            limit_ = requested;
            pending_ = true;
            next_ = {};
        }
        if (!pending_ || now < next_) return {};
        if (host_) pending_ = false;
        next_ = now + (host_ ? std::chrono::milliseconds(250) :
            (supported_ || sequence_ > 1 ? std::chrono::milliseconds(600) : std::chrono::milliseconds(2000)));
        std::vector<uint8_t> bytes{'S','Q',2,uint8_t(host_),uint8_t(limit_)};
        for (int shift = 56; shift >= 0; shift -= 8) bytes.push_back(uint8_t(sequence_ >> shift));
        bytes.insert(bytes.end(), connection_.begin(), connection_.end());
        return bytes;
    }
private:
    bool host_, pending_ = false, supported_ = false;
    std::string connection_;
    QualityLimit limit_ = QualityLimit::Auto;
    uint64_t sequence_ = 0;
    Clock::time_point next_{}, earliest_{};
};
}

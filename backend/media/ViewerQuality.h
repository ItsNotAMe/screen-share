#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace screenshare::media {
// Only a tier ID crosses the wire. The host owns the associated video
// budget and can always enforce a lower individual or aggregate limit.
// Keep wire IDs stable. Order and dimensions come from the same presets
// for the sharing picker, the viewer menu and the encoder.
enum class QualityLimit : uint8_t { Auto, P1080, P720, P480, P1440, P2160 };
struct QualityTier {
    QualityLimit limit;
    int width, height, videoBpsAt60;
};
inline constexpr std::array kQualityTiers{
    QualityTier{QualityLimit::P480, 854, 480, 2'000'000},
    QualityTier{QualityLimit::P720, 1280, 720, 4'000'000},
    QualityTier{QualityLimit::P1080, 1920, 1080, 9'000'000},
    QualityTier{QualityLimit::P1440, 2560, 1440, 16'000'000},
    QualityTier{QualityLimit::P2160, 3840, 2160, 40'000'000},
};
inline constexpr const QualityTier* QualityTierFor(QualityLimit limit) {
    for (const auto& tier : kQualityTiers) if (tier.limit == limit) return &tier;
    return nullptr;
}
inline constexpr bool ValidQualityLimit(QualityLimit limit) {
    return limit == QualityLimit::Auto || QualityTierFor(limit);
}
inline QualityLimit HighestQuality(int width, int height) {
    const int edge = std::min(width, height);
    for (auto tier = kQualityTiers.rbegin(); tier != kQualityTiers.rend(); ++tier)
        if (edge >= tier->height) return tier->limit;
    return QualityLimit::Auto;
}
// Keep the preference when a smaller share temporarily makes it unavailable.
inline QualityLimit EffectiveQuality(QualityLimit choice, QualityLimit ceiling) {
    const auto* selected = QualityTierFor(choice);
    const auto* maximum = QualityTierFor(ceiling);
    return selected && maximum && selected->height <= maximum->height ? choice : QualityLimit::Auto;
}
struct ViewerQuality {
    std::atomic<bool> hdrRequested{false}, hdrFailed{false}, forceSdr{false};
    std::atomic<QualityLimit> requested{QualityLimit::Auto};
    std::atomic<QualityLimit> maximum{QualityLimit::Auto};
};

// Unordered, lossy telemetry channel. A viewer probes with Auto and retries
// only until its latest request is echoed. Version 3 opts the viewer into
// share heartbeats with ceilings through 2160p. Older peers stay on Auto.
class QualityExchange {
public:
    using Clock = std::chrono::steady_clock;
    explicit QualityExchange(bool host) : host_(host) {}
    void Bind(const std::string& connection) {
        if (connection_ == connection) return;
        limit_ = QualityLimit::Auto;
        supported_ = false;
        earliest_ = {};
        RestartIce(connection);
    }
    // New negotiation on the same peer. Keep its agreed ceiling and
    // capability while rejecting old messages and resending the latest choice.
    void RestartIce(const std::string& connection) {
        connection_ = connection;
        sequence_ = 0;
        queued_.reset();
        upgrade_.reset();
        pending_ = false;
        next_ = {};
    }
    QualityLimit limit() const { return limit_; }
    bool supported() const { return supported_; }
    bool Receive(std::span<const uint8_t> bytes, Clock::time_point now) {
        if (connection_.empty() || connection_.size() > 128 || bytes.size() != 13 + connection_.size() ||
            bytes[0] != 'S' || bytes[1] != 'Q' || bytes[2] != 3 || bytes[3] != uint8_t(!host_) ||
            !ValidQualityLimit(QualityLimit(bytes[4])) ||
            !std::equal(bytes.begin() + 13, bytes.end(), connection_.begin())) return false;
        uint64_t sequence = 0;
        for (size_t i = 5; i < 13; ++i) sequence = (sequence << 8) | bytes[i];
        if (!sequence) return false;
        const auto limit = QualityLimit(bytes[4]);
        if (!host_) {
            if (sequence != sequence_ || limit != limit_) return false;
            pending_ = false;
        } else {
            if (sequence < sequence_ || (sequence == sequence_ && limit != queued_.value_or(limit_))) return false;
            // Keep only the newest request during the encoder cooldown. Advance
            // the sequence now so a reordered packet cannot replace it.
            sequence_ = sequence;
            queued_ = limit;
            ApplyQueued(now);
            pending_ = true;
        }
        supported_ = true;
        return true;
    }
    std::vector<uint8_t> Poll(QualityLimit requested, Clock::time_point now) {
        if (connection_.empty() || connection_.size() > 128) return {};
        if (queued_) {
            ApplyQueued(now);
            if (queued_) return {}; // Never echo the new sequence with the previous limit.
        }
        if (!host_ && sequence_) {
            // Starting a larger encoder just before leaving can block the
            // host's shared WebRTC worker during peer teardown. Only send an
            // upgrade once the selection settles. Keep joins, retries, and
            // reductions immediate, including a return to the current cap.
            const auto* current = QualityTierFor(limit_);
            const auto* choice = QualityTierFor(requested);
            if (current && (!choice || choice->height > current->height)) {
                if (upgrade_ != requested) {
                    upgrade_ = requested;
                    upgradeAt_ = now + std::chrono::milliseconds(150);
                }
                if (now < upgradeAt_) return {};
            }
            upgrade_.reset();
        }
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
        std::vector<uint8_t> bytes{'S','Q',3,uint8_t(host_),uint8_t(limit_)};
        for (int shift = 56; shift >= 0; shift -= 8) bytes.push_back(uint8_t(sequence_ >> shift));
        bytes.insert(bytes.end(), connection_.begin(), connection_.end());
        return bytes;
    }
private:
    void ApplyQueued(Clock::time_point now) {
        if (now < earliest_) return;
        if (*queued_ != limit_) earliest_ = now + std::chrono::milliseconds(500);
        limit_ = *queued_;
        queued_.reset();
    }
    std::optional<QualityLimit> queued_, upgrade_;
    Clock::time_point upgradeAt_{};
    bool host_, pending_ = false, supported_ = false;
    std::string connection_;
    QualityLimit limit_ = QualityLimit::Auto;
    uint64_t sequence_ = 0;
    Clock::time_point next_{}, earliest_{};
};
}

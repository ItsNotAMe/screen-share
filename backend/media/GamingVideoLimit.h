#pragma once
#include "SenderVideoStatus.h"
#include "StreamPreferences.h"
#include "ViewerQuality.h"

namespace screenshare::media {
// One per viewer. Under severe congestion a full-size hardware encode can
// exceed its assigned rate even after WebRTC has dropped most frames.
// Reduce pixels temporarily without lowering the transport's probing ceiling.
class GamingVideoLimit {
    using Clock = std::chrono::steady_clock;
    Clock::time_point last_{}, settleUntil_{}, lastUpgrade_{};
    int consecutive_ = 0;
    bool reduced_ = false, retry_ = false;
public:
    static bool Enabled(const StreamPreferences& prefs, int allowance) {
        // Leave room to probe above the recovery threshold. A user-set
        // budget below it must not permanently latch the smaller canvas.
        return prefs.preset == StreamPreset::Gaming && prefs.bitrateMode == SettingMode::Auto &&
            allowance >= 3000000 && !prefs.videoPaused;
    }
    void Observe(const SenderVideoObservation& sample, Clock::time_point sampled,
                 Clock::time_point now, int fps) {
        using namespace std::chrono_literals;
        if (sampled <= last_) return;
        if (sampled - last_ > 2500ms) consecutive_ = 0;
        last_ = sampled;
        if (now - sampled > 2s || !sample.targetVideoBps || !sample.encodedFps) {
            consecutive_ = 0;
            return;
        }
        const double target = *sample.targetVideoBps;
        const bool clean = sample.lossFraction == 0 && sample.limitingReason == VideoLimitReason::None;
        if (sampled < settleUntil_) {
            // A cold encoder can temporarily depress the target. Count recovery
            // during the first hold only if both estimates already cover the
            // full 720p budget. Never shorten backoff after a failed upgrade.
            constexpr int ceiling = QualityTierFor(QualityLimit::P720)->videoBpsAt60;
            if (!reduced_ || retry_ || !clean || target < ceiling || sample.availableOutgoingBps.value_or(0) < ceiling) {
                consecutive_ = 0;
                return;
            }
        }
        // Require real traffic above target as well as lost cadence. A
        // static desktop, one bad second or CPU load alone is insufficient.
        const bool overloaded = target < 1500000 && *sample.encodedFps < fps * 0.7 &&
            sample.payloadBps.value_or(0) > std::max(300000.0, target);
        // A smaller encode can reach full cadence even while the uplink
        // is saturated. Wait for probing headroom before requesting a
        // larger keyframe, then let its burst clear before reacting again.
        const bool recovered = sample.availableOutgoingBps.value_or(target) >= 2500000 &&
            target >= 1600000;
        consecutive_ = (reduced_ ? recovered : overloaded) ? consecutive_ + 1 : 0;
        // Two low targets during startup can reflect CPU contention while
        // opening the encoder. If WebRTC reports neither a bandwidth limit
        // nor packet loss, confirm with one more sample before resizing.
        if (consecutive_ >= (reduced_ || clean ? 3 : 2)) {
            reduced_ = !reduced_;
            if (reduced_) {
                // A failed upgrade costs another keyframe. Back off when
                // the path cannot sustain a recent return to full size.
                retry_ = lastUpgrade_ != Clock::time_point{} && now - lastUpgrade_ < 15s;
                settleUntil_ = now + (retry_ ? 15s : 6s);
            } else {
                lastUpgrade_ = now;
                settleUntil_ = now + 4s;
            }
            consecutive_ = 0;
        }
    }
    QualityLimit Limit(QualityLimit requested) const {
        const auto* tier = QualityTierFor(requested);
        return reduced_ && (!tier || tier->height > 720) ? QualityLimit::P720 : requested;
    }
};
}

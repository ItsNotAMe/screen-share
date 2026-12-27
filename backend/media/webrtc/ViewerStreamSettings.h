#pragma once
#include "CaptureVideoSource.h"
#include "api/rtp_sender_interface.h"
#include "api/transport/bitrate_settings.h"
#include <chrono>

namespace screenshare::media {
// Before the first quality request, reserve the same share as a pending
// viewer. Only seed a new transport. Later changes must retain its estimate.
inline webrtc::BitrateSettings InitialViewerTransport(const StreamPreferences& preferences, size_t viewers) {
    const int allowance = AllocateViewerVideo(preferences, viewers);
    webrtc::BitrateSettings transport;
    transport.max_bitrate_bps = allowance + kViewerAudioAllowanceBps;
    if (allowance > 0) {
        const int initial = ValidateStreamPreferences(preferences).initialVideoBitrateBps;
        transport.start_bitrate_bps = std::min(allowance, initial) + kViewerAudioAllowanceBps;
    }
    return transport;
}

// The viewer may only reduce its own share of the sender's budget. Keep
// half of the tier budget for spatial detail and scale the rest with FPS.
inline int ViewerVideoAllowance(const StreamPreferences& preferences, size_t viewers,
                               QualityLimit requested, QualityLimit maximum) {
    const int budget = AllocateViewerVideo(preferences, viewers);
    const auto* tier = QualityTierFor(EffectiveQuality(requested, maximum));
    if (!tier) return budget;
    const int fps = std::min(preferences.fps, kMaxEncodedFps);
    const int ceiling = int(int64_t(tier->videoBpsAt60) * (60 + fps) / 120);
    return std::min(budget, ceiling);
}

// Coordinator thread only; one instance per viewer generation. Revision success
// means RTP parameters accepted and source settings queued. Source statistics
// separately identify the revision observed while processing frames.
class ViewerStreamSettings final {
public:
    using Clock = std::chrono::steady_clock;
    // Poll on the coordinator tick. Refresh RTP parameters on each attempt;
    // a newer request supersedes any backoff immediately. Three attempts cap
    // recovery work and keep permanent rejection visible to the caller.
    std::optional<SettingsApplyError> Update(webrtc::RtpSenderInterface& sender, CaptureVideoSource& source,
        const StreamPreferences& preferences, uint64_t revision, Clock::time_point now,
        std::optional<int> videoAllowance = {}) {
        if (revision != attemptedRevision_ || videoAllowance != attemptedAllowance_ || attempts_ == 0) {
            attemptedRevision_ = revision;
            attemptedAllowance_ = videoAllowance;
            attempts_ = 0;
            pending_ = true;
            retryAt_ = now;
        }
        if (!pending_ || now < retryAt_) return {};
        // A viewer can change its cap while the host settings stay at the
        // same revision. Never reconfigure the shared capture for this.
        const auto error = revision && revision == revision_ && videoAllowance && source.requestedRevision() == revision
            ? ApplyAllowance(sender, *videoAllowance)
            : Apply(sender, source, preferences, revision, videoAllowance);
        ++attempts_;
        pending_ = error == SettingsApplyError::SenderRejected && attempts_ < 3;
        retryAt_ = now + std::chrono::milliseconds(250);
        return error;
    }
    bool pending() const noexcept { return pending_; }
    SettingsApplyError Apply(webrtc::RtpSenderInterface& sender, CaptureVideoSource& source,
                             const StreamPreferences& preferences, uint64_t revision, std::optional<int> videoAllowance = {}) {
        StreamLimits limits{};
        try { limits = ValidateStreamPreferences(preferences); }
        catch (const std::invalid_argument&) { return SettingsApplyError::Invalid; }
        if (videoAllowance && (*videoAllowance < 0 || *videoAllowance > limits.maxVideoBitrateBps)) return SettingsApplyError::Invalid;
        if (!revision || revision <= revision_ || revision <= source.requestedRevision())
            return SettingsApplyError::StaleRevision;
        auto parameters = sender.GetParameters();
        if (parameters.encodings.size() != 1) return SettingsApplyError::UnsupportedTopology;
        auto applied = preferences;
        applied.fps = std::min(applied.fps, kMaxEncodedFps);
        auto& encoding = parameters.encodings[0];
        const auto allowance = videoAllowance.value_or(limits.maxVideoBitrateBps);
        SetAllowance(encoding, allowance);
        encoding.max_framerate = applied.fps;
        encoding.scale_resolution_down_by.reset();
        encoding.scale_resolution_down_to.reset();
        switch (limits.degradation) {
        case StreamDegradation::Disabled:
            parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE_AND_RESOLUTION; break;
        case StreamDegradation::MaintainFps:
            parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE; break;
        case StreamDegradation::MaintainResolution:
            parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_RESOLUTION; break;
        case StreamDegradation::Balanced:
            parameters.degradation_preference = webrtc::DegradationPreference::BALANCED; break;
        }
        if (!sender.SetParameters(parameters).ok()) return SettingsApplyError::SenderRejected;
        source.Configure(applied, revision);
        revision_ = revision;
        maximumVideoBitrateBps_ = limits.maxVideoBitrateBps;
        appliedVideoBitrateBps_ = allowance;
        preferences_ = applied;
        return SettingsApplyError::None;
    }
    uint64_t revision() const noexcept { return revision_; }
    int appliedVideoBitrateBps() const noexcept { return appliedVideoBitrateBps_; }
    const std::optional<StreamPreferences>& preferences() const noexcept { return preferences_; }
private:
    static void SetAllowance(webrtc::RtpEncodingParameters& encoding, int allowance) {
        encoding.active = allowance != 0;
        encoding.max_bitrate_bps = std::max(1000, allowance);
        encoding.min_bitrate_bps.reset();
    }
    SettingsApplyError ApplyAllowance(webrtc::RtpSenderInterface& sender, int allowance) {
        if (allowance < 0 || allowance > maximumVideoBitrateBps_) return SettingsApplyError::Invalid;
        auto parameters = sender.GetParameters();
        if (parameters.encodings.size() != 1) return SettingsApplyError::UnsupportedTopology;
        SetAllowance(parameters.encodings.front(), allowance);
        if (!sender.SetParameters(parameters).ok()) return SettingsApplyError::SenderRejected;
        appliedVideoBitrateBps_ = allowance;
        return SettingsApplyError::None;
    }
    int maximumVideoBitrateBps_ = 0;
    std::optional<int> attemptedAllowance_;
    uint64_t attemptedRevision_ = 0;
    unsigned attempts_ = 0;
    bool pending_ = false;
    Clock::time_point retryAt_{};
    uint64_t revision_ = 0;
    int appliedVideoBitrateBps_ = 0;
    std::optional<StreamPreferences> preferences_;
};
}

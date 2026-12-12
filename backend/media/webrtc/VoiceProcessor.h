#pragma once
#include "media/audio/RoomEchoReference.h"
#include "media/audio/NoiseSuppression.h"
#include "api/audio/builtin_audio_processing_builder.h"
#include "api/environment/environment_factory.h"
#include <stdexcept>

namespace screenshare::media {
// One per opened microphone. Keep the local preview and outgoing speech on
// the same 10 ms mono path, including the headset noise suppression level.
class VoiceProcessor final {
    webrtc::scoped_refptr<webrtc::AudioProcessing> processor_;
    NoiseSuppression level_;
    static webrtc::AudioProcessing::Config Config(NoiseSuppression level) {
        using NS = webrtc::AudioProcessing::Config::NoiseSuppression;
        webrtc::AudioProcessing::Config config;
        config.high_pass_filter.enabled = true;
        config.echo_canceller.enabled = true;
        config.noise_suppression.enabled = level != NoiseSuppression::Off;
        switch (level) {
        case NoiseSuppression::Off: break;
        case NoiseSuppression::Low: config.noise_suppression.level = NS::kLow; break;
        case NoiseSuppression::Moderate: config.noise_suppression.level = NS::kModerate; break;
        case NoiseSuppression::High: config.noise_suppression.level = NS::kHigh; break;
        case NoiseSuppression::VeryHigh: config.noise_suppression.level = NS::kVeryHigh; break;
        }
        return config;
    }
public:
    explicit VoiceProcessor(NoiseSuppression level) : level_(level) {
        processor_ = webrtc::BuiltinAudioProcessingBuilder(Config(level)).Build(webrtc::CreateEnvironment());
        if (!processor_ || processor_->Initialize() != 0) throw std::runtime_error("Voice processing failed");
    }
    void SetNoiseSuppression(NoiseSuppression level) {
        if (level == level_) return;
        processor_->ApplyConfig(Config(level));
        level_ = level;
    }
    RoomEchoReference::Mono Process(const PcmBlock& block, uint32_t delayMs, RoomEchoReference::Mono reference) {
        // The speaker mix goes only to the echo analyser, never to the sender.
        const webrtc::StreamConfig mono(48000, 1);
        RoomEchoReference::Mono input;
        for (size_t i = 0; i < input.size(); ++i) input[i] = int16_t((int(block[2*i]) + block[2*i+1]) / 2);
        if (processor_->ProcessReverseStream(reference.data(), mono, mono, reference.data()) != 0 ||
            processor_->set_stream_delay_ms(int(delayMs)) != 0 ||
            processor_->ProcessStream(input.data(), mono, mono, input.data()) != 0)
            throw std::runtime_error("Voice processing failed");
        return input;
    }
};
}

#include "MicrophoneTest.h"
#include "VoiceProcessor.h"
#include "api/audio_codecs/opus/audio_decoder_opus.h"
#include "api/audio_codecs/opus/audio_encoder_opus.h"
#include "rtc_base/buffer.h"
#include <algorithm>
#include <chrono>
#include <vector>

namespace screenshare::media {
MicrophoneTest::MicrophoneTest(PcmEndpointFactories devices, std::shared_ptr<RoomEchoReference> echo)
    : worker_([this, devices = std::move(devices), echo = std::move(echo)](std::stop_token stop) {
          if (echo) echo->Enable(true);
          const auto result = run(stop, devices, echo.get());
          if (echo) echo->Enable(false);
          phase_ = result;
      }) {}

MicrophoneTest::Phase MicrophoneTest::run(std::stop_token stop, const PcmEndpointFactories& devices, RoomEchoReference* echo) {
    bool playback = false;
    try {
        // Use the room's default Opus format locally. No peer, socket, file or
        // audio feedback loop. Decode each packet before retaining the sample.
        const auto env = webrtc::CreateEnvironment();
        std::vector<webrtc::AudioCodecSpec> specs;
        webrtc::AudioEncoderOpus::AppendSupportedEncoders(&specs);
        const auto& format = specs.at(0).format;
        auto encoder = webrtc::AudioEncoderOpus::MakeAudioEncoder(
            env, webrtc::AudioEncoderOpus::SdpToConfig(format).value(), {.payload_type = 111});
        auto decoder = webrtc::AudioDecoderOpus::MakeAudioDecoder(
            env, webrtc::AudioDecoderOpus::SdpToConfig(format).value());
        if (!encoder || !decoder || decoder->Channels() != 1) return Phase::InputError;

        constexpr int count = Seconds * 100;
        std::vector<int16_t> sample(count * 480);
        size_t used = 0;
        VoiceProcessor processor;
        if (stop.stop_requested()) return Phase::Done;
        auto mic = devices.capture();
        if (!mic) return Phase::InputError;
        mic->Start(stop);
        phase_ = Phase::Recording;
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(Seconds + 1);
        webrtc::Buffer packet;
        PcmBlock block;
        for (int i = 0; i < count; ++i) {
            if (stop.stop_requested()) return Phase::Done;
            if (mic->DeviceChanged() || !mic->Read(block, stop) || mic->DeviceChanged() ||
                std::chrono::steady_clock::now() > limit) return Phase::InputError;
            const auto mono = processor.Process(block, mic->DelayMs(), echo ? echo->Take() : RoomEchoReference::Mono{});
            packet.Clear();
            encoder->Encode(i * 480, mono, &packet);
            if (!packet.empty()) {
                webrtc::AudioDecoder::SpeechType type;
                const int n = decoder->Decode(packet.data(), packet.size(), 48000,
                    (sample.size() - used) * sizeof(int16_t), sample.data() + used, &type);
                if (n <= 0) return Phase::InputError;
                int peak = 0;
                for (int j = 0; j < n; ++j) peak = std::max(peak, std::abs(int(sample[used + j])));
                if (peak > peak_) peak_ = peak;
                used += n;
            }
            blocks_ = i + 1;
        }
        mic.reset();
        if (used != sample.size()) return Phase::InputError;
        if (stop.stop_requested()) return Phase::Done;
        if (std::none_of(sample.begin(), sample.end(), [](int v) { return std::abs(v) > 100; }))
            return Phase::NoSignal;
        playback = true;
        auto output = devices.playout();
        if (!output) return Phase::OutputError;
        output->Start();
        blocks_ = 0;
        phase_ = Phase::Playing;
        // Drain the final queued samples before closing the WASAPI client.
        const int tail = std::min(20u, (output->BufferFrames() + 479) / 480);
        for (int i = 0; i < count + tail && !stop.stop_requested(); ++i) {
            if (output->DeviceChanged()) return Phase::OutputError;
            int peak = 0;
            for (int j = 0; j < 480; ++j) {
                const auto value = i < count ? sample[i * 480 + j] : 0;
                block[2*j] = block[2*j+1] = int16_t(value);
                peak = std::max(peak, std::abs(value));
            }
            if (peak > peak_) peak_ = peak;
            output->Write(block, stop);
            blocks_ = std::min(i + 1, count);
        }
        return Phase::Done;
    } catch (...) {
        return playback ? Phase::OutputError : Phase::InputError;
    }
}
} // namespace screenshare::media

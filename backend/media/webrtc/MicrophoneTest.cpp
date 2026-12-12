#include "MicrophoneTest.h"
#include "VoiceProcessor.h"
#include "api/audio_codecs/opus/audio_decoder_opus.h"
#include "api/audio_codecs/opus/audio_encoder_opus.h"
#include "rtc_base/buffer.h"
#include <algorithm>
#include <vector>

namespace screenshare::media {
MicrophoneTest::MicrophoneTest(PcmEndpointFactories devices, std::shared_ptr<RoomEchoReference> echo,
                               NoiseSuppression suppression)
    : suppression_(suppression),
      worker_([this, devices = std::move(devices), echo = echo ? std::move(echo) : std::make_shared<RoomEchoReference>()]
              (std::stop_token stop) {
          echo->EnableMonitor(true);
          const auto result = run(stop, devices, *echo);
          echo->EnableMonitor(false);
          phase_ = result;
      }) {}

MicrophoneTest::Phase MicrophoneTest::run(std::stop_token stop, const PcmEndpointFactories& devices, RoomEchoReference& echo) {
    auto failure = Phase::InputError;
    try {
        // Use the room's mono Opus format locally. Each decoded packet goes
        // straight to the selected voice output, without a file or peer.
        const auto env = webrtc::CreateEnvironment();
        std::vector<webrtc::AudioCodecSpec> specs;
        webrtc::AudioEncoderOpus::AppendSupportedEncoders(&specs);
        const auto& format = specs.at(0).format;
        auto encoder = webrtc::AudioEncoderOpus::MakeAudioEncoder(
            env, webrtc::AudioEncoderOpus::SdpToConfig(format).value(), {.payload_type = 111});
        auto decoder = webrtc::AudioDecoderOpus::MakeAudioDecoder(
            env, webrtc::AudioDecoderOpus::SdpToConfig(format).value());
        if (!encoder || !decoder || decoder->Channels() != 1) return Phase::InputError;
        VoiceProcessor processor(suppression_.load());
        if (stop.stop_requested()) return Phase::Done;
        failure = Phase::OutputError;
        auto output = devices.playout();
        if (!output) return failure;
        output->Start();
        if (stop.stop_requested()) return Phase::Done;
        failure = Phase::InputError;
        auto mic = devices.capture();
        if (!mic) return failure;
        mic->Start(stop);
        phase_ = Phase::Monitoring;

        webrtc::Buffer packet;
        std::array<int16_t, 960> decoded;
        PcmBlock block;
        for (uint32_t timestamp = 0; !stop.stop_requested(); timestamp += 480) {
            failure = Phase::InputError;
            if (mic->DeviceChanged()) return failure;
            if (!mic->Read(block, stop)) return stop.stop_requested() ? Phase::Done : failure;
            if (mic->DeviceChanged()) return failure;
            processor.SetNoiseSuppression(suppression_.load());
            // Match the actual call's echo reference. Feeding the monitored
            // mic back as far-end speech causes AEC to suppress our own voice.
            const auto mono = processor.Process(block, mic->DelayMs(), echo.Take());
            packet.Clear();
            encoder->Encode(timestamp, mono, &packet);
            if (packet.empty()) continue;
            webrtc::AudioDecoder::SpeechType type;
            const int n = decoder->Decode(packet.data(), packet.size(), 48000, sizeof(decoded), decoded.data(), &type);
            if (n <= 0 || n % 480) return failure;
            failure = Phase::OutputError;
            for (int offset = 0; offset < n && !stop.stop_requested(); offset += 480) {
                if (output->DeviceChanged()) return failure;
                int peak = 0;
                for (int j = 0; j < 480; ++j) {
                    const auto value = decoded[offset+j];
                    block[2*j] = block[2*j+1] = value;
                    peak = std::max(peak, std::abs(int(value)));
                }
                if (peak > peak_) peak_ = peak;
                output->Write(block, stop);
            }
        }
        return mic->DeviceChanged() ? Phase::InputError : Phase::Done;
    } catch (...) {
        return failure;
    }
}
} // namespace screenshare::media

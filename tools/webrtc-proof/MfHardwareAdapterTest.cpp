#include "media/webrtc/MfHardwareSession.h"
#include "codec/HardwareFrameWait.h"
#include "media/webrtc/MfVideoEncoderFactory.h"
#include "api/environment/environment_factory.h"
#include "api/video/i420_buffer.h"
#include <condition_variable>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
struct Events : screenshare::media::MfHardwareSession {
    using MfHardwareSession::MfHardwareSession;
    std::atomic<bool> omitOutput{false};
    std::atomic<unsigned> polls{0};
    std::vector<screenshare::EncodedPacket> PollOutput(screenshare::H264StreamEncoder& encoder) override {
        ++polls;
        auto packets = encoder.PollHardwareOutput();
        if (omitOutput) packets.clear();
        return packets;
    }
};
class Sink : public webrtc::EncodedImageCallback {
public:
    Result OnEncodedImage(const webrtc::EncodedImage& image, const webrtc::CodecSpecificInfo*) override {
        std::lock_guard lock(mutex);
        last = image; ++count; changed.notify_all();
        return Result(Result::OK);
    }
    void OnFrameDropped(uint32_t, int, bool) override {
        std::lock_guard lock(mutex); ++dropped; changed.notify_all();
    }
    void WaitDropped(unsigned expected) {
        std::unique_lock lock(mutex);
        Require(changed.wait_for(lock, std::chrono::seconds(3), [&] { return dropped >= expected; }), "Retired frame drop timeout");
    }
    void Wait(unsigned expected) {
        std::unique_lock lock(mutex);
        Require(changed.wait_for(lock, std::chrono::seconds(3), [&] { return count >= expected; }), "Hardware/fallback callback timeout");
    }
    std::mutex mutex;
    std::condition_variable changed;
    webrtc::EncodedImage last;
    unsigned count = 0;
    unsigned dropped = 0;
};
void Run(bool highResolution) {
    using namespace screenshare::media;
    auto device = std::make_shared<D3dVideoDevice>();
    std::vector<uint8_t> pixels(640 * 360 * 3 / 2, 128);
    std::fill_n(pixels.begin(), 640 * 360, uint8_t(80));
    auto original = device->UploadNv12(640, 360, pixels);
    // Legacy now uses the same one-submission deadline as the v2 adapter.
    // Every call must return its own completed frame, including after restart;
    // the former asynchronous queue returned empty/older packets here.
    {
        screenshare::H264StreamEncoder legacy;
        screenshare::H264StreamEncoderConfig config;
        config.width = 640; config.height = 360; config.fps = 60;
        config.backend = screenshare::H264StreamEncoderBackend::Hardware;
        config.d3dDevice = device->device();
        for (int cycle = 0; cycle < 2; ++cycle) {
            legacy.Start(config);
            for (int frame = 0; frame < 8; ++frame) {
                if (frame == 4) Require(legacy.TryUpdateBitrate(6'000'000) && legacy.RequestKeyframe(),
                    "Legacy bitrate/keyframe request failed");
                const auto packets = legacy.EncodeFrame(original->RetainedNv12());
                Require(packets.size() == 1 && packets.front().timestamp100ns == frame * (10'000'000 / 60),
                    "Legacy hardware retained output or returned a stale frame");
                Require(!packets.front().bytes.empty() && packets.front().senderQpc100ns > 0 &&
                    legacy.queuedInputCount() == 0, "Legacy output lost bytes/timestamp or queued input");
                if (frame == 4) Require(packets.front().isKeyframe, "Legacy keyframe recovery failed");
            }
            Require(legacy.Drain().empty(), "Legacy retained unexpected output at drain");
            legacy.Stop();
        }
        Require(device->readbackCount() == 0, "Legacy hardware used CPU readback");
    }
    // Cancel as soon as Media Foundation accepts a real GPU texture.
    // Release must not flush the transform while it still owns the frame.
    {
        screenshare::H264StreamEncoder hardware;
        screenshare::H264StreamEncoderConfig config;
        config.backend = screenshare::H264StreamEncoderBackend::Hardware;
        config.externalHardwareScheduling = true;
        config.d3dDevice = device->device();
        // Cross the multimedia queue threshold on the same encoder. Cancelling
        // a scheduled transform must still allow an ordinary restart and vice versa.
        auto large = highResolution ? device->UploadNv12(2560, 1440, std::vector<uint8_t>(2560 * 1440 * 3 / 2, 128)) : original;
        for (const auto& input : {original, large, original, large}) {
            config.width = input->width();
            config.height = input->height();
            config.levelIdc = input->height() > 1080 ? 52 : 0;
            hardware.Start(config);
            bool submitted = false, cancelled = false;
            size_t outputs = 0;
            try {
                screenshare::WaitForHardwareFrame(0, [&] {
                    auto packets = hardware.PollHardwareOutput();
                    outputs += packets.size();
                    return packets;
                }, [&] {
                    submitted = hardware.TrySubmitHardwareFrame(input->RetainedNv12(), 0);
                    return submitted;
                }, [&] { return submitted; });
            } catch (const screenshare::HardwareFrameCancelled&) { cancelled = true; }
            Require(cancelled && outputs == 1, "Cancellation abandoned an accepted hardware frame");
            hardware.Stop();
        }
    }
    // A later upload must never mutate a frame retained by another viewer.
    std::fill_n(pixels.begin(), 640 * 360, uint8_t(170));
    // The production GPU scaler's output must remain native all the way into MF.
    auto larger = device->UploadNv12(1280, 720, std::vector<uint8_t>(1280 * 720 * 3 / 2, 128));
    auto newer = larger->Scale(640, 360, 0, 0, 640, 360);
    Require(newer && device->readbackCount() == 0, "GPU scale before encoding used readback");
    auto a = std::async(std::launch::async, [&] { return original->ToI420(); });
    auto b = std::async(std::launch::async, [&] { return original->ToI420(); });
    auto first = a.get(); auto second = b.get();
    Require(first && second && first.get() == second.get() && first->DataY()[0] == 80,
        "GPU frame was overwritten or concurrent readback was not cached");
    Require(device->readbackCount() == 1, "GPU fallback performed duplicate readbacks");
    auto events = std::make_shared<Events>(device);
    MfVideoEncoderFactory factory(events);
    auto encoder = factory.Create(webrtc::CreateEnvironment(), factory.GetSupportedFormats().front());
    Sink sink;
    struct Cleanup { webrtc::VideoEncoder& value; ~Cleanup() { value.Release(); } } cleanup{*encoder};
    webrtc::VideoCodec codec;
    codec.codecType = webrtc::kVideoCodecH264; codec.width = 640; codec.height = 360;
    codec.maxFramerate = 60; codec.startBitrate = 1000;
    const webrtc::VideoEncoder::Settings settings(webrtc::VideoEncoder::Capabilities(false), 2, 1200);
    Require(encoder->InitEncode(&codec, settings) == 0 && encoder->GetEncoderInfo().is_hardware_accelerated,
        "Hardware initialization/probe failed");
    encoder->RegisterEncodeCompleteCallback(&sink);
    // Startup estimates can change while the first 4K frame is waiting.
    // Another transform probe would block the first visible frame again.
    const auto startupPolls = events->polls.load();
    webrtc::VideoBitrateAllocation startup;
    startup.SetBitrate(0, 0, 600'000);
    for (const double fps : {47.0, 53.0, 60.0}) encoder->SetRates({startup, fps});
    Require(events->polls == startupPolls && !events->quarantined,
        "Transient startup cadence restarted the hardware encoder");
    auto frame = webrtc::VideoFrame::Builder().set_video_frame_buffer(newer).set_rtp_timestamp(77).build();
    Require(encoder->Encode(frame, nullptr) == 0, "Hardware input rejected");
    sink.Wait(1);
    Require(events->hardwareFrames == 1 && device->readbackCount() == 1, "Hardware used CPU fallback");
    const auto firstPolls = events->polls.load();
    for (const double fps : {52.0, 57.0, 60.0}) encoder->SetRates({startup, fps});
    Require(events->polls == firstPolls, "Cadence jitter after the first IDR reopened hardware");
    webrtc::VideoBitrateAllocation zero;
    encoder->SetRates({zero, 0});
    Require(encoder->Encode(frame, nullptr) == 0, "Suspended hardware input failed");
    webrtc::VideoBitrateAllocation reduced;
    reduced.SetBitrate(0, 0, 400'000);
    encoder->SetRates({reduced, 60});
    Require(sink.count == 1 && events->hardwareFrames == 1, "Zero rate still submitted hardware video");
    // Drain real events but withhold output from the adapter. It must time out,
    // quarantine and re-encode this retained GPU frame in software with an IDR.
    events->omitOutput = true;
    frame.set_rtp_timestamp(88);
    const auto before = std::chrono::steady_clock::now();
    Require(encoder->Encode(frame, nullptr) == 0, "Failure test input rejected");
    sink.Wait(2);
    Require(std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(500), "Missing-output deadline was bypassed");
    Require(events->quarantined && events->softwareFallbacks == 1 && !encoder->GetEncoderInfo().is_hardware_accelerated,
        "Hardware failure did not enter quarantined software fallback");
    Require(sink.last.RtpTimestamp() == 88 && sink.last._frameType == webrtc::VideoFrameType::kVideoFrameKey,
        "Fallback lost timestamp or IDR recovery");
    Require(device->readbackCount() == 2, "GPU software fallback did not read back exactly once");
    encoder->Release();
    const auto polls = events->polls.load();
    Require(encoder->InitEncode(&codec, settings) == 0 && !encoder->GetEncoderInfo().is_hardware_accelerated,
        "Reset retried quarantined hardware");
    encoder->RegisterEncodeCompleteCallback(&sink);
    frame.set_rtp_timestamp(99);
    Require(encoder->Encode(frame, nullptr) == 0, "Software reset input failed");
    sink.Wait(3);
    encoder->Release();
    Require(events->polls == polls, "Quarantined hardware received more polls");
    // Cancellation interrupts the polling loop without marking a healthy GPU bad.
    auto cancellableEvents = std::make_shared<Events>(device);
    MfVideoEncoderFactory cancellableFactory(cancellableEvents);
    auto cancellable = cancellableFactory.Create(webrtc::CreateEnvironment(), cancellableFactory.GetSupportedFormats().front());
    Require(cancellable->InitEncode(&codec, settings) == 0 && cancellable->GetEncoderInfo().is_hardware_accelerated,
        "Cancellation hardware probe failed");
    cancellable->RegisterEncodeCompleteCallback(&sink);
    cancellableEvents->omitOutput = true;
    const auto initialPolls = cancellableEvents->polls.load();
    Require(cancellable->Encode(frame, nullptr) == 0, "Cancellation frame rejected");
    const auto waitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (cancellableEvents->polls <= initialPolls + 2 && std::chrono::steady_clock::now() < waitDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(cancellableEvents->polls > initialPolls + 2, "Cancellation never reached output wait");
    const auto stopStart = std::chrono::steady_clock::now();
    cancellable->Release();
    Require(std::chrono::steady_clock::now() - stopStart < std::chrono::milliseconds(300) && !cancellableEvents->quarantined,
        "Cancellation waited for deadline or quarantined hardware");
    Require(sink.count == 3, "Retired hardware frame delivered a callback");
    // Device retirement differs from a transform stall: old textures cannot be
    // read back for fallback. Both viewers must accept a fresh device afterwards.
    auto retired = std::make_shared<MfHardwareSession>(device);
    MfVideoEncoderFactory recoveryFactory(retired);
    auto replacement = std::make_shared<D3dVideoDevice>();
    auto fresh = replacement->UploadNv12(640, 360, pixels);
    std::vector<std::unique_ptr<webrtc::VideoEncoder>> viewers;
    for (int i = 0; i < 2; ++i) {
        auto viewer = recoveryFactory.Create(webrtc::CreateEnvironment(), recoveryFactory.GetSupportedFormats().front());
        Require(viewer->InitEncode(&codec, settings) == 0, "Recovery viewer initialization failed");
        viewer->RegisterEncodeCompleteCallback(&sink);
        viewers.push_back(std::move(viewer));
    }
    retired->RetireDevice();
    const auto readbacksBeforeRetirement = device->readbackCount();
    unsigned expectedDrops = sink.dropped;
    unsigned expectedOutputs = sink.count;
    for (auto& viewer : viewers) {
        frame.set_rtp_timestamp(101);
        Require(viewer->Encode(frame, nullptr) == 0, "Retired input failed synchronously");
        sink.WaitDropped(++expectedDrops);
        auto replacementFrame = webrtc::VideoFrame::Builder().set_video_frame_buffer(fresh).set_rtp_timestamp(102).build();
        Require(viewer->Encode(replacementFrame, nullptr) == 0, "Fresh device input rejected");
        sink.Wait(++expectedOutputs);
        Require(sink.last.RtpTimestamp() == 102 && sink.last._frameType == webrtc::VideoFrameType::kVideoFrameKey,
            "Recovery did not preserve fresh timestamp/IDR");
        Require(!viewer->GetEncoderInfo().is_hardware_accelerated, "Retired hardware was reused");
    }
    Require(device->readbackCount() == readbacksBeforeRetirement, "Read back a retired device texture");
    Require(replacement->readbackCount() == 1, "Fresh frame readback was not shared between viewers");
    replacement->Retire();
    auto thirdDevice = std::make_shared<D3dVideoDevice>();
    auto thirdFrame = thirdDevice->UploadNv12(640, 360, pixels);
    for (auto& viewer : viewers) {
        auto stale = webrtc::VideoFrame::Builder().set_video_frame_buffer(fresh).set_rtp_timestamp(103).build();
        Require(viewer->Encode(stale, nullptr) == 0, "Later retired generation input failed");
        sink.WaitDropped(++expectedDrops);
        auto next = webrtc::VideoFrame::Builder().set_video_frame_buffer(thirdFrame).set_rtp_timestamp(104).build();
        Require(viewer->Encode(next, nullptr) == 0, "Third generation rejected");
        sink.Wait(++expectedOutputs);
        Require(sink.last.RtpTimestamp() == 104 && sink.last._frameType == webrtc::VideoFrameType::kVideoFrameKey,
            "Later generation did not resume with IDR");
        viewer->Release();
    }
    Require(!fresh->ToI420() && replacement->readbackCount() == 1, "Retired generation exposed cached/readback pixels");
    std::cout << "Hardware fallback, quarantine, retained textures and cached CPU conversion passed; readback_us="
              << device->readbackMicroseconds() << '\n';
    // Isolate the frame lifetime proof from factory/session ownership.
    auto heldDevice = std::make_shared<D3dVideoDevice>();
    std::weak_ptr<D3dVideoDevice> heldLifetime = heldDevice;
    auto held = heldDevice->UploadNv12(640, 360, pixels);
    heldDevice.reset();
    Require(!heldLifetime.expired() && held->ToI420(), "Frame did not retain its GPU owner");
    held = nullptr;
    Require(heldLifetime.expired(), "Released frame retained its GPU owner thread");
}
}
void ReadbackReuse() {
    using namespace screenshare::media;
    auto device = std::make_shared<D3dVideoDevice>();
    std::vector<webrtc::scoped_refptr<webrtc::I420BufferInterface>> retained;
    for (unsigned i = 0; i < 12; ++i) {
        std::vector<uint8_t> pixels(640 * 360 * 3 / 2, 128);
        std::fill_n(pixels.begin(), 640 * 360, uint8_t(40 + i));
        auto frame = device->UploadNv12(640, 360, pixels);
        retained.push_back(frame->ToI420());
        Require(bool(retained.back()), "Readback failed");
    }
    Require(device->readbackCount() == 12 && device->readbackStagingAllocations() == 1,
        "Same-size readback allocates staging resources per frame");
    for (unsigned i = 0; i < retained.size(); ++i)
        Require(retained[i]->DataY()[0] == 40 + i && retained[i]->DataU()[0] == 128,
            "Reusing scratch texture overwrote retained pixels");
    for (int width : {320, 640}) {
        const int height = width * 9 / 16;
        std::vector<uint8_t> pixels(size_t(width) * height * 3 / 2, 128);
        Require(bool(device->UploadNv12(width, height, pixels)->ToI420()), "Resized readback failed");
    }
    Require(device->readbackStagingAllocations() == 3, "Readback size replacement is not bounded");
    std::cout << "Readback scratch reuse, size replacement and immutable pixel ownership passed.\n";
}
int main(int argc, char** argv) {
    try { ReadbackReuse(); Run(argc > 1 && std::string_view(argv[1]) == "--high-resolution"); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

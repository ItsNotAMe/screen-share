#pragma once
#include "api/RoomSession.h"
#include "media/HostMediaSession.h"
#include "MediaEngine.h"
#include "EncoderRetirement.h"
#include "MediaPeer.h"
#include "CaptureVideoSource.h"
#include "media/audio/SwitchablePcmCapture.h"
#include "media/audio/PlaybackControl.h"
#include "PcmAudioDeviceModule.h"
#include <atomic>

namespace screenshare::media {
class CaptureSwitchControl;
// Private native composition boundary. Factories run on signaling/capture owners,
// respectively. Delivery runs on each viewer's capture worker. Shared sinks and
// dependencies are retained until joined shutdown; UI presentation must enqueue.
struct NativeRoomRuntimeOptions {
    std::function<std::unique_ptr<MediaEngine>()> engine;
    std::function<bool()> engineReady; // Optional first-capture-device barrier.
    CaptureSession::Factory capture;
    // Requested capture FPS for the current viewers. Zero permits idle health
    // sampling. The capture owner also applies the selected source's own cap.
    std::shared_ptr<std::atomic<int>> captureDemand;
    std::shared_ptr<std::atomic<bool>> hdrDemand;
    CaptureSelection initialCapture;
    std::function<CaptureSession::Factory(CaptureSelection)> captureForSelection;
    std::shared_ptr<CaptureSwitchControl> captureSwitch;
    std::shared_ptr<AudioSwitchControl> audioSwitch;
    std::function<AudioSwitchControl::Factory(AudioSelection)> audioForSelection;
    std::shared_ptr<PlaybackControl> playback;
    std::function<PlaybackControl::Factory(PlaybackSelection)> playbackForSelection;
    std::function<void(CaptureVideoSource&, const CaptureSample&)> deliver;
    std::shared_ptr<webrtc::VideoSinkInterface<webrtc::VideoFrame>> frames;
    // Absent means host control is unavailable, never implicit OS injection.
    std::shared_ptr<input::Sink> inputSink;
    // Control/input-state only; runtime exclusively owns the telemetry observer.
    std::function<void(const std::string&, webrtc::scoped_refptr<webrtc::DataChannelInterface>)> channel;
    StreamPreferences preferences;
    std::shared_ptr<PresentationTelemetry> presentation;
    std::shared_ptr<ViewerQuality> viewerQuality;
    std::function<CodecPipelineStatus()> codecStatus;
    webrtc::PeerConnectionInterface::RTCConfiguration connection;
    std::shared_ptr<DiagnosticHistory> diagnostics;
    std::shared_ptr<PcmAudioDiagnostics> audioDiagnostics;
    std::shared_ptr<EncoderRetirement> encoderRetirement = std::make_shared<EncoderRetirement>();
};
std::unique_ptr<v2::RoomRuntime> CreateNativeRoomRuntime(
    v2::RoomIdentity, v2::RoomSend, NativeRoomRuntimeOptions);
}

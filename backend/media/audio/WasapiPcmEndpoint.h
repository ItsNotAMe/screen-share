#pragma once
#include "media/audio/PcmAudioEndpoint.h"
#include "audio/WasapiCapture.h"

namespace screenshare::media {
PcmEndpointFactories WasapiPcmEndpoints(AudioCaptureConfig capture, std::wstring playbackDeviceId = {});
// Expose microphone route changes to voice instead of following them automatically.
PcmEndpointFactories WasapiVoiceEndpoints(std::wstring microphone = {}, std::wstring output = {});
}

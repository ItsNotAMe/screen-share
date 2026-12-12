#pragma once
#include "audio/WasapiCapture.h"
#include "shared/RoomProfile.h"
#include <QCryptographicHash>
#include <functional>

namespace AudioDevices {
using Device = RoomProfile::Device;
using List = std::vector<screenshare::AudioDeviceInfo>;
using Provider = std::function<List(Device)>;

// Keep hardware identifiers and device names out of the saved profile.
inline QByteArray key(const std::wstring& id) {
    if (id.empty()) return {};
    return QCryptographicHash::hash(QString::fromStdWString(id).toUtf8(), QCryptographicHash::Sha256).toHex();
}
inline List enumerate(Device role) {
    using Source = screenshare::AudioCaptureSource;
    return screenshare::WasapiCapture::EnumerateDevices(
        role == Device::Microphone ? Source::Microphone : Source::SystemOutput,
        role == Device::VoiceOutput ? eCommunications : eConsole);
}
inline std::optional<std::wstring> resolve(Device role, const QByteArray& hash, const Provider& list = enumerate) {
    if (hash.isEmpty()) return std::wstring{};
    try {
        for (const auto& item : list(role))
            if (key(item.id) == hash) return item.id;
    } catch (...) {}
    return std::nullopt;
}
}

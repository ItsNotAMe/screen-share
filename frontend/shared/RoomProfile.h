#pragma once
#include <QSettings>
#include <QRect>
#include <optional>
#include <memory>
#include "media/StreamPreferences.h"
#include "media/audio/NoiseSuppression.h"

// Allowlisted local defaults only. No credentials, service/room identity,
// capture handles, process IDs or device IDs are persisted.
class RoomProfile final {
public:
    explicit RoomProfile(const QString& testFile = {});
    QString nickname() const;
    bool saveNickname(const QString&);
    screenshare::media::StreamPreferences streamPreferences() const;
    bool saveStreamPreferences(const screenshare::media::StreamPreferences&);
    struct Playback { int volume = 100; bool muted = false; };
    Playback playback() const;
    bool savePlayback(Playback);
    enum class Device { Microphone, Output, VoiceOutput };
    QByteArray deviceKey(Device) const;
    bool saveDeviceKey(Device, const QByteArray&);
    bool includeAudio() const { return settings_->value("sharing/includeAudio", true).toBool(); }
    bool saveIncludeAudio(bool include) { return saveValue("sharing/includeAudio", include); }
    int shortcut(const QString& action) const { return settings_->value("shortcuts/" + action).toInt(); }
    bool saveShortcut(const QString& action, int keys) { return saveValue("shortcuts/" + action, keys); }
    bool automaticUpdates() const {
        settings_->sync(); // Another window may have opted out before this one closes.
        return settings_->value("updates/automatic", true).toBool();
    }
    bool saveAutomaticUpdates(bool enabled) { return saveValue("updates/automatic", enabled); }
    bool roomSounds() const { return settings_->value("audio/roomSounds", false).toBool(); }
    bool saveRoomSounds(bool enabled) { return saveValue("audio/roomSounds", enabled); }
    bool showVoice() const;
    bool saveShowVoice(bool);
    screenshare::media::NoiseSuppression noiseSuppression() const;
    bool saveNoiseSuppression(screenshare::media::NoiseSuppression);
    QRect playerGeometry() const;
    bool savePlayerGeometry(const QRect&);
    QString decoder() const;
    bool saveDecoder(const QString&);
    static std::optional<QString> normalizeNickname(const QString&);
private:
    bool saveValue(const QString&, const QVariant&);
    std::unique_ptr<QSettings> settings_;
    QString fallbackNickname_;
};

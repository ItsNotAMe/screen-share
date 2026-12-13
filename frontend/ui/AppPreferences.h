#pragma once
#include "shared/RoomProfile.h"
#include "AudioDevices.h"
#include "media/audio/PcmAudioEndpoint.h"
#include <QWidget>
#include <functional>

namespace screenshare::media { class RoomEchoReference; }

class GlobalShortcuts;
class QComboBox;
class QLineEdit;
class QLabel;
class QVBoxLayout;
class QStackedWidget;

// The classic create form and the app-wide sharing defaults use the same values.
struct StreamFields {
    QComboBox *preset, *resolution, *fps, *bitrate;
    void populate(const screenshare::media::StreamPreferences&) const;
    void apply(screenshare::media::StreamPreferences&) const;
};

class AppPreferences final : public QWidget {
  public:
    AppPreferences(QWidget* owner, RoomProfile&, GlobalShortcuts&);
    void openGeneral(bool editName);
    std::function<void()> back;
    std::function<void(const QString&, QLabel*)> nicknameChanged;
    std::function<void(bool)> automaticUpdatesChanged;
    std::function<void(bool)> voiceChanged;
    AudioDevices::Provider listDevices = AudioDevices::enumerate;
    std::function<void(const QByteArray&)> inputChanged;
    std::function<void(const QString&, const QString&)> outputChanged;
    std::function<void(const QString&)> voiceOutputChanged;
    std::function<QString(bool active, bool restore)> micTestActive;
    std::function<void(screenshare::media::NoiseSuppression)> suppressionChanged;
    std::shared_ptr<screenshare::media::RoomEchoReference> micTestEcho;
    std::function<screenshare::media::PcmEndpointFactories(std::wstring, std::wstring)> micTestDevices;

  private:
    QVBoxLayout* page(const QString& title, const QString& icon);
    void general(RoomProfile&);
    void audio(RoomProfile&);
    void sharing(RoomProfile&);
    void shortcuts(GlobalShortcuts&);
    void showError(const QString&);
    QLineEdit* nickname_;
    QStackedWidget* pages_;
    QVBoxLayout* navigation_;
    QLabel* error_;
};

#pragma once

#include "ui/UpdatePackageSelection.h"
#include <QElapsedTimer>
#include <QObject>
#include <QFile>
#include <QTemporaryDir>
#include <memory>

class AppShellWindow;
class QNetworkAccessManager;
class QNetworkReply;

class UpdateManager final : public QObject {
public:
    explicit UpdateManager(AppShellWindow& shell);
    void start();
    void sessionChanged(bool leftByUser);

private:
    friend struct UpdateManagerTestAccess;
    struct UpdateInfo {
        QString version, packageUrl, sha256;
        screenshare::ui::UpdatePackageKind packageKind = screenshare::ui::UpdatePackageKind::PortableZip;
    };
    enum class State { Hidden, Available, Downloading, Ready, Failed, Restarting };

    void checkForUpdates();
    void handleManifestReply(QNetworkReply* reply);
    void offer(const UpdateInfo& update);
    bool busy() const;
    void activate();
    void refresh();
    void downloadUpdate();
    void fail(const QString& message);
    void install();
    bool launchUpdater(const UpdateInfo& update, const QString& packagePath, QString* errorMessage);

    AppShellWindow& shell_;
    QNetworkAccessManager* network_;
    QElapsedTimer lastCheck_;
    bool checking_ = false;
    UpdateInfo update_;
    State state_ = State::Hidden;
    bool scheduled_ = false;
    bool interrupted_ = false;
    int percent_ = 0;
    std::unique_ptr<QTemporaryDir> staging_;
    QFile package_;
};

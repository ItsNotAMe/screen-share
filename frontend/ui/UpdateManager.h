#pragma once

#include "ui/UpdatePackageSelection.h"
#include <QElapsedTimer>
#include <QLockFile>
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
    // False means a verified pending update will restart us before the shell is shown.
    bool start(bool automatic);
    void setAutomatic(bool enabled);
    void installOnExit();
    void sessionChanged(bool leftByUser);

private:
    friend struct UpdateManagerTestAccess;
    struct UpdateInfo {
        QString version, packageUrl, sha256;
        QByteArray manifest;
        screenshare::ui::UpdatePackageKind packageKind = screenshare::ui::UpdatePackageKind::PortableZip;
    };
    enum class State { Hidden, Available, Downloading, Ready, Failed, Restarting };

    void checkForUpdates();
    void handleManifestReply(QNetworkReply* reply);
    static std::optional<UpdateInfo> verifiedOffer(const QByteArray& manifest);
    void offer(const UpdateInfo& update);
    bool canStage();
    bool otherInstanceRunning() const;
    void stageWhenIdle();
    bool savePending();
    bool applyPending(bool restart);
    void discardPending();
    bool busy() const;
    void activate();
    void refresh();
    void downloadUpdate(bool background = false);
    void fail(const QString& message);
    void install();
    bool launchUpdater(const UpdateInfo& update, const QString& packagePath, QString* errorMessage, bool restart = true);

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
    QString cachePath_;
    std::unique_ptr<QLockFile> instance_, owner_;
    QNetworkReply* transfer_ = nullptr;
    bool automatic_ = false;
    bool background_ = false;
};

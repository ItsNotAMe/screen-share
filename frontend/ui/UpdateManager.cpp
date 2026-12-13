#include "ui/UpdateManager.h"
#include "ui/AppShellWindow.h"

#include "ui/UiStyle.h"
#include "updater/UpdateSignature.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#ifndef SCREENSHARE_APP_VERSION
#define SCREENSHARE_APP_VERSION "0.0.0"
#endif

namespace {

// Pinned ECDSA-P256 public key (raw X||Y, 64 bytes) of the release signing key.
// The matching private key is retained offline by the release owner. See
// docs/update-signing.md for the manifest-signing procedure.
constexpr std::array<unsigned char, 64> kUpdatePublicKeyXy = {
    0x0c, 0xe2, 0xa1, 0x4e, 0xa2, 0xe5, 0xde, 0x8b,
    0xd5, 0x17, 0x04, 0x80, 0x19, 0xc1, 0xd5, 0xc2,
    0x12, 0x50, 0xe9, 0x87, 0x28, 0x02, 0x74, 0xd7,
    0x3d, 0xf8, 0x9a, 0x35, 0xf2, 0xbc, 0x55, 0x9d,
    0x25, 0x96, 0xd8, 0xe6, 0xa0, 0x1e, 0x0a, 0x3d,
    0x84, 0x9e, 0x5f, 0x0f, 0x84, 0x6e, 0x53, 0x49,
    0x40, 0xf2, 0xfd, 0x07, 0x52, 0x14, 0xc4, 0xd0,
    0x71, 0x94, 0x79, 0x66, 0x8e, 0x2e, 0xf4, 0xa9,
};

bool updateSigningConfigured()
{
    return std::any_of(kUpdatePublicKeyXy.begin(), kUpdatePublicKeyXy.end(),
                       [](unsigned char b) { return b != 0; });
}

// Verify the manifest signature over the security-critical fields before an
// update is ever offered/downloaded. The signed message is exactly
// "version\npackageUrl\nsha256"; the signature binds the trusted sha256 (and
// thus the package) to the pinned release key.
bool verifyUpdateSignature(
    const QString& version,
    const QString& packageUrl,
    const QString& sha256,
    const QString& signatureBase64)
{
    if (!updateSigningConfigured() || signatureBase64.isEmpty()) {
        return false;
    }
    const QByteArray signature = QByteArray::fromBase64(
        signatureBase64.toLatin1(),
        QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
    if (signature.size() != 64) {
        return false;
    }
    const QByteArray message = (version + QLatin1Char('\n') + packageUrl + QLatin1Char('\n') + sha256).toUtf8();
    return screenshare::VerifyUpdateManifestSignatureEcdsaP256(
        std::as_bytes(std::span<const unsigned char>(kUpdatePublicKeyXy.data(), kUpdatePublicKeyXy.size())),
        std::as_bytes(std::span<const char>(message.constData(), static_cast<size_t>(message.size()))),
        std::as_bytes(std::span<const char>(signature.constData(), static_cast<size_t>(signature.size()))));
}

} // namespace

#ifndef SCREENSHARE_UPDATE_MANIFEST_URL
#define SCREENSHARE_UPDATE_MANIFEST_URL ""
#endif

namespace {

constexpr qint64 kMaxPackageBytes = 512LL * 1024 * 1024;
constexpr qsizetype kMaxManifestBytes = 256 * 1024;

QString appVersion()
{
    return QString::fromUtf8(SCREENSHARE_APP_VERSION);
}

QString manifestUrl()
{
    return QString::fromUtf8(SCREENSHARE_UPDATE_MANIFEST_URL);
}

QVector<int> versionParts(const QString& version)
{
    QVector<int> parts;
    static const QRegularExpression numberPattern(QStringLiteral("(\\d+)"));
    auto matches = numberPattern.globalMatch(version);
    while (matches.hasNext() && parts.size() < 8) {
        parts.push_back(matches.next().captured(1).toInt());
    }
    return parts;
}

bool isVersionNewer(const QString& current, const QString& candidate)
{
    const QVector<int> currentParts = versionParts(current);
    const QVector<int> candidateParts = versionParts(candidate);
    const int count = std::max(currentParts.size(), candidateParts.size());
    for (int index = 0; index < count; ++index) {
        const int currentPart = index < currentParts.size() ? currentParts[index] : 0;
        const int candidatePart = index < candidateParts.size() ? candidateParts[index] : 0;
        if (candidatePart != currentPart) {
            return candidatePart > currentPart;
        }
    }
    return false;
}

bool isValidSha256(const QString& value)
{
    static const QRegularExpression hashPattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
    return hashPattern.match(value.trimmed()).hasMatch();
}

QString tempUpdateDir()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath();
    }
    QDir dir(base);
    dir.mkpath(QStringLiteral("ScreenShare/updates"));
    return dir.filePath(QStringLiteral("ScreenShare/updates"));
}

} // namespace

UpdateManager::UpdateManager(AppShellWindow& shell)
    : QObject(&shell), shell_(shell), network_(new QNetworkAccessManager(this))
{
    connect(shell_.updateButton(), &QPushButton::clicked, this, &UpdateManager::activate);
}

bool UpdateManager::start(bool automatic)
{
    automatic_ = automatic;
    const QDir app(QCoreApplication::applicationDirPath());
    const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!base.isEmpty() && !app.exists("CMakeCache.txt") && !app.exists("CMakeFiles") &&
        app.exists("ScreenShareUpdater.exe")) {
        // Isolate installed and portable copies, even under the same Windows account.
        const auto id = QCryptographicHash::hash(app.canonicalPath().toLower().toUtf8(), QCryptographicHash::Sha256);
        cachePath_ = QDir(base).filePath("updates/" + QString::fromLatin1(id.toHex().left(24)));
        if (QDir().mkpath(cachePath_)) {
            const QDir dir(cachePath_);
            instance_ = std::make_unique<QLockFile>(dir.filePath(QString::number(QCoreApplication::applicationPid()) + ".live"));
            instance_->setStaleLockTime(0);
            if (instance_->tryLock(0)) {
                owner_ = std::make_unique<QLockFile>(dir.filePath("download.lock"));
                owner_->setStaleLockTime(0);
                if (canStage() && !otherInstanceRunning()) {
                    if (applyPending(true)) return false;
                    if (!automatic_ || !dir.exists("ready.json")) discardPending();
                }
            }
        }
    }
    using namespace std::chrono_literals;
    QTimer::singleShot(1500ms, this, &UpdateManager::checkForUpdates);
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &UpdateManager::checkForUpdates);
    timer->start(30min);
    connect(qApp, &QApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && lastCheck_.isValid()) checkForUpdates();
    });
    return true;
}

bool UpdateManager::canStage()
{
    return owner_ && (owner_->isLocked() || owner_->tryLock(0));
}

bool UpdateManager::otherInstanceRunning() const
{
    if (!instance_) return false;
    const QDir dir(cachePath_);
    for (const auto& file : dir.entryList({"*.live"}, QDir::Files)) {
        if (file == QString::number(QCoreApplication::applicationPid()) + ".live") continue;
        QLockFile peer(dir.filePath(file));
        peer.setStaleLockTime(0);
        if (!peer.tryLock(0)) return true;
    }
    return false;
}

void UpdateManager::setAutomatic(bool enabled)
{
    automatic_ = enabled;
    if (!enabled) {
        if (background_ && transfer_) transfer_->abort();
        if (canStage()) QFile::remove(QDir(cachePath_).filePath("ready.json"));
    } else if (state_ == State::Ready && canStage()) {
        savePending();
    } else {
        stageWhenIdle();
    }
    refresh();
}

void UpdateManager::stageWhenIdle()
{
    if (automatic_ && state_ == State::Available && !busy() && canStage() && !otherInstanceRunning())
        downloadUpdate(true);
}

void UpdateManager::discardPending()
{
    const QDir dir(cachePath_);
    QFile::remove(dir.filePath("ready.json"));
    QFile::remove(dir.filePath("pending.zip"));
    QFile::remove(dir.filePath("pending.exe"));
}

bool UpdateManager::savePending()
{
    const QDir dir(cachePath_);
    const auto path = dir.filePath(update_.packageKind == screenshare::ui::UpdatePackageKind::WindowsInstaller
        ? "pending.exe" : "pending.zip");
    if (package_.fileName() != path) {
        discardPending();
        if (!package_.rename(path)) return false;
    }
    // Publish the signed manifest last. A partial file is never an install request.
    QSaveFile marker(dir.filePath("ready.json"));
    return marker.open(QIODevice::WriteOnly) && marker.write(update_.manifest) == update_.manifest.size() && marker.commit();
}

bool UpdateManager::applyPending(bool restart)
{
    if (!automatic_ || busy() || !canStage() || otherInstanceRunning()) return false;
    QDir dir(cachePath_);
    QFile marker(dir.filePath("ready.json"));
    if (!marker.open(QIODevice::ReadOnly)) return false;
    const auto candidate = verifiedOffer(marker.read(kMaxManifestBytes + 1));
    marker.close();
    if (!candidate) {
        discardPending();
        return false;
    }
    const auto path = dir.filePath(candidate->packageKind == screenshare::ui::UpdatePackageKind::WindowsInstaller
        ? "pending.exe" : "pending.zip");
    // Recheck the cached bytes before handing off, including after an unclean exit.
    QFile file(path);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxPackageBytes || !digest.addData(&file) ||
        digest.result().toHex() != candidate->sha256.toLower().toLatin1()) {
        file.close();
        discardPending();
        return false;
    }
    file.close();
    QString error;
    if (!launchUpdater(*candidate, path, &error, restart)) return false;
    marker.remove();
    state_ = State::Restarting;
    return true;
}

void UpdateManager::installOnExit()
{
    if (state_ != State::Restarting) applyPending(false);
}

void UpdateManager::checkForUpdates()
{
    if (checking_ || scheduled_ || (state_ != State::Hidden && state_ != State::Available && state_ != State::Failed) ||
        (lastCheck_.isValid() && lastCheck_.elapsed() < 5 * 60 * 1000)) return;

    const QUrl url(manifestUrl());
    if (!url.isValid() || url.scheme() != QLatin1String("https")) return;

    checking_ = true;
    lastCheck_.start();
    QNetworkRequest request(url);
    request.setTransferTimeout(15000);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ScreenShareUi/%1").arg(appVersion()));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = network_->get(request);
    reply->setReadBufferSize(kMaxManifestBytes + 1);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > kMaxManifestBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { handleManifestReply(reply); });
}

void UpdateManager::handleManifestReply(QNetworkReply* reply)
{
    checking_ = false;
    reply->deleteLater();

    if (reply->error() != QNetworkReply::NoError) {
        return;
    }

    const QByteArray body = reply->read(kMaxManifestBytes + 1);
    if (const auto update = verifiedOffer(body)) offer(*update);
}

std::optional<UpdateManager::UpdateInfo> UpdateManager::verifiedOffer(const QByteArray& body)
{
    if (body.size() > kMaxManifestBytes) {
        return std::nullopt;
    }

    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return std::nullopt;
    }

    const QJsonObject root = document.object();
    const bool installedApplication = screenshare::ui::IsInstalledApplicationDirectory(
        QCoreApplication::applicationDirPath());
    const auto selectedAsset = screenshare::ui::SelectUpdatePackageAsset(root, installedApplication);
    if (!selectedAsset) {
        return std::nullopt;
    }

    UpdateInfo update;
    update.version = root.value(QStringLiteral("version")).toString().trimmed();
    update.packageUrl = selectedAsset->url;
    update.sha256 = selectedAsset->sha256;
    update.packageKind = selectedAsset->kind;

    const QUrl packageUrl(update.packageUrl);
    if (update.version.isEmpty() ||
        !isVersionNewer(appVersion(), update.version) ||
        !packageUrl.isValid() ||
        packageUrl.scheme() != QLatin1String("https") ||
        !isValidSha256(update.sha256)) {
        return std::nullopt;
    }

    // Verify the manifest is signed by the pinned release key BEFORE offering
    // the update. Without this, a compromised release host/CDN could serve a
    // matching {malicious package, sha256} pair; the signature binds the
    // trusted sha256 to a key an attacker does not hold. Fails closed.
    if (!verifyUpdateSignature(update.version, update.packageUrl, update.sha256, selectedAsset->signatureBase64)) {
        return std::nullopt;
    }

    update.manifest = body;
    return update;
}

void UpdateManager::offer(const UpdateInfo& update)
{
    // A check may complete after the user clicked an existing offer.
    if (scheduled_ || (state_ != State::Hidden && state_ != State::Available && state_ != State::Failed)) return;
    update_ = update;
    state_ = State::Available;
    refresh();
    stageWhenIdle();
}

bool UpdateManager::busy() const
{
    return shell_.hasActiveSession && shell_.hasActiveSession();
}

void UpdateManager::sessionChanged(bool leftByUser)
{
    if (state_ == State::Hidden) return;
    if (state_ == State::Downloading) {
        interrupted_ = true;
        if (busy() && background_ && transfer_) transfer_->abort();
    }
    const bool requested = scheduled_ && leftByUser && !busy();
    scheduled_ = false;
    if (requested) activate();
    else {
        refresh();
        stageWhenIdle();
    }
}

void UpdateManager::activate()
{
    if (state_ != State::Available && state_ != State::Failed && state_ != State::Ready) return;
    if (busy()) {
        scheduled_ = !scheduled_;
        refresh();
        shell_.showToast(scheduled_ ? "ScreenShare will update when you leave the room." :
            automatic_ ? "Update on leave canceled. Automatic updates are still on." : "Scheduled update canceled.");
    } else if (state_ == State::Ready) {
        install();
    } else {
        downloadUpdate();
    }
}

void UpdateManager::refresh()
{
    auto* button = shell_.updateButton();
    if (state_ == State::Hidden || state_ == State::Restarting) {
        button->hide();
        return;
    }

    const auto version = "v" + update_.version;
    const bool downloading = state_ == State::Downloading;
    const bool inRoom = busy();
    const bool failed = state_ == State::Failed && !inRoom;
    QString icon, label;
    if (downloading) {
        icon = "download";
        label = QString("Downloading %1 — %2%").arg(version).arg(percent_);
    } else if (scheduled_) {
        icon = "window-close";
        label = "Cancel the scheduled update";
    } else if (inRoom) {
        icon = "update-later";
        label = "Install " + version + " when you choose Leave";
    } else if (failed) {
        icon = "refresh";
        label = "Retry update to " + version;
    } else if (state_ == State::Ready) {
        icon = "refresh";
        label = automatic_ ? "Restart now to install " + version + " or update automatically on exit"
                           : "Restart to finish installing " + version;
    } else {
        icon = "download";
        label = "Install " + version + " and restart ScreenShare";
    }
    if (button->property("failed").toBool() != failed) {
        button->setProperty("failed", failed);
        button->style()->unpolish(button);
        button->style()->polish(button);
    }
    QIcon symbol = uiIcon(icon, failed ? "#ffb6a3" : "#83f4df");
    if (downloading) {
        QPixmap ring(60, 60);
        ring.fill(Qt::transparent);
        QPainter painter(&ring);
        painter.setRenderHint(QPainter::Antialiasing);
        symbol.paint(&painter, QRect(12, 12, 36, 36));
        painter.setPen(QPen(QColor("#83f4df"), 4, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(QRect(3, 3, 54, 54), 90 * 16, -std::max(1, percent_) * 360 * 16 / 100);
        painter.end();
        symbol.addPixmap(ring, QIcon::Disabled);
    }
    button->setEnabled(!downloading);
    button->setIconSize(downloading ? QSize(30, 30) : QSize(18, 18));
    button->setIcon(symbol);
    button->setAccessibleName(label);
    button->setToolTip(label);
    button->show();
}

void UpdateManager::fail(const QString& message)
{
    staging_.reset();
    state_ = State::Failed;
    refresh();
    if (!background_) shell_.showToast(message);
    background_ = false;
}

void UpdateManager::downloadUpdate(bool background)
{
    background_ = background;
    staging_ = std::make_unique<QTemporaryDir>(QDir(background ? cachePath_ : tempUpdateDir()).filePath("transfer-XXXXXX"));
    if (!staging_->isValid()) {
        fail("Could not create the update folder.");
        return;
    }
    package_.setFileName(staging_->filePath(screenshare::ui::UpdatePackageFileName(update_.version, update_.packageKind)));
    if (!package_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        fail("Could not save the update. Check your free space and try again.");
        return;
    }

    interrupted_ = false;
    state_ = State::Downloading;
    percent_ = 0;
    refresh();
    QNetworkRequest request(QUrl(update_.packageUrl));
    request.setTransferTimeout(30000);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ScreenShareUi/%1").arg(appVersion()));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = network_->get(request);
    transfer_ = reply;
    reply->setReadBufferSize(512 * 1024);
    // Hash as data arrives instead of reading the entire file again on the UI thread.
    auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    const auto drain = [this, reply, hash] {
        const auto bytes = reply->readAll();
        if (package_.pos() + bytes.size() > kMaxPackageBytes || package_.write(bytes) != bytes.size()) return false;
        hash->addData(bytes);
        return true;
    };
    connect(reply, &QNetworkReply::readyRead, this, [reply, drain] {
        if (!drain()) reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (total <= 0) return;
        const int next = static_cast<int>(received * 100 / total);
        if (percent_ != next) {
            percent_ = next;
            refresh();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, hash, drain] {
        reply->deleteLater();
        const bool saved = reply->error() == QNetworkReply::NoError && drain() && package_.flush();
        package_.close();
        transfer_ = nullptr;
        if (background_ && (!automatic_ || interrupted_)) {
            background_ = false;
            staging_.reset();
            state_ = State::Available;
            refresh();
            return;
        }
        if (!saved) {
            fail("Download failed. Click the update icon to retry.");
            return;
        }
        if (QString::fromLatin1(hash->result().toHex()).compare(update_.sha256, Qt::CaseInsensitive) != 0) {
            fail("Update verification failed. Click the update icon to retry.");
            return;
        }
        state_ = State::Ready;
        if (background_) {
            background_ = false;
            if (!savePending()) return fail("Could not save the update. Click to retry.");
            refresh();
            return;
        }
        // Joining a room revokes the initial restart request, even if the
        // session ended again before the download finished.
        if (interrupted_ || busy() || QApplication::activeModalWidget()) {
            if (automatic_ && canStage()) savePending();
            refresh();
            if (!busy()) shell_.showToast("Update ready. Click the update icon to restart.");
            return;
        }
        install();
    });
}

void UpdateManager::install()
{
    QString error;
    if (!launchUpdater(update_, package_.fileName(), &error)) {
        fail(error);
        return;
    }
    if (owner_ && owner_->isLocked()) discardPending();
    state_ = State::Restarting;
    refresh();
    QCoreApplication::quit();
}

bool UpdateManager::launchUpdater(const UpdateInfo& update, const QString& packagePath, QString* errorMessage, bool restart)
{
    if (otherInstanceRunning()) {
        *errorMessage = "Close the other ScreenShare window before updating.";
        return false;
    }
    if (busy()) {
        *errorMessage = QStringLiteral("Leave your room before installing this update.");
        return false;
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    const QDir appDirectory(appDir);
    if (QFileInfo::exists(appDirectory.filePath(QStringLiteral("CMakeCache.txt"))) ||
        appDirectory.exists(QStringLiteral("CMakeFiles"))) {
        *errorMessage = QStringLiteral("Updates cannot be installed from a CMake build folder. Run the generated Setup or extract the portable package first.");
        return false;
    }

    const QString helperPath = QDir(appDir).filePath(QStringLiteral("ScreenShareUpdater.exe"));
    if (!QFileInfo::exists(helperPath)) {
        *errorMessage = QStringLiteral("ScreenShareUpdater.exe was not found beside the app.");
        return false;
    }

    QTemporaryDir handoff(QDir(tempUpdateDir()).filePath("install-XXXXXX"));
    const auto tempHelper = handoff.filePath("ScreenShareUpdater.exe");
    const auto payload = handoff.filePath(screenshare::ui::UpdatePackageFileName(update.version, update.packageKind));
    if (!handoff.isValid() || !QFile::copy(helperPath, tempHelper) || !QFile::copy(packagePath, payload)) {
        *errorMessage = QStringLiteral("Could not stage the updater helper.");
        return false;
    }

    QStringList arguments;
    arguments
        << QStringLiteral("--pid") << QString::number(QCoreApplication::applicationPid())
        << QStringLiteral("--package") << payload
        // The helper re-verifies this hash immediately before extraction or
        // elevation to close the TOCTOU window while the app exits.
        << QStringLiteral("--sha256") << update.sha256;
    if (!restart) arguments << QStringLiteral("--no-restart");
    if (update.packageKind == screenshare::ui::UpdatePackageKind::WindowsInstaller) {
        arguments << QStringLiteral("--installer");
        if (restart) arguments << QStringLiteral("--restart") << QCoreApplication::applicationFilePath();
    } else {
        arguments
            << QStringLiteral("--target") << appDir
            << QStringLiteral("--restart") << QCoreApplication::applicationFilePath();
    }

    if (!QProcess::startDetached(tempHelper, arguments, handoff.path())) {
        *errorMessage = QStringLiteral("Could not start the updater helper.");
        return false;
    }
    handoff.setAutoRemove(false);
    return true;
}

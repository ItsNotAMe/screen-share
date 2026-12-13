#include "ui/AppShellWindow.h"
#include "ui/UpdateManager.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <iostream>
#include <source_location>
#include <stdexcept>

static void Check(bool value, std::source_location at = std::source_location::current()) {
    if (!value) throw std::runtime_error("Update check failed at line " + std::to_string(at.line()));
}
template<class F> void Wait(F condition, std::source_location at = std::source_location::current()) {
    QElapsedTimer elapsed; elapsed.start();
    while (!condition()) { Check(elapsed.elapsed() < 5000, at); QApplication::processEvents(); QThread::msleep(1); }
}

struct UpdateManagerTestAccess {
    using State = UpdateManager::State;
    static void Run() {
        AppShellWindow shell;
        shell.resize(1000, 650);
        bool active = false;
        shell.hasActiveSession = [&] { return active; };
        UpdateManager manager(shell);
        auto session = [&](bool running, bool left = false) {
            active = running;
            manager.sessionChanged(left);
        };

        QTcpServer server;
        Check(server.listen(QHostAddress::LocalHost));
        const QByteArray payload(8192, 's');
        const auto digest = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
        int transfers = 0;
        QTcpSocket* pending = nullptr;
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto* socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                socket->readAll();
                ++transfers;
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: 8192\r\nConnection: close\r\n\r\n");
                // Qt throttles progress events for fast local transfers.
                QTimer::singleShot(180, socket, [&, socket] {
                    socket->write(payload.left(4096));
                    pending = socket;
                });
            }, Qt::SingleShotConnection);
        });
        auto finish = [&](bool corrupt = false) {
            Wait([&] { return pending != nullptr && manager.package_.pos() == 4096; });
            pending->write(corrupt ? QByteArray(4096, 'x') : payload.mid(4096));
            pending->disconnectFromHost();
            pending = nullptr;
        };

        UpdateManager::UpdateInfo update;
        update.version = "1.2.2";
        update.packageUrl = QString("http://127.0.0.1:%1/package").arg(server.serverPort());
        update.sha256 = QString::fromLatin1(digest);

        auto* button = shell.updateButton();
        auto* profile = shell.findChild<QPushButton*>("TitleProfile");
        auto* settings = shell.findChild<QPushButton*>("TitleSettings");
        auto* bar = shell.findChild<QWidget*>("AppTitleBar");
        Check(profile && settings && button && bar);
        auto capture = [&](QString name) {
            QApplication::processEvents();
            const auto folder = qEnvironmentVariable("SCREENSHARE_UI_PREVIEWS");
            if (folder.isEmpty()) return;
            Check(QDir().mkpath(folder));
            Check(bar->grab().save(QDir(folder).filePath(name + ".png")));
        };
        shell.show();
        shell.setProfileName("Casey");
        capture("current");
        Check(button->isHidden() && profile->toolTip().contains("Casey"));
        for (int width : {740, 1000, 1450}) {
            shell.resize(width, 650);
            QApplication::processEvents();
            const auto before = profile->pos();
            manager.offer(update);
            capture(QString("available-%1").arg(width));
            Check(profile->pos() == before && !button->isHidden());
            Check(button->geometry().right() < profile->x() && profile->geometry().right() < settings->x());
            for (auto* action : {button, profile, settings}) {
                Check(action->text().isEmpty() && !action->icon().isNull());
                Check(!action->accessibleName().isEmpty() && !action->toolTip().isEmpty());
                Check(bar->rect().contains(action->geometry()));
            }
            Check(!shell.findChild<QDialog*>());
        }
        const auto profilePosition = profile->pos();
        shell.setProfileName(QString(50, 'W'));
        QApplication::processEvents();
        Check(profile->pos() == profilePosition && profile->text().isEmpty());
        Check(button->toolTip().contains("1.2.2"));
        shell.resize(1000, 650);
        session(true);
        capture("room");
        Check(button->toolTip().contains("Leave"));
        button->click();
        capture("queued");
        Check(manager.scheduled_ && button->toolTip().contains("Cancel"));
        button->click();
        session(false, true);
        Check(!manager.scheduled_ && manager.state_ == State::Available && transfers == 0);

        session(true);
        button->click();
        session(false); // Remote removal or connection loss is not Leave.
        Check(!manager.scheduled_ && manager.state_ == State::Available && transfers == 0);

        session(true);
        button->click();
        session(false, true);
        Check(manager.state_ == State::Downloading && !button->isEnabled());
        Wait([&] { return manager.percent_ == 50; });
        capture("progress");
        manager.offer(update);
        button->click();
        Check(manager.state_ == State::Downloading && transfers == 1);
        finish(true);
        Wait([&] { return manager.state_ == State::Failed; });
        Check(!QFile::exists(manager.package_.fileName()) && button->isEnabled());
        Check(button->toolTip().contains("Retry"));
        capture("failed");

        button->click();
        session(true); // A new room interrupts an in-flight update.
        finish();
        Wait([&] { return manager.state_ == State::Ready; });
        Check(button->toolTip().contains("Leave"));
        QString error;
        Check(!manager.launchUpdater(update, "unused", &error) && error.contains("Leave"));
        session(false, true);
        Check(manager.state_ == State::Ready && button->toolTip().contains("Restart"));
        capture("ready");

        // Exercise the real handoff, stopping at the CMake build safety guard.
        // Never allow this fixture to run Setup or replace an installed app.
        const auto app = QDir(QApplication::applicationDirPath());
        Check(app.exists("CMakeCache.txt") || app.exists("CMakeFiles"));
        button->click();
        Check(manager.state_ == State::Failed && transfers == 2);
        auto reachedGuard = [&] {
            for (auto* label : shell.findChildren<QLabel*>("ToastText"))
                if (label->text().contains("CMake")) return true;
            return false;
        };
        Check(reachedGuard());
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        // A single keyboard activation should automatically attempt installation.
        button->setFocus(Qt::TabFocusReason);
        QKeyEvent down(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QKeyEvent up(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(button, &down);
        QApplication::sendEvent(button, &up);
        Check(manager.state_ == State::Downloading);
        finish();
        Wait([&] { return manager.state_ == State::Failed; });
        Check(transfers == 3 && reachedGuard() && !shell.findChild<QDialog*>());

        button->click();
        session(true);
        session(false, true);
        finish();
        Wait([&] { return manager.state_ == State::Ready; });
        Check(transfers == 4 && button->toolTip().contains("Restart"));

        // Exercise background staging with an isolated cache and synthetic
        // unsigned metadata. It must never be trusted across a process boundary.
        QTemporaryDir cache;
        Check(cache.isValid());
        AppShellWindow autoShell;
        UpdateManager automatic(autoShell);
        autoShell.hasActiveSession = [&] { return active; };
        automatic.cachePath_ = cache.path();
        automatic.owner_ = std::make_unique<QLockFile>(cache.filePath("download.lock"));
        automatic.instance_ = std::make_unique<QLockFile>(cache.filePath("test.lock"));
        Check(automatic.instance_->tryLock());
        const auto marker = cache.filePath("ready.json");
        const auto staged = cache.filePath("pending.zip");
        active = true;
        automatic.setAutomatic(true);
        update.manifest = R"({"version":"1.2.2"})";
        automatic.offer(update);
        Check(automatic.state_ == State::Available && !QFile::exists(marker));
        active = false;
        automatic.sessionChanged(true);
        Wait([&] { return pending && automatic.package_.pos() == 4096; });
        Check(!QFile::exists(marker));
        active = true;
        automatic.sessionChanged(false);
        Wait([&] { return automatic.state_ == State::Available; });
        Check(!QFile::exists(marker) && !QFile::exists(staged));
        pending = nullptr;
        active = false;
        automatic.sessionChanged(true);
        Wait([&] { return pending && automatic.package_.pos() == 4096; });
        automatic.setAutomatic(false);
        Wait([&] { return automatic.state_ == State::Available; });
        pending = nullptr;
        Check(!QFile::exists(marker) && !QFile::exists(staged));
        automatic.setAutomatic(true);
        Wait([&] { return pending && automatic.package_.pos() == 4096; });
        pending->write(payload.mid(4096));
        pending->disconnectFromHost();
        Wait([&] { return automatic.state_ == State::Ready; });
        Check(QFile::exists(marker) && QFile::exists(staged));
        automatic.setAutomatic(false);
        Check(!QFile::exists(marker) && QFile::exists(staged));
        automatic.setAutomatic(true);
        Check(QFile::exists(marker));
        {
            QLockFile second(cache.filePath("other.live"));
            Check(second.tryLock());
            automatic.installOnExit();
            Check(QFile::exists(marker));
        }
        automatic.installOnExit();
        Check(!QFile::exists(marker) && !QFile::exists(staged));
        Check(automatic.state_ != State::Restarting);
    }
};

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    QApplication::setStyle("Fusion");
    try {
        UpdateManagerTestAccess::Run();
        std::cout << "Update header, verification, retry and session deferral passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

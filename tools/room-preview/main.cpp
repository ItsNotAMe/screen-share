#include "core/WindowsMediaRuntime.h"
#include "ui/RoomApplication.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/win32_socket_init.h"
#include <QApplication>
#include <QTemporaryDir>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setStyle("Fusion");
    QApplication::setQuitOnLastWindowClosed(false);
    if (argc != 2) return 1;
    const QUrl origin(QString::fromUtf8(argv[1]));
    if (origin.scheme() != "http" || origin.host() != "127.0.0.1" || origin.port() < 1) return 1;
    screenshare::WindowsMediaRuntime media;
    webrtc::WinsockInitializer winsock;
    QTemporaryDir profile;
    if (FAILED(media.result()) || winsock.error() || !profile.isValid() || !webrtc::InitializeSSL()) return 1;
    int result;
    {
        RoomApplication preview(origin, screenshare::media::WindowsRoomRuntimeFactory, true, profile.filePath("preview.ini"), true, true);
        preview.window().setWindowTitle("ScreenShare — Local shared-room preview");
        preview.closed = [] { QApplication::quit(); };
        preview.show();
        result = app.exec();
    }
    webrtc::CleanupSSL();
    return result;
}

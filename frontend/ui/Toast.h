#pragma once

#include <QtWidgets/QWidget>

class QLabel;

// Lightweight, non-blocking notification that fades in near the bottom of a host
// widget, stays for a short time, then fades out and deletes itself. Unlike a
// modal QMessageBox it never steals focus or blocks the event loop, and it is
// transparent to mouse events so it does not interrupt what the user is doing.
class Toast final : public QWidget {
public:
    // Shows a notice in the host window and dismisses it if the host page hides. The Toast owns
    // its own lifetime. A caller that needs to dismiss it early can keep a QPointer.
    static Toast* show(QWidget* host, const QString& message, int visibleMs = 3200);

private:
    Toast(QWidget* host, const QString& message, int visibleMs);
    void start();
    void reposition();
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent*) override;

    QWidget* host_ = nullptr;
    QLabel* label_ = nullptr;
    int visibleMs_ = 3200;
};

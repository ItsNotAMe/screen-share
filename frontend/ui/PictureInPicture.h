#pragma once
#include <QWidget>
#include <QTimer>
#include <QPointer>
#include <functional>

class QLabel;
class QBoxLayout;
class QPushButton;
class QSlider;
class RoomProfile;
class VideoFrameWidget;
class RoomGamepadControl;

// A separate top-level window so minimizing the room doesn't hide its video.
// Borrows the viewer's existing surface and audio controls while open.
class PictureInPicture final : public QWidget {
public:
    PictureInPicture(RoomProfile*, VideoFrameWidget*, RoomGamepadControl*, QBoxLayout* stage,
                     QBoxLayout* dock, QPushButton* mute, QSlider* volume);
    ~PictureInPicture() override;
    void open(QWidget* shell, const QString& name);
    void returnToRoom(bool activate = true);
    void setViewerName(const QString&);
    void syncVideoSize();
    std::function<void()> stopWatching;
protected:
    bool eventFilter(QObject*, QEvent*) override;
    bool nativeEvent(const QByteArray&, void*, qintptr*) override;
    void closeEvent(QCloseEvent*) override;
    void moveEvent(QMoveEvent*) override;
    void resizeEvent(QResizeEvent*) override;
private:
    void layoutControls();
    void reveal();
    void toggleFull();
    void setClickThrough(bool);
    void fit(QRect);
    void save();
    RoomProfile* profile_;
    VideoFrameWidget* video_;
    RoomGamepadControl* input_;
    QBoxLayout *stage_, *dock_, *audioLayout_;
    QPushButton *mute_, *back_, *pass_, *stop_;
    QLabel* name_;
    QSlider* volume_;
    QWidget* audio_;
    QPointer<QWidget> shell_;
    Qt::WindowStates roomState_;
    QString displayName_;
    QTimer idle_, saveTimer_;
    QRect floating_, dragStart_;
    QPoint press_;
    Qt::Edges edges_;
    double aspect_ = 16.0/9;
    qintptr addedStyles_ = 0;
    int oldMin_ = 0, oldMax_ = 0;
    bool through_ = false, full_ = false, controls_ = false, keyboard_ = false;
};

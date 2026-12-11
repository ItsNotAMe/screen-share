#pragma once
#include <QMenu>

class RoomMenu : public QMenu {
public:
    explicit RoomMenu(QWidget* parent):QMenu(parent){
        setProperty("roomMenu",true);
        setWindowFlag(Qt::FramelessWindowHint);
        // The stylesheet paints the rounded outline into the translucent window.
        // A polygon window mask cuts off its partially covered edge pixels.
        setAttribute(Qt::WA_TranslucentBackground);
    }
};

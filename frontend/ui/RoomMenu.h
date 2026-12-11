#pragma once
#include <QMenu>
#include <QPainterPath>
#include <QRegion>

class RoomMenu : public QMenu {
public:
    explicit RoomMenu(QWidget* parent):QMenu(parent){
        setProperty("roomMenu",true);
        setWindowFlag(Qt::FramelessWindowHint);
        setAttribute(Qt::WA_TranslucentBackground);
    }
protected:
    void resizeEvent(QResizeEvent* event) override{
        QMenu::resizeEvent(event);
        QPainterPath shape;shape.addRoundedRect(QRectF(rect()),8,8);
        setMask(QRegion(shape.toFillPolygon().toPolygon()));
    }
};

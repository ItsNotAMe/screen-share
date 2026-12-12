#pragma once
#include <QComboBox>
#include <QHelpEvent>
#include <QStylePainter>
#include <QStyleOptionComboBox>
#include <QToolTip>
#include <functional>

// Windows endpoint and controller names can be wider than the settings drawer.
class DeviceNameCombo : public QComboBox {
public:
    explicit DeviceNameCombo(QWidget* parent=nullptr):QComboBox(parent){
        setSizeAdjustPolicy(AdjustToMinimumContentsLengthWithIcon);setMinimumContentsLength(8);
    }
    std::function<void()> refresh;
    void showPopup() override { if (refresh) refresh(); QComboBox::showPopup(); }
protected:
    void paintEvent(QPaintEvent*) override{
        QStylePainter painter(this);QStyleOptionComboBox option;initStyleOption(&option);
        painter.drawComplexControl(QStyle::CC_ComboBox,option);
        const auto field=style()->subControlRect(QStyle::CC_ComboBox,&option,QStyle::SC_ComboBoxEditField,this);
        const int inset=4+(option.currentIcon.isNull()?0:option.iconSize.width()+4);
        option.currentText=fontMetrics().elidedText(option.currentText,Qt::ElideRight,qMax(0,field.width()-inset));
        painter.drawControl(QStyle::CE_ComboBoxLabel,option);
    }
    bool event(QEvent* e) override{
        if(e->type()==QEvent::ToolTip && !currentText().isEmpty()){
            QToolTip::showText(static_cast<QHelpEvent*>(e)->globalPos(),QString("<qt>%1</qt>").arg(currentText().toHtmlEscaped()),this);
            return true;
        }
        return QComboBox::event(e);
    }
};

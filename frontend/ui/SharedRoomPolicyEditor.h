#pragma once
#include "room/qt/SharedRoomConnection.h"
#include "room/protocol/RoomProtocol.h"
#include <QCheckBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <functional>

class SharedRoomPolicyEditor final : public QWidget {
public:
    explicit SharedRoomPolicyEditor(QWidget* parent):QWidget(parent) {
        auto* layout=new QVBoxLayout(this);layout->setContentsMargins(12,20,12,12);layout->setSpacing(16);
        auto* form=new QFormLayout;form->setVerticalSpacing(12);layout->addLayout(form);
        name_=new QLineEdit;name_->setObjectName("sharedRoomName");name_->setMaxLength(256);form->addRow("Room name",name_);
        limit_=new QSpinBox;limit_->setObjectName("sharedRoomLimit");limit_->setRange(2,64);form->addRow("People limit",limit_);
        listed_=new QCheckBox("Public room");listed_->setObjectName("sharedRoomListed");form->addRow(QString{},listed_);
        save_=new QPushButton("Save changes");save_->setObjectName("saveSharedRoomSettings");layout->addWidget(save_,0,Qt::AlignRight);
        layout->addStretch();
        connect(name_,&QLineEdit::textChanged,this,[this]{updateSave();});
        connect(limit_,&QSpinBox::valueChanged,this,[this]{updateSave();});
        connect(listed_,&QCheckBox::toggled,this,[this]{updateSave();});
        connect(save_,&QPushButton::clicked,this,[this]{if(submit && save_->isEnabled())submit(name_->text(),listed_->isChecked(),limit_->value(),revision_);});
        hide();
    }
    std::function<void(const QString&,bool,int,qint64)> submit;
    void sync(const screenshare::room::qt::SharedRoomConnection::Roster& roster,bool reset=false) {
        if(!reset && (revision_==roster.policyRevision || dirty()))return;
        revision_=roster.policyRevision;nameAtOpen_=roster.name;limitAtOpen_=roster.limit;listedAtOpen_=roster.publicRoom;
        name_->setText(nameAtOpen_);limit_->setValue(limitAtOpen_);listed_->setChecked(listedAtOpen_);updateSave();
    }
private:
    QLineEdit* name_;QSpinBox* limit_;QCheckBox* listed_;QPushButton* save_;
    QString nameAtOpen_;int limitAtOpen_=2;bool listedAtOpen_=false;qint64 revision_=-1;
    bool dirty() const {return name_->text()!=nameAtOpen_ || limit_->value()!=limitAtOpen_ || listed_->isChecked()!=listedAtOpen_;}
    void updateSave(){save_->setEnabled(dirty() && !screenshare::room::wire::NormalizeRoomName(name_->text()).isEmpty());}
};

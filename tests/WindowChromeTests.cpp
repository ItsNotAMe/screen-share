#include "QuietTestDesktop.h"
#include "ui/AppShellWindow.h"
#include "ui/RoomInputMenu.h"
#include <QComboBox>
#include <QAbstractItemView>
#include <QVBoxLayout>
#include "WindowPlacementChecks.h"
#include <QApplication>
#include <QPushButton>
#include <QElapsedTimer>
#include <QThread>
#include <QtMath>
#include <Windows.h>
#include <iostream>
#include <stdexcept>

void Pump() {
    QElapsedTimer timer;timer.start();
    while(timer.elapsed()<150){QApplication::processEvents();QThread::msleep(1);}
}
int main(int argc,char** argv) {
    if(auto result=quiet_test::RunOnPrivateDesktop())return *result;
    QApplication application(argc,argv);
    application.setQuitOnLastWindowClosed(false);
    try {
        WindowPlacementChecks();
        AppShellWindow window;window.resize(850,550);
        window.setAttribute(Qt::WA_ShowWithoutActivating);window.show();Pump();
        const auto hwnd=reinterpret_cast<HWND>(window.winId());
        for(bool maximize:{false,true,false}) {
            ShowWindow(hwnd,maximize?SW_MAXIMIZE:SW_RESTORE);Pump();
            if(bool(IsZoomed(hwnd))!=maximize)throw std::runtime_error("Window state did not change");
            auto buttons=window.findChildren<QPushButton*>("WindowControlButton");
            buttons.append(window.findChildren<QPushButton*>("WindowCloseButton"));
            if(buttons.size()!=3)throw std::runtime_error("Missing window buttons");
            window.updateButton()->show(); Pump();
            buttons.append(window.updateButton());
            buttons.append(window.findChild<QPushButton*>("TitleProfile"));
            buttons.append(window.findChild<QPushButton*>("TitleSettings"));
            for(auto* button:buttons) {
                // Native screen coordinates used before Windows delivers hover.
                for(QPoint point:{button->rect().center(),QPoint(3,3),QPoint(button->width()-4,button->height()-4)}) {
                    const auto local=button->mapTo(&window,point);
                    POINT native{qRound(local.x()*window.devicePixelRatioF()),qRound(local.y()*window.devicePixelRatioF())};
                    ClientToScreen(hwnd,&native);
                    const auto hit=SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(native.x,native.y));
                    if(hit!=HTCLIENT)throw std::runtime_error("Caption button intercepted by native hit testing");
                }
            }
        }
        auto checkPopup=[&](QWidget* popup,const char* name){
            Pump();Pump();
            if(!popup || !popup->isVisible())throw std::runtime_error(std::string(name)+" did not stay open");
            auto handle=reinterpret_cast<HWND>(popup->winId());
            if(GetWindowLongPtrW(handle,GWL_EXSTYLE)&WS_EX_TOPMOST)
                throw std::runtime_error(std::string(name)+" floats above unrelated applications");
            SendMessageW(hwnd,WM_ACTIVATEAPP,FALSE,0);
            Pump();
            if(popup->isVisible())throw std::runtime_error("Popup stayed open after switching apps");
        };
        RoomInputMenu menu(&window);
        auto* body=new QWidget;
        (new QVBoxLayout(body))->addWidget(new QPushButton("Volume"));
        menu.setContent(body);
        menu.openBelowRight(window.findChild<QPushButton*>("TitleSettings"));
        checkPopup(&menu,"Room menu");
        SendMessageW(hwnd,WM_ACTIVATEAPP,TRUE,0);
        QComboBox choice(&window);
        choice.addItems({"First","Second"});
        choice.move(80,100);choice.show();choice.setFocus();Pump();choice.showPopup();
        checkPopup(choice.view()->window(),"Combo box");
        std::cout<<"Caption and popup tests passed at scale "<<window.devicePixelRatioF()<<"\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}

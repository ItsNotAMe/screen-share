#pragma once
#include "CapturePreviewImage.h"
#include "media/CaptureSelection.h"
#include <QFuture>
#include <QPromise>
#include <QThreadPool>
#include <QSet>
#include <chrono>

// One bounded capture of the selected source, independent of which pane the
// publisher has open. Never substitute the desktop for an unavailable window.
inline QFuture<QImage> CaptureRoomStill(screenshare::media::CaptureSelection source) {
    QPromise<QImage> result;auto future=result.future();
    QThreadPool::globalInstance()->start([source,result=std::move(result)]() mutable {
        result.start();QImage image;
        if(result.isCanceled()){result.finish();return;}
        try{
            screenshare::CaptureConfig cfg;ConfigureCapturePreview(cfg,{96,64});cfg.allowDisplayFallback=false;
            cfg.backend=screenshare::CaptureBackend::WindowsGraphicsCapture;
            cfg.sourceType=source.kind==screenshare::media::CaptureKind::Window?
                screenshare::CaptureSourceType::Window:screenshare::CaptureSourceType::Display;
            cfg.windowHandle=source.window;cfg.displayIndex=source.display;
            screenshare::DesktopCapturer capturer;capturer.Start(cfg);
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(!result.isCanceled() && std::chrono::steady_clock::now()<until && image.isNull()){
                auto frame=capturer.TryCaptureFrame(std::chrono::milliseconds(60));
                if(frame)image=CapturePreviewImage(*frame,{96,64});
            }
        }catch(...){}
        result.addResult(std::move(image));result.finish();
    });
    return future;
}

class RoomStillPublisher {
    using Clock=std::chrono::steady_clock;
public:
    ~RoomStillPublisher(){if(pending_)job_.cancel();}
    template<class Send, class Capture=decltype(&CaptureRoomStill)>
    void update(bool available,uint64_t revision,const screenshare::media::CaptureSelection& source,
                qint64 selfSeat,qint64 publication,const QSet<qint64>& seats,Send send,
                Capture capture=CaptureRoomStill,Clock::time_point now=Clock::now()){
        if(available!=available_ || revision!=revision_ || selfSeat!=selfSeat_ || publication!=publication_){
            if(!delivered_.isEmpty())send(QImage{},delivered_.values());
            available_=available;revision_=revision;selfSeat_=selfSeat;publication_=publication;
            if(pending_)job_.cancel();
            pendingSeats_.clear();delivered_.clear();nextCapture_=Clock::time_point::min();
        }
        if(pending_){
            if(!job_.isFinished())return;
            pending_=false;
            if(!pendingSeats_.isEmpty() && !job_.isCanceled()){
                const auto image=job_.result();
                if(!image.isNull()){
                    pendingSeats_.intersect(seats);
                    if(!pendingSeats_.isEmpty()){
                        send(image,pendingSeats_.values());
                        delivered_.unite(pendingSeats_);
                    }
                    nextCapture_=now+std::chrono::seconds(2);
                }
            }
            pendingSeats_.clear();
            job_={};
        }
        if(!available || !selfSeat || delivered_==seats)return;
        delivered_.intersect(seats);
        if(delivered_.size()==seats.size() || now<nextCapture_)return;
        // Seats identify individual connections. Freeze the audience before capture
        // so a later join or reconnect can never receive an earlier frame.
        pendingSeats_=seats-delivered_;
        nextCapture_=now+std::chrono::seconds(10); // Back off if capture fails.
        pending_=true;
        job_=capture(source);
    }
private:
    bool available_=false,pending_=false;
    qint64 selfSeat_=0,publication_=0;
    uint64_t revision_=0;
    QFuture<QImage> job_;
    QSet<qint64> pendingSeats_,delivered_;
    Clock::time_point nextCapture_=Clock::time_point::min();
};

#pragma once
#include "CapturePreviewImage.h"
#include "media/CaptureSelection.h"
#include <QFuture>
#include <QPromise>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QSet>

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
public:
    ~RoomStillPublisher(){if(pending_)job_.cancel();}
    template<class Send>
    void update(bool available,uint64_t revision,const screenshare::media::CaptureSelection& source,
                qint64 selfSeat,qint64 publication,const QSet<qint64>& seats,Send send){
        if(available!=available_ || revision!=revision_ || selfSeat!=selfSeat_ || publication!=publication_){
            if(!delivered_.isEmpty())send(QImage{},delivered_.values());
            available_=available;revision_=revision;selfSeat_=selfSeat;publication_=publication;++generation_;
            if(pending_)job_.cancel();
            image_={};delivered_.clear();attempt_.invalidate();lastSend_.invalidate();
        }
        if(pending_ && job_.isFinished()){
            pending_=false;
            if(jobGeneration_==generation_ && !job_.isCanceled())image_=job_.result();
            job_={};
        }
        if(!available || !selfSeat)return;
        if(image_.isNull()){
            if(!pending_ && (!attempt_.isValid() || attempt_.elapsed()>=10000)){
                attempt_.start();pending_=true;jobGeneration_=generation_;job_=CaptureRoomStill(source);
            }
            return;
        }
        if(delivered_==seats)return;
        delivered_.intersect(seats);
        if(delivered_.size()==seats.size() || (lastSend_.isValid() && lastSend_.elapsed()<2000))return;
        send(image_,(seats-delivered_).values());delivered_=seats;lastSend_.start();
    }
private:
    bool available_=false,pending_=false;
    qint64 selfSeat_=0,publication_=0;
    uint64_t revision_=0,generation_=0,jobGeneration_=0;
    QFuture<QImage> job_;QImage image_;QSet<qint64> delivered_;
    QElapsedTimer attempt_,lastSend_;
};

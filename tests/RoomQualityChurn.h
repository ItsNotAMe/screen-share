#pragma once
#include <array>

namespace room_performance {
// Columns identify persistent clients, zero means outside the room.
// Keep slot zero at 4K to observe interruptions caused by other clients.
constexpr int churnStages[][4]{
    {2160,1080,1440,720},
    {2160,720,1080,1440},
    {2160,1440,0,0},
    {2160,480,720,1080},
    {2160,1080,1440,0},
    {2160,1440,480,720},
    {2160,0,0,0},
    {2160,720,1080,1440},
    {2160,1080,1440,720},
};
inline const QualityTier& ChurnTier(int height){
    for(const auto& tier:kQualityTiers)if(tier.height==height)return tier;
    throw std::runtime_error("Invalid test resolution");
}
inline void ChurnMark(const QDir& sync,const QString& name,const std::string& id={}){
    QFile file(sync.filePath(name));
    Check(file.open(QIODevice::WriteOnly));
    Check(file.write(id.data(),id.size())==qint64(id.size()));
}
// Use the common Windows uptime clock so a slow process launch or room join
// can be distinguished from a delay after the first decoded frame.
inline void ChurnProgress(const QDir& sync,int slot,const QString& step){
    QFile file(sync.filePath(QString("startup-%1").arg(slot)));
    Check(file.open(QIODevice::WriteOnly|QIODevice::Append));
    const auto line=step.toUtf8()+"="+QByteArray::number(GetTickCount64())+"\n";
    Check(file.write(line)==line.size());
}
inline QJsonObject ChurnStartup(const QDir& sync,int slot){
    QFile file(sync.filePath(QString("startup-%1").arg(slot)));
    if(!file.open(QIODevice::ReadOnly))return {};
    const auto lines=file.readAll().split('\n');
    QJsonObject steps;
    const auto origin=lines.front().split('=').last().toULongLong();
    for(const auto& line:lines){
        const auto parts=line.split('=');
        if(parts.size()==2)steps[QString::fromUtf8(parts.first())]=qint64(parts.last().toULongLong()-origin);
    }
    return steps;
}
inline QJsonObject ChurnViewer(RoomApplication& app,const auto& panel,int slot,const auto& join,const auto& leave){
    Check(slot>=0 && slot<4);
    QDir sync(qEnvironmentVariable("SCREENSHARE_BENCH_SYNC"));
    ChurnProgress(sync,slot,"joined");
    QJsonArray samples;
    struct Delivery {
        QElapsedTimer clock;
        qint64 gap=0,last=0,frames=0,stamp=0,stampGap=0;
        int minHeight=2160;
    };
    auto stats=std::make_shared<Delivery>();
    int prior=0;
    qint64 longest=0;
    for(int stage=0;stage<int(std::size(churnStages));++stage){
        const auto& row=churnStages[stage];
        const auto prefix=QString::number(stage);
        Wait([&]{return sync.exists(prefix+".start");});
        const int height=row[slot];
        if(!height){
            if(prior){
                // Leave with a pending request while other clients change size.
                SelectQuality(app,QualityLimit::P2160);
                Dispatch(60);
                leave();
            }
            prior=0;
            continue;
        }
        QElapsedTimer elapsed;elapsed.start();
        if(!prior && stage>0)join();
        Wait([&]{return panel(false) && panel(false)->session().frameStatistics().received>=10;});
        if(!stage)ChurnProgress(sync,slot,"tenFrames");
        RoomSessionWindow* viewer=panel(false);
        auto& session=viewer->session();
        if(!slot && !prior){
            stats->clock.start();
            session.frameReady=[stats,present=session.frameReady](auto frame){
                const auto now=stats->clock.elapsed();
                if(now-stats->last>stats->gap){
                    stats->gap=now-stats->last;
                    stats->stampGap=stats->stamp?(frame.timestamp100ns-stats->stamp)/10000:0;
                }
                stats->stamp=frame.timestamp100ns;
                stats->last=now;
                ++stats->frames;
                stats->minHeight=std::min(stats->minHeight,int(frame.height));
                present(std::move(frame));
            };
        }
        if(prior!=height){
            if(prior && stage==1){
                SelectQuality(app,QualityLimit::P480);
                Dispatch(120);
            }
            SelectQuality(app,ChurnTier(height).limit);
        }
        const auto frames=stats->frames;
        const auto start=slot?0:stats->clock.elapsed();
        auto* video=dynamic_cast<VideoFrameWidget*>(viewer->findChild<QWidget*>("roomVideo"));
        Check(video);
        const QSize size((height*16/9)&~1,height);
        const auto before=session.frameStatistics();
        Wait([&]{
            Check(panel(false)==viewer);
            return video->videoSize()==size && session.frameStatistics().delivered>before.delivered;
        });
        const auto ready=elapsed.elapsed();
        if(!stage)ChurnProgress(sync,slot,"quality");
        ChurnMark(sync,prefix+"."+QString::number(slot),session.status().peerId);
        const auto initial=session.frameStatistics().delivered;
        QElapsedTimer stopWait;
        stopWait.start();
        while(!sync.exists(prefix+".stop")){
            if(stopWait.elapsed()>=15000)throw std::runtime_error("Timed out at stage "+std::to_string(stage)+" viewer "+std::to_string(slot));
            Dispatch(10);
        }
        Check(panel(false)==viewer && video->videoSize()==size && session.frameStatistics().delivered>initial);
        QJsonObject sample{{"height",height},{"readyMs",ready},{"stage",stage}};
        if(!slot){
            const auto end=stats->clock.elapsed();
            const auto gap=std::max(stats->gap,end-stats->last);
            const auto after=session.frameStatistics();
            sample["received"]=qint64(after.received-before.received);
            sample["replaced"]=qint64(after.replaced-before.replaced);
            sample["sessionMaxUiWaitMs"]=qint64(after.maxWaitUs/1000);
            if(stats->gap==gap && stats->stampGap>0)sample["timestampGapMs"]=stats->stampGap;
            sample["maxGapMs"]=gap;
            sample["fps"]=(stats->frames-frames)*1000.0/(end-start);
            longest=std::max(longest,gap);
            stats->gap=stats->stampGap=0;
        }
        samples.append(sample);
        prior=height;
    }
    QJsonObject result{{"samples",samples}};
    if(!slot){
        const auto duration=stats->clock.elapsed();
        result["fps"]=stats->frames*1000.0/duration;
        result["maxGapMs"]=longest;
        result["minHeight"]=stats->minHeight;
        if(stats->minHeight!=2160 || longest>=500 || result["fps"].toDouble()<=45)
            throw std::runtime_error("4K continuity failed: "+QJsonDocument(result).toJson(QJsonDocument::Compact).toStdString());
    }
    if(prior)leave();
    return result;
}
inline QJsonObject ChurnPublisher(const QUrl& origin,const QTemporaryDir& profiles,const auto& panel,
    const std::shared_ptr<MfHardwareSession>& gpu){
    QDir sync(profiles.path());
    std::array<QProcess,4> viewers;
    for(int i=0;i<4;++i){
        ChurnProgress(sync,i,"launch");
        StartViewer(viewers[i],origin,profiles.path(),i);
    }
    for(int stage=0;stage<int(std::size(churnStages));++stage){
        const auto& row=churnStages[stage];
        const auto prefix=QString::number(stage);
        ChurnMark(sync,prefix+".start");
        auto matches=[&]{
            for(auto& viewer:viewers)Check(viewer.state()!=QProcess::NotRunning);
            Check(panel(true));
            const auto status=panel(true)->session().status();
            const auto& peers=status.stream.peers;
            if(int(peers.size())!=std::count_if(std::begin(row),std::end(row),[](int h){return h!=0;}))return false;
            for(int i=0;i<4;++i){
                if(!row[i])continue;
                QFile file(sync.filePath(prefix+"."+QString::number(i)));
                if(!file.open(QIODevice::ReadOnly))return false;
                const auto id=file.readAll().toStdString();
                const auto it=std::find_if(peers.begin(),peers.end(),[&](const auto& p){return p.peerId==id;});
                if(it==peers.end())return false;
                const auto& video=it->receiver.observation;
                const int cap=ChurnTier(row[i]).videoBpsAt60;
                if(it->height!=row[i] || !video || it->receiver.stale || video->height!=row[i] ||
                   it->appliedVideoBitrateBps!=cap || it->allocatedVideoBitrateBps!=cap)return false;
            }
            return true;
        };
        QElapsedTimer wait;
        wait.start();
        while(!matches()){
            if(wait.elapsed()>=15000){
                std::string message="Not settled at stage "+std::to_string(stage);
                const auto status=panel(true)->session().status();
                for(const auto& p:status.stream.peers)message+=" sender "+std::to_string(p.height)+" receiver "+
                    std::to_string(p.receiver.observation?p.receiver.observation->height:0)+" cap "+std::to_string(p.appliedVideoBitrateBps);
                if(!stage)for(int i=0;i<4;++i)
                    message+=" viewer "+std::to_string(i)+" ms "+QJsonDocument(ChurnStartup(sync,i)).toJson(QJsonDocument::Compact).toStdString();
                throw std::runtime_error(message);
            }
            Dispatch(20);
        }
        Dispatch(800);
        Check(matches());
        ChurnMark(sync,prefix+".stop");
    }
    QJsonArray received;
    for(auto& viewer:viewers){
        Wait([&]{return viewer.state()==QProcess::NotRunning;});
        Check(viewer.exitStatus()==QProcess::NormalExit && viewer.exitCode()==0);
        auto summary=QJsonDocument::fromJson(viewer.readAllStandardOutput()).object();
        Check(!summary.isEmpty());
        summary["startupMs"]=ChurnStartup(sync,int(received.size()));
        received.append(summary);
    }
    Wait([&]{return panel(true) && panel(true)->session().status().stream.peers.empty();});
    Check(gpu->hardwareFrames.load() && !gpu->softwareFallbacks.load());
    return {{"viewers",received},{"softwareFallbacks",int(gpu->softwareFallbacks.load())}};
}
} // namespace room_performance

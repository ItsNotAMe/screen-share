#pragma once
#include "../tools/webrtc-proof/ImpairedPacketSocket.h"

// Opt-in on the same pinned network model as the standalone impairment proof.
// Shape only the incoming UDP media path of one viewer. Leave signaling intact.
namespace room_performance {
constexpr int networkSlot=1; // the 1080p viewer
struct LinkPhase {
    const char* name;
    int seconds,kbps,delayMs,jitterMs,loss;
};
constexpr std::array phases{
    LinkPhase{"baseline",6,20000,0,0,0},
    LinkPhase{"slow",10,1500,25,0,0},
    LinkPhase{"unstable",9,12000,45,15,5},
    LinkPhase{"restored",6,20000,0,0,0},
    LinkPhase{"outage",13,20000,0,0,100},
    LinkPhase{"recovery",14,20000,0,0,0}
};

inline QJsonObject NetworkViewer(RoomApplication& app,const auto& panel,int slot,
                                const std::shared_ptr<proof::LinkControl>& link) {
    Wait([&]{return panel(false) && panel(false)->session().frameStatistics().received>=10;});
    const auto& tier=MixedTier(0,slot);
    SelectQuality(app,tier.limit);
    const QDir sync(qEnvironmentVariable("SCREENSHARE_BENCH_SYNC"));
    Wait([&]{return sync.exists("start");});
    RoomSessionWindow* viewer=panel(false);
    Check(viewer);
    auto* video=dynamic_cast<VideoFrameWidget*>(viewer->findChild<QWidget*>("roomVideo"));
    Check(video && video->videoSize()==QSize(tier.width,tier.height));
    // Time actual UI callbacks so several frames arriving in one event-loop
    // turn don't hide a freeze. Preserve the real renderer and room preview.
    struct Delivery {
        QElapsedTimer clock;
        qint64 last=0,gap=0,first=-1;
        int maxHeight=0;
    };
    auto delivery=std::make_shared<Delivery>();
    auto& clock=delivery->clock;
    clock.start();
    auto& session=viewer->session();
    const auto present=session.frameReady;
    session.frameReady=[delivery,present](auto frame){
        const auto now=delivery->clock.elapsed();
        delivery->gap=std::max(delivery->gap,now-delivery->last);
        if(delivery->first<0)delivery->first=now;
        delivery->last=now;
        delivery->maxHeight=std::max(delivery->maxHeight,int(frame.height));
        present(std::move(frame));
    };
    QJsonArray samples;
    int seconds=0;
    for(const auto& phase:phases){
        webrtc::BuiltInNetworkBehaviorConfig config;
        config.link_capacity=webrtc::DataRate::KilobitsPerSec(phase.kbps);
        config.queue_length_packets=phase.kbps==1500 ? 48 : 256;
        config.queue_delay_ms=phase.delayMs;
        config.delay_standard_deviation_ms=phase.jitterMs;
        config.loss_percent=phase.loss;
        link->Set(config);
        const auto lost=link->lost.load(),overflow=link->overflow.load(),bytes=link->deliveredBytes.load();
        const auto start=session.frameStatistics().delivered;
        uint64_t previous=start;
        double began=clock.nsecsElapsed()*1e-9;
        delivery->gap=0;
        delivery->maxHeight=0;
        delivery->first=-1;
        QJsonArray frames;
        for(int i=0;i<phase.seconds;++i){
            const auto prior=previous;
            ++seconds;
            const auto remaining=seconds*1000-clock.elapsed();
            if(remaining>0)Dispatch(int(remaining));
            Check(panel(false)==viewer);
            previous=session.frameStatistics().delivered;
            frames.append(int(previous-prior));
        }
        const auto elapsed=clock.nsecsElapsed()*1e-9-began;
        const auto maxGap=std::max(delivery->gap,clock.elapsed()-delivery->last);
        const auto first=delivery->first<0 ? -1 : delivery->first-qint64(began*1000);
        samples.append(QJsonObject{{"phase",phase.name},{"fps",(previous-start)/elapsed},
            {"maxHeight",delivery->maxHeight},{"frames",frames},{"longestGapMs",maxGap},{"firstFrameMs",first},
            {"lost",qint64(link->lost.load()-lost)},{"overflow",qint64(link->overflow.load()-overflow)},
            {"ingressMbps",(link->deliveredBytes.load()-bytes)*8/elapsed/1e6}});
        Check(delivery->maxHeight<=tier.height);
        if(&phase==&phases.back()){
            Check(video->videoSize()==QSize(tier.width,tier.height) && frames.last().toInt()>0);
        }
        if(slot!=networkSlot){
            Check(video->videoSize()==QSize(tier.width,tier.height));
            Check(maxGap<500 && previous-start>=phase.seconds*45u);
        }
    }
    session.frameReady=present;
    if(link->invalid || (slot==networkSlot && !link->lost))
        throw std::runtime_error("Invalid simulated path, peak sockets="+std::to_string(link->peakSockets.load())+
            ", lost="+std::to_string(link->lost.load()));
    Wait([&]{return sync.exists("finished");});
    return {{"height",tier.height},{"peakSockets",int(link->peakSockets.load())},{"samples",samples}};
}

inline QJsonObject NetworkPublisher(const QUrl& origin,const QTemporaryDir& profiles,
    const auto& panel,const std::shared_ptr<MfHardwareSession>& gpu) {
    std::array<QProcess,mixedLimits.size()> viewers;
    for(int i=0;i<int(viewers.size());++i)StartViewer(viewers[i],origin,profiles.path(),i);
    auto snapshot=[&]{
        for(auto& viewer:viewers)Check(viewer.state()!=QProcess::NotRunning);
        Check(panel(true));
        return panel(true)->session().status().stream.peers;
    };
    std::array<std::string,mixedLimits.size()> ids;
    Wait([&]{
        const auto peers=snapshot();
        if(peers.size()!=viewers.size())return false;
        for(int i=0;i<int(ids.size());++i){
            const auto& tier=MixedTier(0,i);
            const auto p=std::find_if(peers.begin(),peers.end(),[&](const auto& p){return p.height==tier.height;});
            if(p==peers.end() || !p->receiver.observation || p->receiver.observation->height!=tier.height ||
                p->appliedVideoBitrateBps!=tier.videoBpsAt60 || !p->transportSendBps)return false;
            ids[i]=p->peerId;
        }
        return true;
    });
    Dispatch(3000);
    auto mark=[&](const QString& name){
        QFile marker(profiles.filePath(name));
        Check(marker.open(QIODevice::WriteOnly));
    };
    mark("start");
    QElapsedTimer clock;clock.start();
    QJsonArray samples;
    int seconds=0;
    bool restarted=false;
    for(const auto& phase:phases){
        std::array<double,mixedLimits.size()> upload{};
        const auto cpu=CpuSeconds();
        const double began=clock.nsecsElapsed()*1e-9;
        std::array<int,mixedLimits.size()> polls{};
        double restart=0;
        int disconnected=0;
        int maxCap=0,maxHeight=0;
        seconds+=phase.seconds;
        while(clock.elapsed()<seconds*1000){
            Dispatch(100);
            const auto peers=snapshot();
            for(int i=0;i<int(ids.size());++i){
                const auto& tier=MixedTier(0,i);
                const auto p=std::find_if(peers.begin(),peers.end(),[&](const auto& p){return p.peerId==ids[i];});
                if(i!=networkSlot){
                    Check(p!=peers.end() && p->height==tier.height && p->width==tier.width &&
                        p->appliedVideoBitrateBps==tier.videoBpsAt60 && p->recovery.state==PeerLifecycleState::Connected &&
                        p->recovery.restartRevision==0 && p->transportSendBps);
                }
                if(i==networkSlot){
                    if(p==peers.end() || p->recovery.state!=PeerLifecycleState::Connected)++disconnected;
                    if(p!=peers.end()){
                        restart=std::max(restart,double(p->recovery.restartRevision));
                        maxCap=std::max(maxCap,p->appliedVideoBitrateBps);
                        maxHeight=std::max(maxHeight,p->height);
                    }
                }
                if(p!=peers.end() && p->transportSendBps){
                    upload[i]+=*p->transportSendBps;
                    ++polls[i];
                }
            }
        }
        const auto& limit=MixedTier(0,networkSlot);
        Check(maxCap<=limit.videoBpsAt60 && maxHeight<=limit.height);
        restarted|=restart>0;
        const double elapsed=clock.nsecsElapsed()*1e-9-began;
        QJsonObject rates;
        for(int i=0;i<int(ids.size());++i)if(polls[i])
            rates.insert(QString::number(MixedTier(0,i).height),upload[i]/polls[i]/1e6);
        samples.append(QJsonObject{{"phase",phase.name},{"uploadMbps",rates},{"restart",restart},{"disconnected",disconnected},
            {"maxCapMbps",maxCap/1e6},{"maxHeight",maxHeight},
            {"cpuPercent",(CpuSeconds()-cpu)*100/(elapsed*GetActiveProcessorCount(ALL_PROCESSOR_GROUPS))}});
    }
    Check(restarted);
    mark("finished");
    QJsonArray results;
    for(auto& viewer:viewers){
        Wait([&]{return viewer.state()==QProcess::NotRunning;});
        Check(viewer.exitStatus()==QProcess::NormalExit && viewer.exitCode()==0);
        const auto result=QJsonDocument::fromJson(viewer.readAllStandardOutput()).object();
        Check(!result.isEmpty());
        results.append(result);
    }
    return {{"viewers",results},{"publisher",samples},{"softwareFallbacks",int(gpu->softwareFallbacks.load())}};
}
} // namespace room_performance

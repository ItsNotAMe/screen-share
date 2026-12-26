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
constexpr std::array viewerPhases{
    LinkPhase{"baseline",6,20000,0,0,0},
    LinkPhase{"slow",10,1500,25,0,0},
    LinkPhase{"unstable",9,12000,45,15,5},
    LinkPhase{"restored",6,20000,0,0,0},
    LinkPhase{"outage",13,20000,0,0,100},
    LinkPhase{"recovery",14,20000,0,0,0}
};

constexpr std::array uploadPhases{
    LinkPhase{"baseline",6,100000,5,0,0},
    LinkPhase{"limited",16,20000,5,0,0},
    LinkPhase{"severe",16,8000,5,0,0},
    LinkPhase{"recovery",27,100000,5,0,0}
};
inline auto LinkConfig(const LinkPhase& phase) {
    webrtc::BuiltInNetworkBehaviorConfig config;
    config.link_capacity=webrtc::DataRate::KilobitsPerSec(phase.kbps);
    config.queue_length_packets=phase.kbps==1500 ? 48 : 256;
    config.queue_delay_ms=phase.delayMs;
    config.delay_standard_deviation_ms=phase.jitterMs;
    config.loss_percent=phase.loss;
    return config;
}
inline std::span<const LinkPhase> NetworkPhases(bool uplink) {
    if(uplink)return uploadPhases;
    return viewerPhases;
}

inline QJsonObject NetworkViewer(RoomApplication& app,const auto& panel,int slot,
                                const std::shared_ptr<proof::LinkControl>& link,bool uplink) {
    const auto phases=NetworkPhases(uplink);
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
        if(!uplink)link->Set(LinkConfig(phase));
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
        if(uplink)Check(maxGap<1500 && previous>start);
        if(&phase==&phases.back()){
            if(video->videoSize()!=QSize(tier.width,tier.height) || frames.last().toInt()<=0)
                throw std::runtime_error("Failed recovery at "+std::to_string(tier.height)+": "+
                    QJsonDocument(samples).toJson(QJsonDocument::Compact).toStdString());
        }
        if(!uplink && slot!=networkSlot){
            Check(video->videoSize()==QSize(tier.width,tier.height));
            Check(maxGap<500 && previous-start>=phase.seconds*45u);
        }
    }
    session.frameReady=present;
    if(link->invalid || (!uplink && slot==networkSlot && !link->lost))
        throw std::runtime_error("Invalid simulated path, peak sockets="+std::to_string(link->peakSockets.load())+
            ", lost="+std::to_string(link->lost.load()));
    Wait([&]{return sync.exists("finished");});
    return {{"height",tier.height},{"peakSockets",int(link->peakSockets.load())},{"samples",samples}};
}

inline QJsonObject NetworkPublisher(const QUrl& origin,const QTemporaryDir& profiles,
    const auto& panel,const std::shared_ptr<MfHardwareSession>& gpu,const std::shared_ptr<proof::LinkControl>& uplink) {
    const auto phases=NetworkPhases(bool(uplink));
    std::array<QProcess,mixedLimits.size()> viewers;
    for(int i=0;i<int(viewers.size());++i)StartViewer(viewers[i],origin,profiles.path(),i);
    auto snapshot=[&]{
        for(auto& viewer:viewers)Check(viewer.state()!=QProcess::NotRunning);
        Check(panel(true));
        return panel(true)->session().status().stream.peers;
    };
    std::array<std::string,mixedLimits.size()> ids;
    QElapsedTimer gathering;gathering.start();
    Wait([&]{
        const auto peers=snapshot();
        if(uplink && gathering.elapsed()>13000){
            std::string summary;
            for(auto& p:peers)summary+=" "+std::to_string(p.height)+"/"+std::to_string(p.appliedVideoBitrateBps);
            throw std::runtime_error("Uplink setup failed, peak sockets="+std::to_string(uplink->peakSockets.load())+
                ", delivered="+std::to_string(uplink->deliveredBytes.load())+", peers:"+summary);
        }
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
        if(uplink)uplink->Set(LinkConfig(phase));
        const auto bytes=uplink ? uplink->deliveredBytes.load() : 0;
        const auto drops=uplink ? uplink->overflow.load() : 0;
        QJsonArray trace;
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
            QJsonObject point;
            for(int i=0;i<int(ids.size());++i){
                const auto& tier=MixedTier(0,i);
                const auto p=std::find_if(peers.begin(),peers.end(),[&](const auto& p){return p.peerId==ids[i];});
                if(uplink){
                    Check(p!=peers.end() && p->recovery.state==PeerLifecycleState::Connected && !p->recovery.restartRevision);
                    if(trace.size()<=int(clock.nsecsElapsed()*1e-9-began)){
                        const auto& s=p->sender;
                        point.insert(QString::number(tier.height),QJsonObject{
                            {"target",s.targetVideoBps.value_or(0)},{"fps",s.encodedFps.value_or(0)},
                            {"rtt",s.rttMs.value_or(0)},{"loss",s.lossFraction.value_or(0)},
                            {"height",p->height},{"cap",p->appliedVideoBitrateBps},
                            {"available",s.availableOutgoingBps.value_or(0)},{"payload",double(s.payloadBps.value_or(0))}});
                    }
                }else if(i!=networkSlot){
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
            if(!point.isEmpty())trace.append(point);
        }
        const auto& limit=MixedTier(0,networkSlot);
        Check(maxCap<=limit.videoBpsAt60 && maxHeight<=limit.height);
        restarted|=restart>0;
        const double elapsed=clock.nsecsElapsed()*1e-9-began;
        QJsonObject rates;
        for(int i=0;i<int(ids.size());++i)if(polls[i])
            rates.insert(QString::number(MixedTier(0,i).height),upload[i]/polls[i]/1e6);
        const double delivered=uplink ? (uplink->deliveredBytes.load()-bytes)*8/elapsed/1e6 : 0;
        if(uplink)Check(delivered>0 && delivered<phase.kbps*0.0011);
        samples.append(QJsonObject{{"phase",phase.name},{"deliveredMbps",delivered},{"trace",trace},
            {"dropped",uplink ? qint64(uplink->overflow.load()-drops) : 0},{"uploadMbps",rates},{"restart",restart},{"disconnected",disconnected},
            {"maxCapMbps",maxCap/1e6},{"maxHeight",maxHeight},
            {"cpuPercent",(CpuSeconds()-cpu)*100/(elapsed*GetActiveProcessorCount(ALL_PROCESSOR_GROUPS))}});
    }
    if(!uplink)Check(restarted);
    mark("finished");
    QJsonArray results;
    for(auto& viewer:viewers){
        Wait([&]{return viewer.state()==QProcess::NotRunning;});
        if(viewer.exitStatus()!=QProcess::NormalExit || viewer.exitCode()!=0)
            throw std::runtime_error("Network viewer failed: "+QJsonDocument(samples).toJson(QJsonDocument::Compact).toStdString());
        const auto result=QJsonDocument::fromJson(viewer.readAllStandardOutput()).object();
        Check(!result.isEmpty());
        results.append(result);
    }
    if(uplink && uplink->invalid)throw std::runtime_error("Invalid shared queue, peak sockets="+
        std::to_string(uplink->peakSockets.load())+", "+QJsonDocument(samples).toJson(QJsonDocument::Compact).toStdString());
    return {{"viewers",results},{"publisher",samples},{"softwareFallbacks",int(gpu->softwareFallbacks.load())}};
}
} // namespace room_performance

#pragma once
#include <array>

// One synthetic 4K publisher and up to four real room clients on a private
// desktop. One process per participant keeps their CPU clocks independent.
namespace room_performance {
constexpr std::array mixedLimits{QualityLimit::P2160,QualityLimit::P1080,QualityLimit::P1440,QualityLimit::P720};
constexpr std::array mixedCounts{1,2,4,4};

inline const QualityTier& MixedTier(int stage,int slot) {
    return *QualityTierFor(stage==3 && slot==0 ? QualityLimit::P480 : mixedLimits.at(slot));
}
inline QJsonObject MixedViewer(RoomApplication& app,const auto& panel) {
    const int slot=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_SLOT");
    QDir sync(qEnvironmentVariable("SCREENSHARE_BENCH_SYNC"));
    QJsonArray samples;
    auto marker=[&](const QString& name){
        QElapsedTimer deadline;deadline.start();
        while(!sync.exists(name)){
            Check(panel(false) && deadline.elapsed()<25000);
            Dispatch(20);
        }
    };
    for(int stage=0;stage<int(mixedCounts.size());++stage){
        if(slot>=mixedCounts[stage])continue;
        const auto& tier=MixedTier(stage,slot);
        if(samples.isEmpty() || (stage==3 && slot==0))SelectQuality(app,tier.limit);
        marker(QString::number(stage)+".start");
        RoomSessionWindow* viewer=panel(false);
        Check(viewer);
        auto* video=dynamic_cast<VideoFrameWidget*>(viewer->findChild<QWidget*>("roomVideo"));
        const QSize expected((tier.height*16/9)&~1,tier.height);
        Check(video && video->videoSize()==expected);
        auto& session=viewer->session();
        const auto frames=session.frameStatistics();
        const auto cpu=CpuSeconds();
        QElapsedTimer wall;wall.start();
        marker(QString::number(stage)+".stop");
        const auto seconds=wall.nsecsElapsed()*1e-9;
        const auto used=CpuSeconds()-cpu;
        Check(viewer==panel(false) && video->videoSize()==expected);
        const auto after=session.frameStatistics();
        Check(after.delivered>frames.delivered);
        samples.append(QJsonObject{{"stage",stage},{"height",tier.height},
            {"receivedFps",(after.received-frames.received)/seconds},
            {"deliveredFps",(after.delivered-frames.delivered)/seconds},
            {"viewerCpuPercent",used*100/(seconds*GetActiveProcessorCount(ALL_PROCESSOR_GROUPS))}});
    }
    return {{"samples",samples}};
}

inline auto SystemTimes() {
    FILETIME idle,kernel,user;
    Check(GetSystemTimes(&idle,&kernel,&user));
    auto ticks=[](FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
    return std::pair{ticks(idle),ticks(kernel)+ticks(user)};
}
inline QJsonObject MixedPublisher(const QUrl& origin,const QTemporaryDir& profiles,
    const std::shared_ptr<MfHardwareSession>& gpu,const auto& panel) {
    std::array<QProcess,mixedLimits.size()> viewers;
    int count=0;
    const auto cpus=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    QJsonArray stages;
    for(int stage=0;stage<int(mixedCounts.size());++stage){
        while(count<mixedCounts[stage]){
            StartViewer(viewers[count],origin,profiles.path(),count);
            ++count;
        }
        auto marker=[&](const QString& suffix){
            QFile file(profiles.filePath(QString::number(stage)+suffix));
            Check(file.open(QIODevice::WriteOnly));
        };
        auto snapshot=[&]{
            for(int i=0;i<count;++i)Check(viewers[i].state()!=QProcess::NotRunning);
            Check(panel(true));
            auto peers=panel(true)->session().status().stream.peers;
            std::sort(peers.begin(),peers.end(),[](const auto& a,const auto& b){return a.height>b.height;});
            return peers;
        };
        std::vector<QualityTier> expected;
        for(int i=0;i<count;++i)expected.push_back(MixedTier(stage,i));
        std::sort(expected.begin(),expected.end(),[](auto a,auto b){return a.height>b.height;});
        auto matches=[&](const auto& peers){
            if(int(peers.size())!=count)return false;
            for(int i=0;i<count;++i){
                const auto& p=peers[i];
                const auto& video=p.receiver.observation;
                const auto& tier=expected[i];
                const int width=(tier.height*16/9)&~1;
                if(p.height!=tier.height || p.width!=width || !video || p.receiver.stale ||
                    video->height!=tier.height || video->width!=width ||
                    p.appliedVideoBitrateBps!=tier.videoBpsAt60 || p.allocatedVideoBitrateBps!=tier.videoBpsAt60)return false;
            }
            return true;
        };
        Wait([&]{return matches(snapshot());});
        Dispatch(3000);
        const auto initial=snapshot();
        Check(matches(initial));
        auto previous=initial;
        struct Rates { double upload=0,video=0,fps=0; int samples=0; };
        std::array<Rates,mixedLimits.size()> rates{};
        marker(".start");
        gpu->maxFrameMicroseconds=0;
        const auto system=SystemTimes();
        const auto encoded=gpu->hardwareFrames.load();
        const auto cpu=CpuSeconds();
        QElapsedTimer wall;wall.start();
        while(wall.elapsed()<8100){
            Dispatch(50);
            const auto peers=snapshot();
            Check(matches(peers));
            for(int i=0;i<count;++i){
                const auto& p=peers[i];
                Check(p.peerId==initial[i].peerId);
                if(p.sender.framesEncoded==previous[i].sender.framesEncoded)continue;
                Check(p.sender.framesEncoded && p.sender.encodedFps && p.sender.payloadBps && p.transportSendBps);
                auto& r=rates[i];
                r.upload+=*p.transportSendBps;
                r.video+=*p.sender.payloadBps;
                r.fps+=*p.sender.encodedFps;
                ++r.samples;
            }
            previous=peers;
        }
        const auto seconds=wall.nsecsElapsed()*1e-9;
        const auto used=CpuSeconds()-cpu;
        const auto fps=(gpu->hardwareFrames.load()-encoded)/seconds;
        const auto after=SystemTimes();
        marker(".stop");
        QJsonArray streams;
        double upload=0;
        for(int i=0;i<count;++i){
            const auto& r=rates[i];
            const auto& p=previous[i];
            Check(r.samples>=7 && p.delivery.delivered>initial[i].delivery.delivered);
            upload+=r.upload/r.samples;
            streams.append(QJsonObject{{"height",p.height},{"encodedFps",r.fps/r.samples},
                {"uploadMbps",r.upload/r.samples/1e6},{"videoMbps",r.video/r.samples/1e6},
                {"ceilingMbps",p.appliedVideoBitrateBps/1e6},{"reports",r.samples},
                {"delivered",int(p.delivery.delivered-initial[i].delivery.delivered)},
                {"maxHandoffMs",p.delivery.maxHandoffAge.count()/1e6},
                {"gpuBusyDrops",int(p.source.gpuBusyDrops-initial[i].source.gpuBusyDrops)},
                {"dropped",int(p.source.dropped-initial[i].source.dropped)},
                {"replaced",int(p.delivery.replaced-initial[i].delivery.replaced)},
                {"readbacks",int(p.source.gpuReadbackFallbacks-initial[i].source.gpuReadbackFallbacks)}});
        }
        stages.append(QJsonObject{{"streams",streams},{"seconds",seconds},{"uploadMbps",upload/1e6},
            {"systemCpuPercent",100.0-100.0*(after.first-system.first)/(after.second-system.second)},
            {"hardwareEncodeFps",fps},{"maxHardwareFrameMs",gpu->maxFrameMicroseconds.load()/1000.0},
            {"cpuPercent",used*100/(seconds*cpus)},{"cpuMsPerSecond",used*1000/seconds},
            {"softwareFallbacks",int(gpu->softwareFallbacks.load())}});
    }
    QJsonArray received;
    for(auto& viewer:viewers){
        Wait([&]{return viewer.state()==QProcess::NotRunning;});
        Check(viewer.exitStatus()==QProcess::NormalExit && viewer.exitCode()==0);
        const auto reply=QJsonDocument::fromJson(viewer.readAllStandardOutput()).object();
        Check(!reply.isEmpty());
        received.append(reply);
    }
    return {{"captureContention",qEnvironmentVariableIntValue("SCREENSHARE_BENCH_CAPTURE_CONTENTION")==1},
            {"textured",qEnvironmentVariableIsSet("SCREENSHARE_BENCH_TEXTURE")},{"sourceHeight",2160},{"logicalProcessors",int(cpus)},{"stages",stages},{"viewers",received}};
}
} // namespace room_performance

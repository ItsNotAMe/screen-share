#pragma once
#include "media/webrtc/MfHardwareSession.h"
#include "media/audio/PcmBlockPacer.h"
#include "ui/RoomVoiceBar.h"
#include <QElapsedTimer>
#include <bit>
#include <future>
#include <thread>

// Opt-in load test for RoomUiTests. Run two normal Qt dispatchers on the
// private desktop so the measured process never counts the other participant.
namespace room_performance {
// Distinct, amplitude-modulated signals for each caller. Reusing the screen's
// test tone here causes echo cancellation to suppress the benchmark input.
class Microphone final : public PcmCaptureEndpoint {
    PcmBlockPacer pace_;
    int pitch_;
    double phase_=0;
    unsigned block_=0;
public:
    explicit Microphone(bool peer):pitch_(peer?170:245){}
    void Start() override {pace_.Start();}
    uint32_t DelayMs() const override {return 0;}
    bool Read(PcmBlock& block,std::stop_token stop) override {
        if(!pace_.Wait(stop))return false;
        const auto step=6.283185307*(pitch_+30*std::sin(block_*.13))/48000;
        const auto gain=4500+3500*std::sin(block_++*.29);
        for(size_t i=0;i<block.size();i+=2){
            phase_+=step;
            block[i]=block[i+1]=int16_t(gain*(std::sin(phase_)+.45*std::sin(phase_*3)+.25*std::sin(phase_*5)));
        }
        return true;
    }
};
// Test only. Place the chosen worker and two normal-priority competitors
// on one processor. Suppress temporary wake boosts only on the tested worker.
class WorkerContention {
public:
    void Bind() {
        if(worker_!=GetCurrentThreadId()){
            DWORD_PTR mask,system;
            Check(GetProcessAffinityMask(GetCurrentProcess(),&mask,&system) && mask);
            const auto cpu=DWORD_PTR(1)<<(std::bit_width(mask)-1);
            Check(SetThreadAffinityMask(GetCurrentThread(),cpu)!=0);
            Check(SetThreadPriorityBoost(GetCurrentThread(),TRUE));
            while(pressure_.size()<2){
                std::promise<bool> pinned;
                auto ready=pinned.get_future();
                pressure_.emplace_back([cpu,pin=std::move(pinned)](std::stop_token stop) mutable {
                    const bool ok=SetThreadAffinityMask(GetCurrentThread(),cpu)!=0;
                    pin.set_value(ok);
                    while(ok && !stop.stop_requested())YieldProcessor();
                });
                Check(ready.get());
            }
            worker_=GetCurrentThreadId();
        }
    }
private:
    DWORD worker_=0;
    std::vector<std::jthread> pressure_;
};
struct Texture final : CaptureResource {
    webrtc::scoped_refptr<D3dVideoFrameBuffer> buffer;
};
class Pattern final : public ICaptureSource {
    std::vector<std::shared_ptr<Texture>> pool_;
    CaptureCadence cadence_{60};
    size_t index_=0;
    WorkerContention pressure_;
public:
    Pattern(const std::shared_ptr<D3dVideoDevice>& gpu, QSize size) {
        // Immutable, pre-uploaded moving pattern. Exclude scene generation
        // from timed samples and keep the real encoder input on the GPU.
        const int w=size.width(),h=size.height();
        std::vector<uint8_t> nv12(w*h*3/2,128);
        // The optional texture moves with the gradient, so each run sees
        // identical fine detail. The same 24-frame loop repeats seamlessly.
        const bool textured=qEnvironmentVariableIsSet("SCREENSHARE_BENCH_TEXTURE");
        for(int t=0;t<24;++t){
            for(int y=0;y<h;++y) for(int x=0;x<w;++x){
                const auto column=(x+4*t)%96;
                uint32_t noise=uint32_t(y*96+column)*2654435761u;
                noise^=noise>>16;
                noise*=2246822519u;
                const int detail=textured ? int(noise>>26)-26 : 0;
                nv12[y*w+x]=uint8_t(28+((column+y/2)%96)+((x/64+y/36)%2)*80+detail);
            }
            auto frame=std::make_shared<Texture>();
            frame->buffer=gpu->UploadNv12(w,h,nv12);
            pool_.push_back(std::move(frame));
        }
    }
    void Start() override {
        if(qEnvironmentVariableIntValue("SCREENSHARE_BENCH_CAPTURE_CONTENTION")==1)pressure_.Bind();
        cadence_.Reset();
    }
    std::optional<CaptureSample> Poll() override {
        const auto now=std::chrono::steady_clock::now();
        if(!cadence_.Due(now))return {};
        cadence_.Sampled(now);
        return CaptureSample{pool_[index_++%pool_.size()],now};
    }
    bool Closed() const override {return false;}
    void Retire() noexcept override {}
    void Rebuild() override {Start();}
};

inline QtRoomSession::Factory Runtime(std::shared_ptr<MfHardwareSession> gpu, QSize size, MediaEngine::PacketFactory packets) {
    return [gpu,size,packets](WindowsRoomRuntimeOptions config)->RoomRuntimeFactory {
        return [gpu,config,size,packets](auto identity,auto send){
            NativeRoomRuntimeOptions options;
            options.preferences.resolution=ResolutionMode::Fixed;
            options.preferences.width=size.width();
            options.preferences.height=size.height();
            options.viewerQuality=config.viewerQuality;
            options.frames=config.frames;
            options.presentation=config.presentation;
            auto endpoints=proof::SyntheticAudio(std::make_shared<proof::AudioEvidence>());
            if(identity.host){
                options.audioSwitch=std::make_shared<AudioSwitchControl>(AudioSelection{AudioKind::SharedSource},endpoints.capture);
                endpoints.capture=[control=options.audioSwitch]{return std::make_unique<SwitchablePcmCapture>(control);};
            }else{
                options.playback=std::make_shared<PlaybackControl>(PlaybackSelection{},endpoints.playout,
                    [echo=config.echoReference](const PcmBlock& block){echo->Push(RoomEchoReference::Source::Watched,block);});
                endpoints.playout=[control=options.playback]{return std::make_unique<ControlledPcmPlayout>(control);};
            }
            options.engine=[gpu,endpoints,packets,viewer=!identity.host,retirement=options.encoderRetirement]{
                MfVideoDecoderFactory::DeviceFactory device;
                if(viewer)device=MfVideoDecoderFactory::PrepareViewerDevice();
                return std::make_unique<MediaEngine>(CreatePcmAudioDeviceModule(endpoints,std::make_shared<PcmAudioDiagnostics>()),
                    std::make_unique<MfVideoEncoderFactory>(gpu,nullptr,retirement),std::make_unique<MfVideoDecoderFactory>(true,std::move(device)),packets);
            };
            if(identity.host){
                Check(bool(gpu));
                options.capture=[gpu,size]{return std::make_unique<Pattern>(gpu->device,size);};
            }
            options.deliver=[](auto& source,const CaptureSample& sample){
                source.PushBuffer(std::static_pointer_cast<Texture>(sample.resource)->buffer,sample.capturedAt,0);
            };
            return CreateNativeRoomRuntime(identity,std::move(send),std::move(options));
        };
    };
}
inline void Dispatch(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms,Qt::PreciseTimer,&loop,&QEventLoop::quit);
    loop.exec();
}
inline double CpuSeconds() {
    FILETIME start,end,kernel,user;
    Check(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user));
    auto ticks=[](FILETIME t){return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
    return (ticks(kernel)+ticks(user))*1e-7;
}
inline void StartViewer(QProcess& other,const QUrl& origin,const QString& sync,int slot=0) {
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("SCREENSHARE_BENCH_SYNC",sync);
    env.insert("SCREENSHARE_BENCH_SLOT",QString::number(slot));
    other.setProcessEnvironment(env);
    other.setCreateProcessArgumentsModifier([](auto* args){args->flags|=CREATE_NO_WINDOW;});
    other.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    other.start(QCoreApplication::applicationFilePath(),{origin.toString(),"room-performance","peer"});
    Check(other.waitForStarted());
}
inline void SelectQuality(RoomApplication& app,QualityLimit quality) {
    auto* limit=app.window().findChild<QComboBox*>("viewerQuality");
    Check(limit);
    Wait([&]{return limit->findData(int(quality))>=0;});
    const int index=limit->findData(int(quality));
    limit->setCurrentIndex(index);
    limit->activated(index);
}
} // namespace room_performance
#include "RoomMixedQuality.h"
#include "RoomQualityChurn.h"
#ifdef SCREENSHARE_ROOM_NETWORK_TEST
#include "RoomViewerNetwork.h"
#endif
namespace room_performance {
inline void StartPublisher(const auto& button,const auto& panel){
    button("shareRoomScreen")->click();
    auto* confirm=button("confirmSourceSelection");
    Check(confirm && confirm->isEnabled());
    confirm->click();
    Wait([&]{return panel(true) && panel(true)->session().status().phase==RoomPhase::Active;});
}
// Each participant runs in a separate process. Markers synchronize
// quality changes without requiring a fixed connection startup time.
inline QJsonObject MeasureQuality(const QUrl& origin,bool peer,const QTemporaryDir& profiles,
    RoomApplication& app,const std::shared_ptr<MfHardwareSession>& gpu,QSize size,
    const auto& button,const auto& panel) {
    std::vector<QualityTier> tiers;
    const bool contention=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_ENCODER_CONTENTION")==1;
    const bool mixed=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_MIXED")==1;
    const int maximum=contention ? 720 : size.height();
    for(const auto& tier:kQualityTiers)if(tier.height<=maximum)tiers.push_back(tier);
    if(!qEnvironmentVariableIsSet("SCREENSHARE_REVERSE_LOAD"))std::reverse(tiers.begin(),tiers.end());
    const auto cpus=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    QJsonArray samples;
    QProcess other;
    if(!peer){
        StartPublisher(button,panel);
        if(!mixed)StartViewer(other,origin,profiles.path());
    }else{
        Wait([&]{return panel(false) && panel(false)->session().frameStatistics().received>=10;});
    }
    if(mixed){
        Check(size.height()==2160 && !contention);
        auto result=peer ? MixedViewer(app,panel) : MixedPublisher(origin,profiles,gpu,panel);
        button("leaveSharedRoom")->click();
        Wait([&]{return !app.browser()->inRoom();});
        return result;
    }
    for(const auto& tier:tiers){
        const int h=tier.height;
        const int w=(h*16/9)&~1; // The 16:9 fit rounds down to even NV12 dimensions.
        const QString marker=QString::number(h)+".done";
        if(peer){
            SelectQuality(app,tier.limit);
            const auto file=QDir(qEnvironmentVariable("SCREENSHARE_BENCH_SYNC")).filePath(marker);
            QElapsedTimer timeout;timeout.start();
            while(!QFileInfo::exists(file)){
                Check(panel(false) && timeout.elapsed()<25000);
                Dispatch(50);
            }
        }else{
            auto read=[&]() -> PeerStreamStatus {
                Check(other.state()!=QProcess::NotRunning);
                const auto status=panel(true)->session().status();
                return status.stream.peers.empty()? PeerStreamStatus{} : status.stream.peers.front();
            };
            auto matches=[&](const PeerStreamStatus& p){
                const auto& video=p.receiver.observation;
                return p.width==w && p.height==h && video && video->width==w && video->height==h;
            };
            Wait([&]{return matches(read());});
            Dispatch(2500);
            auto next=[&](uint32_t prior){
                PeerStreamStatus p;
                QElapsedTimer deadline;deadline.start();
                do {
                    Dispatch(50);
                    p=read();
                    Check(deadline.elapsed()<3500);
                }while(p.sender.framesEncoded.value_or(0)<=prior);
                Check(matches(p) && p.transportSendBps && p.sender.payloadBps && p.sender.targetVideoBps);
                Check(p.appliedVideoBitrateBps==tier.videoBpsAt60 && p.allocatedVideoBitrateBps==tier.videoBpsAt60);
                return p;
            };
            auto p=next(read().sender.framesEncoded.value_or(0));
            const auto before=gpu->hardwareFrames.load();
            gpu->maxFrameMicroseconds=0;
            const auto initial=p;
            const auto cpu=CpuSeconds();
            QElapsedTimer wall;wall.start();
            double traffic=0,video=0,target=0;
            QJsonArray encodedPerInterval;
            constexpr int intervals=8;
            for(int i=0;i<intervals;++i){
                const auto prior=*p.sender.framesEncoded;
                p=next(prior);
                encodedPerInterval.append(int(*p.sender.framesEncoded-prior));
                traffic+=*p.transportSendBps;
                video+=*p.sender.payloadBps;
                target+=*p.sender.targetVideoBps;
            }
            const double elapsed=wall.nsecsElapsed()*1e-9;
            const double used=CpuSeconds()-cpu;
            const auto encoded=gpu->hardwareFrames.load()-before;
            Check(encoded && !gpu->softwareFallbacks.load());
            samples.append(QJsonObject{{"width",w},{"height",h},{"seconds",elapsed},
                {"cpuPercent",used*100/(elapsed*cpus)},{"cpuMsPerSecond",used*1000/elapsed},
                {"hardwareEncodeFps",encoded/elapsed},{"uploadMbps",traffic/intervals/1e6},
                {"gpuScaled",p.source.scalingPath==SourceScalingPath::Gpu},
                {"cpuReadbacks",qint64(p.source.gpuReadbackFallbacks-initial.source.gpuReadbackFallbacks)},
                {"framesPerInterval",encodedPerInterval},{"maxHardwareFrameMs",gpu->maxFrameMicroseconds.load()/1000.0},
                {"captureDelivered",qint64(p.delivery.delivered-initial.delivery.delivered)},
                {"captureReplaced",qint64(p.delivery.replaced-initial.delivery.replaced)},
                {"sourceDrops",qint64(p.source.dropped-initial.source.dropped)},
                {"gpuBusyDrops",qint64(p.source.gpuBusyDrops-initial.source.gpuBusyDrops)},
                {"videoMbps",video/intervals/1e6},{"targetMbps",target/intervals/1e6},{"ceilingMbps",tier.videoBpsAt60/1e6}});
            QFile done(profiles.filePath(marker));
            Check(done.open(QIODevice::WriteOnly));
        }
    }
    // Keep the publisher alive until the viewer consumes the final marker.
    // waitForFinished() can return false if the process has already exited.
    if(!peer){
        Wait([&]{return other.state()==QProcess::NotRunning;});
        Check(other.exitStatus()==QProcess::NormalExit && other.exitCode()==0);
    }
    button("leaveSharedRoom")->click();
    Wait([&]{return !app.browser()->inRoom();});
    return {{"encoderContention",contention},{"sourceHeight",size.height()},{"logicalProcessors",int(cpus)},
            {"textured",qEnvironmentVariableIsSet("SCREENSHARE_BENCH_TEXTURE")},{"samples",samples}};
}
class ContendedSession final : public MfHardwareSession {
public:
    using MfHardwareSession::MfHardwareSession;
    std::vector<screenshare::EncodedPacket> PollOutput(screenshare::H264StreamEncoder& encoder) override {
        pressure_.Bind();
        return MfHardwareSession::PollOutput(encoder);
    }
private:
    WorkerContention pressure_;
};
inline QJsonObject Run(const QUrl& origin,bool peer) {
    screenshare::WindowsMediaRuntime runtime;
    Check(SUCCEEDED(runtime.result()) && origin.host()=="127.0.0.1");
    QTemporaryDir profiles;
    Check(profiles.isValid());
    auto path=profiles.filePath("profile.ini");
    const int slot=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_SLOT");
    const auto nickname=slot ? QString("Peer%1").arg(slot) : QString("Peer");
    Check(RoomProfile(path).saveNickname(peer?nickname:QString("Observer")));
    const int height=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_HEIGHT");
    // Only the two-way voice/PiP scenario has a peer that also publishes.
    // As in WindowsRoomRuntime, watch-only clients open their GPU in the
    // decoder and never create a separate capture device or encoder session.
    std::shared_ptr<MfHardwareSession> gpu;
    if(!peer || !height){
        const auto device=std::make_shared<D3dVideoDevice>();
        gpu=height && qEnvironmentVariableIntValue("SCREENSHARE_BENCH_ENCODER_CONTENTION")==1
            ? std::make_shared<ContendedSession>(device) : std::make_shared<MfHardwareSession>(device);
    }
    Check(!height || height==1080 || height==1440 || height==2160);
    const QSize size=height ? QSize(height*16/9,height) : QSize(1920,1080);
    MediaEngine::PacketFactory packets;
    const bool uplink=qEnvironmentVariableIntValue("SCREENSHARE_BENCH_UPLINK")==1;
    const bool network=uplink || qEnvironmentVariableIntValue("SCREENSHARE_BENCH_NETWORK")==1;
#ifdef SCREENSHARE_ROOM_NETWORK_TEST
    auto link=std::make_shared<proof::LinkControl>(1729);
    if(uplink && !peer){
        link->Set(LinkConfig(uploadPhases.front()));
        packets=[link](auto* sockets){
            auto factory=std::make_unique<proof::ImpairedPacketFactory>(sockets,link,true);
            factory->ShareUplink();
            return factory;
        };
    }else if(network && !uplink && peer && slot==networkSlot)
        packets=[link](auto* sockets){return std::make_unique<proof::ImpairedPacketFactory>(sockets,link,true);};
#else
    if(network)throw std::runtime_error("Set SCREENSHARE_WEBRTC_TEST_SOURCE_DIR to build the viewer network test");
#endif
    RoomApplication app(origin,Runtime(gpu,size,packets),true,path,false);
    app.show();
    auto& shell=app.window();
    auto button=[&](const char* name){return shell.findChild<QPushButton*>(name);};
    auto panel=[&](bool host)->RoomSessionWindow*{
        for(auto* w:shell.findChildren<QWidget*>("RoomSession"))
            if(auto* p=dynamic_cast<RoomSessionWindow*>(w);p && p->session().status().host==host)return p;
        return nullptr;
    };
    auto join=[&]{
        Wait([&]{return !app.browser()->directory().status().rooms.empty();});
        app.browser()->OpenJoin(app.browser()->directory().status().rooms.front().id);
        button("joinV2Room")->click();
    };
    if(peer)join();
    else{
        Wait([&]{return button("createV2Room")->text()=="Create room";});
        button("createV2Room")->click();
    }
    Wait([&]{return button("shareRoomScreen") && button("shareRoomScreen")->isEnabled();});
    if(qEnvironmentVariableIntValue("SCREENSHARE_BENCH_CHURN")==1){
        Check(height==2160 && !network);
        auto leave=[&]{
            button("leaveSharedRoom")->click();
            Wait([&]{return !app.browser()->inRoom();});
        };
        if(peer)return ChurnViewer(app,panel,slot,join,leave);
        StartPublisher(button,panel);
        auto result=ChurnPublisher(origin,profiles,panel,gpu);
        leave();
        return result;
    }
#ifdef SCREENSHARE_ROOM_NETWORK_TEST
    if(network){
        Check(height==2160 && !qEnvironmentVariableIsSet("SCREENSHARE_BENCH_ENCODER_CONTENTION"));
        QJsonObject result;
        if(peer)result=NetworkViewer(app,panel,slot,link,uplink);
        else{
            StartPublisher(button,panel);
            result=NetworkPublisher(origin,profiles,panel,gpu,uplink ? link : nullptr);
        }
        button("leaveSharedRoom")->click();
        Wait([&]{return !app.browser()->inRoom();});
        return result;
    }
#endif
    if(height) return MeasureQuality(origin,peer,profiles,app,gpu,size,button,panel);
    auto* bar=dynamic_cast<RoomVoiceBar*>(shell.findChild<QWidget*>("roomVoice"));
    Check(bar);
    auto audio=std::make_shared<proof::AudioEvidence>();
    auto devices=proof::SyntheticAudio(audio);
    devices.capture=[peer]{return std::make_unique<Microphone>(peer);};
    bar->setLoopbackAudio(std::move(devices));
    auto joinVoice=[&]{
        button("joinVoice")->click();
        Check(bar->active());
        Wait([&]{return button("voiceMic")->isVisible();});
        button("voiceMic")->click();
    };
    button("shareRoomScreen")->click();
    auto* choose=button("confirmSourceSelection");
    Check(choose && choose->isEnabled());
    choose->click();
    Wait([&]{return panel(true) && panel(true)->session().status().phase==RoomPhase::Active;});
    QProcess other;
    if(!peer){
        other.setCreateProcessArgumentsModifier([](auto* args){args->flags|=CREATE_NO_WINDOW;});
        other.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        other.start(QCoreApplication::applicationFilePath(),{origin.toString(),"room-performance","peer"});
        Check(other.waitForStarted());
    }
    Wait([&]{
        Check(peer || other.state()!=QProcess::NotRunning);
        return panel(false) && panel(false)->session().frameStatistics().received>=30;
    });
    auto* viewer=panel(false);
    auto* video=dynamic_cast<VideoFrameWidget*>(viewer->findChild<QWidget*>("roomVideo"));
    Check(video);
    QJsonArray samples;
    const auto cpus=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if(peer){
        // Mirror the measured participant's explicit join and leave.
        bool joined=false;
        QElapsedTimer limit;limit.start();
        while(panel(false) && limit.elapsed()<70000){
            if(!joined && button("joinVoice")->accessibleName().contains("1 in voice")){
                joinVoice();
                joined=true;
            }else if(joined && bar->active() && button("voiceLevels")->accessibleName().contains("1 in voice")){
                button("leaveVoice")->click();
            }
            Dispatch(100);
        }
        Check(!panel(false) && joined && audio->audibleBlocks.load()>0);
    }else{
        shell.raise();
        auto connected=[&]{
            int active=0;
            for(auto* label:shell.findChildren<QLabel*>("memberVoice"))
                if(label->accessibleName()=="Mic on" || label->accessibleName()=="Speaking")++active;
            return active==2;
        };
        auto sample=[&](bool voice,bool pip){
            if(pip)button("sessionPictureInPicture")->click();
            Dispatch(3000); // Allow negotiation, player controls and resizing to settle.
            Check(voice==connected() && pip==shell.isMinimized() && bar->active()==voice);
            Check(video->videoSize()==QSize(1920,1080));
            auto& session=viewer->session();
            std::vector<qint64> gaps;
            QElapsedTimer clock;
            auto present=session.frameReady;
            session.frameReady=[&,last=qint64(0)](auto frame) mutable {
                const auto ns=clock.nsecsElapsed();
                if(last)gaps.push_back(ns-last);
                last=ns;
                present(std::move(frame));
            };
            const auto frames=session.frameStatistics();
            const auto display=video->presentationStats();
            const auto encoded=gpu->hardwareFrames.load();
            const auto audible=audio->audibleBlocks.load();
            const auto cpu=CpuSeconds();
            clock.start();
            Dispatch(8000);
            const double seconds=clock.nsecsElapsed()*1e-9;
            const auto used=CpuSeconds()-cpu;
            session.frameReady=present;
            const auto after=session.frameStatistics();
            const auto shown=video->presentationStats();
            Check(!gaps.empty() && voice==connected() && pip==shell.isMinimized() && bar->active()==voice);
            Check(gpu->hardwareFrames.load()>encoded && (!voice || audio->audibleBlocks.load()>audible));
            std::sort(gaps.begin(),gaps.end());
            samples.append(QJsonObject{{"voice",voice},{"pip",pip},{"seconds",seconds},{"cpuPercent",used*100/(seconds*cpus)},
                {"cpuMsPerSecond",used*1000/seconds},{"hardwareEncodeFps",(gpu->hardwareFrames.load()-encoded)/seconds},
                {"receivedFps",(after.received-frames.received)/seconds},{"deliveredFps",(after.delivered-frames.delivered)/seconds},
                {"presentedFps",(shown.presentedFrames-display.presentedFrames)/seconds},
                {"occluded",qint64(shown.renderer.occludedDrops-display.renderer.occludedDrops)},
                {"p95DeliveryGapMs",gaps[(95*gaps.size()-1)/100]*1e-6},
                {"replaced",qint64(after.replaced-frames.replaced)},{"presentErrors",qint64(shown.presentErrors-display.presentErrors)},
                {"audibleVoiceBlocks",qint64(audio->audibleBlocks.load()-audible)}});
            if(pip)video->window()->findChild<QPushButton*>("playerBack")->click();
        };
        if(qEnvironmentVariableIsSet("SCREENSHARE_REVERSE_LOAD")){
            joinVoice();Wait(connected);
            sample(true,false);sample(true,true);
            button("leaveVoice")->click();
            Wait([&]{return button("joinVoice")->accessibleName().contains("0 in voice");});
            sample(false,true);sample(false,false);
        }else{
            sample(false,false);sample(false,true);
            joinVoice();Wait(connected);
            sample(true,true);sample(true,false);
        }
    }
    button("leaveSharedRoom")->click();
    Wait([&]{return !app.browser()->inRoom();});
    if(!peer)Check(other.waitForFinished(10000) && other.exitCode()==0);
    return {{"samples",samples},{"logicalProcessors",int(cpus)},{"platform",QApplication::platformName()},
            {"softwareFallbacks",int(gpu->softwareFallbacks.load())}};
}
} // namespace room_performance

#pragma once
#include "media/webrtc/MfHardwareSession.h"
#include "media/audio/PcmBlockPacer.h"
#include "ui/RoomVoiceBar.h"
#include <QElapsedTimer>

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
struct Texture final : CaptureResource {
    webrtc::scoped_refptr<D3dVideoFrameBuffer> buffer;
};
class Pattern final : public ICaptureSource {
    std::vector<std::shared_ptr<Texture>> pool_;
    CaptureCadence cadence_{60};
    size_t index_=0;
public:
    explicit Pattern(const std::shared_ptr<D3dVideoDevice>& gpu) {
        // Immutable, pre-uploaded moving pattern. Exclude scene generation
        // from timed samples and keep the real encoder input on the GPU.
        constexpr int w=1920,h=1080;
        std::vector<uint8_t> nv12(w*h*3/2,128);
        for(int t=0;t<24;++t){
            for(int y=0;y<h;++y) for(int x=0;x<w;++x)
                nv12[y*w+x]=uint8_t(28+((x+4*t+y/2)%96)+((x/64+y/36)%2)*80);
            auto frame=std::make_shared<Texture>();
            frame->buffer=gpu->UploadNv12(w,h,nv12);
            pool_.push_back(std::move(frame));
        }
    }
    void Start() override {cadence_.Reset();}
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

inline QtRoomSession::Factory Runtime(std::shared_ptr<MfHardwareSession> gpu) {
    return [gpu](WindowsRoomRuntimeOptions config)->RoomRuntimeFactory {
        return [gpu,config](auto identity,auto send){
            NativeRoomRuntimeOptions options;
            options.preferences.resolution=ResolutionMode::Fixed;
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
            options.engine=[gpu,endpoints]{
                return std::make_unique<MediaEngine>(CreatePcmAudioDeviceModule(endpoints,std::make_shared<PcmAudioDiagnostics>()),
                    std::make_unique<MfVideoEncoderFactory>(gpu),std::make_unique<MfVideoDecoderFactory>(true));
            };
            options.capture=[gpu]{return std::make_unique<Pattern>(gpu->device);};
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
inline QJsonObject Run(const QUrl& origin,bool peer) {
    screenshare::WindowsMediaRuntime runtime;
    Check(SUCCEEDED(runtime.result()) && origin.host()=="127.0.0.1");
    QTemporaryDir profiles;
    Check(profiles.isValid());
    auto path=profiles.filePath("profile.ini");
    Check(RoomProfile(path).saveNickname(peer?"Peer":"Observer"));
    auto gpu=std::make_shared<MfHardwareSession>(std::make_shared<D3dVideoDevice>());
    RoomApplication app(origin,Runtime(gpu),true,path,false);
    app.show();
    auto& shell=app.window();
    auto button=[&](const char* name){return shell.findChild<QPushButton*>(name);};
    auto panel=[&](bool host)->RoomSessionWindow*{
        for(auto* w:shell.findChildren<QWidget*>("RoomSession"))
            if(auto* p=dynamic_cast<RoomSessionWindow*>(w);p && p->session().status().host==host)return p;
        return nullptr;
    };
    if(peer){
        Wait([&]{return !app.browser()->directory().status().rooms.empty();});
        app.browser()->OpenJoin(app.browser()->directory().status().rooms.front().id);
        button("joinV2Room")->click();
    }else{
        Wait([&]{return button("createV2Room")->text()=="Create room";});
        button("createV2Room")->click();
    }
    Wait([&]{return button("shareRoomScreen") && button("shareRoomScreen")->isEnabled();});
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

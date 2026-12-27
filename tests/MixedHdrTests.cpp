#include "../tools/webrtc-proof/PublicRoomSessionFixture.h"
#include "media/SignalingExecutor.h"
#include "HdrFixture.h"
#include "media/capture/WindowsCaptureSource.h"
#include "media/webrtc/MfHardwareSession.h"

namespace screenshare {
// Exercise the production GPU capture passes on an always-changing texture.
// There is no access to a real desktop or any physical input.
struct CaptureColorTest final : ICaptureSource {
    DesktopCapturer capture;
    std::shared_ptr<D3dVideoDevice> device;
    CapturedFrame raw;
    CaptureCadence cadence{60};
    std::vector<DirectX::PackedVector::XMHALF4> stripe;
    unsigned index=0;
    CaptureColorTest(std::shared_ptr<D3dVideoDevice> gpu,CapturedFrame source,
                     std::shared_ptr<std::atomic<bool>> demand) : device(gpu), raw(std::move(source)) {
        capture.config_=ConfigureWindowsRoomCapture({});
        capture.config_.hdrDemand=demand;
        capture.device_=device->device();
        capture.device_->GetImmediateContext(&capture.context_);
        capture.outputHdrActive_=true;
        capture.whiteLevel_.SDRWhiteLevel=3000;
        stripe.resize(raw.width*32);
    }
    void Start() override { cadence.Reset(); }
    bool Closed() const override {return false;}
    void Retire() noexcept override {}
    void Rebuild() override {throw std::runtime_error("GPU failure");}
    std::optional<CaptureSample> Poll() override {
        const auto now=std::chrono::steady_clock::now();
        if (!cadence.Due(now)) return {};
        cadence.Sampled(now);
        D3D11_TEXTURE2D_DESC desc{};
        raw.hdrTexture->GetDesc(&desc);
        // Leave a reference strip wider than the AV1 filter at the top.
        unsigned y=(index++*32)%(desc.Height-96)+64;
        for (unsigned x=0;x<desc.Width;++x) {
            float v=0.1f+float((x+index*17)%512)/85;
            stripe[x]={v,v*.6f,0.2f,1.f};
        }
        for(unsigned i=1;i<32;++i) std::copy_n(stripe.data(),desc.Width,stripe.data()+i*desc.Width);
        D3D11_BOX box{0,y,0,desc.Width,y+32,1};
        capture.context_->UpdateSubresource(raw.hdrTexture.Get(),0,&box,stripe.data(),desc.Width*8,0);
        auto result=capture.ReadTextureFrame(raw.hdrTexture.Get(),desc,0);
        auto resource=std::make_shared<WindowsCaptureResource>();
        resource->buffer=device->RetainCapture(*result);
        return CaptureSample{resource,now};
    }
};
}
#include <deque>
#include <string_view>

struct Frames final : webrtc::VideoSinkInterface<webrtc::VideoFrame> {
    std::atomic<int> hdr{0},gpu{0},sdr{0},bad{0},height{0};
    void OnFrame(const webrtc::VideoFrame& frame) override {
        height=frame.height();
        auto pixels = Unwrap(frame.video_frame_buffer());
        if (auto* image = dynamic_cast<HdrPicture*>(pixels.get())) {
            // Sample native output at most once per second. A readback on
            // every frame would measure PCIe transfers instead of playback.
            std::optional<int> peak;
            if (!image->native || (++gpu % 60)==1) {
                const auto* data = image->native ?
                    reinterpret_cast<const uint16_t*>(image->native->pixels().data()) : image->pixels.get();
                peak = data[image->width()*3/4]>>6;
            }
            const auto mapping=Mapping(frame.video_frame_buffer());
            if (mapping.generation!=42 || (peak && *peak<690)) {
                if (++bad<=3) std::cerr<<"Invalid HDR frame: generation "<<mapping.generation
                                        <<" peak "<<peak.value_or(-1)<<" height "<<frame.height()<<std::endl;
            }
            ++hdr;
        } else ++sdr;
    }
};

int main(int argc,char** argv) {
    QCoreApplication app(argc, argv);
    webrtc::WinsockInitializer winsock;
    if (winsock.error() || !webrtc::InitializeSSL()) return 1;
    int result = 0;
    try {
        SignalingExecutor executor;
        std::unique_ptr<RoomRuntime> peers[3];
        auto run = [&](auto work) {
            std::exception_ptr failure;
            auto task=executor.Post([&] { try { work(); } catch (...) { failure=std::current_exception(); } });
            Check(Get(task).error==ExecutorError::None);
            if (failure) std::rethrow_exception(failure);
        };
        struct Signal { int from,to; RoomPeerSignal value; };
        std::deque<Signal> messages;
        auto a=std::make_shared<Frames>(), b=std::make_shared<Frames>();
        auto want=std::make_shared<ViewerQuality>(), other=std::make_shared<ViewerQuality>();
        auto demand=std::make_shared<std::atomic<bool>>(false);
        auto device=std::make_shared<D3dVideoDevice>();
        const bool uhd = argc>1;
        auto cpuSeconds=[] {
            FILETIME start{},exit{},kernel{},user{};
            Check(GetProcessTimes(GetCurrentProcess(),&start,&exit,&kernel,&user));
            auto seconds=[](FILETIME value) {
                return double((uint64_t(value.dwHighDateTime)<<32)|value.dwLowDateTime)*1e-7;
            };
            return (seconds(kernel)+seconds(user))/GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        };
        const int width=uhd?3840:1280, height=uhd?2160:720;
        auto raw=HdrFixture(device,width,height);
        if (uhd) other->requested = QualityLimit::P1080;
        auto hw=std::make_shared<MfHardwareSession>(device);
        std::atomic<bool> hdrSource{true};
        const std::string names[]{"host","hdr","sdr"};
        auto wait=[&](auto done) {
            Wait([&] {
                bool ready=false;
                run([&] {
                    for (auto& p:peers) p->Advance();
                    while (!messages.empty()) {
                        auto signal=std::move(messages.front()); messages.pop_front();
                        Check(peers[signal.to]->Receive(names[signal.from],std::move(signal.value)));
                    }
                    ready=done();
                });
                return ready;
            });
        };
        try {
            run([&] {
                for (int i=0;i<3;++i) {
                    NativeRoomRuntimeOptions o;
                    auto state=i==1?want:other;
                    o.engine=[state, hw, i] {
                        auto enc=std::make_unique<MfVideoEncoderFactory>(i?nullptr:hw);
                        auto dec=std::make_unique<MfVideoDecoderFactory>(i!=0);
                        enc->EnableHdr(); dec->EnableHdr(state);
                        return std::make_unique<MediaEngine>(CreatePcmAudioDeviceModule(
                            proof::SyntheticAudio(std::make_shared<proof::AudioEvidence>()),
                            std::make_shared<PcmAudioDiagnostics>()),std::move(enc),std::move(dec));
                    };
                    o.preferences.preset=StreamPreset::Quality;
                    o.preferences.resolution=ResolutionMode::Fixed;
                    o.preferences.width=width; o.preferences.height=height; o.preferences.fps=60;
                    if (!i) {
                        o.hdrDemand=demand;
                        o.capture=[&] { return std::make_unique<screenshare::CaptureColorTest>(device,raw,demand); };
                        o.deliver=[&](auto& source,const auto& sample) {
                            auto gpu=std::static_pointer_cast<WindowsCaptureResource>(sample.resource)->buffer;
                            if (!hdrSource) {
                                auto nv12=gpu->RetainedNv12();
                                nv12.nv12OwnedAndComplete=true;
                                gpu=device->RetainCapture(nv12);
                            }
                            source.PushBuffer(gpu,sample.capturedAt,42);
                        };
                    } else {
                        o.viewerQuality=state;
                        o.frames=i==1?a:b;
                    }
                    peers[i]=CreateNativeRoomRuntime({!i,"test",names[i]},[&,i](const auto& peer,auto signal) {
                        messages.push_back({i,i?0:peer==names[1]?1:2,std::move(signal)}); return true;
                    },std::move(o));
                }
            });
            wait([&] { return peers[0]->Ready(names[1]) && peers[1]->Ready(names[0]) && peers[2]->Ready(names[0]); });
            run([&] { for(int i:{1,2}) { Check(peers[0]->Add(names[i])); Check(peers[i]->Add(names[0])); } });
            wait([&] { return a->sdr>=10 && b->sdr>=10; });
            Check(!*demand);
            if (uhd) {
                // Measure the first usable frames separately from sustained playback.
                const bool startup = std::string_view(argv[1])=="--sdr";
                if (!startup) wait([&] { return a->sdr>=60; });
                for (int interval=0; interval<(startup?6:1); ++interval) {
                    Check(a->height==2160 && b->height==1080);
                    const int left=a->sdr,right=b->sdr;
                    const auto baseline=std::chrono::steady_clock::now();
                    const double cpu=cpuSeconds();
                    wait([&] { return std::chrono::steady_clock::now()-baseline>=5s; });
                    const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-baseline).count();
                    const double fps4k=(a->sdr-left)/elapsed, fps1080=(b->sdr-right)/elapsed;
                    if (startup) std::cout<<"SDR "<<(interval+1)*5<<"s ";
                    else std::cout<<"SDR baseline ";
                    std::cout<<a->height<<"p "<<fps4k<<" FPS "<<b->height<<"p "<<fps1080<<" FPS CPU "
                             <<(cpuSeconds()-cpu)*100/elapsed<<"%"<<std::endl;
                    if (startup) Check(fps4k>=45 && fps1080>=45 && !*demand && !a->hdr && !b->hdr);
                }
            }
            want->hdrRequested=true;
            // Give both rate controllers time to settle after the codec change.
            wait([&] { return a->hdr>=60; });
            const int first=a->hdr,second=b->sdr;
            auto start=std::chrono::steady_clock::now();
            const double cpu=cpuSeconds();
            wait([&] { return std::chrono::steady_clock::now()-start>=5s; });
            const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
            std::cout<<"Mixed HDR "<<a->height<<"p "<<(a->hdr-first)/seconds<<" FPS SDR "
                     <<b->height<<"p "<<(b->sdr-second)/seconds<<" FPS CPU "<<(cpuSeconds()-cpu)*100/seconds<<"%"<<std::endl;
            Check(a->height==height && b->height==(uhd?1080:720));
            Check(a->hdr>first+200 && b->sdr>second+200 && !a->bad && !b->hdr);
            if (uhd) {
                want->requested=QualityLimit::P1440;
                wait([&] { return a->height==1440; });
                want->requested=QualityLimit::Auto;
                wait([&] { return a->height==2160; });
            }
            hdrSource=false;
            const int initial=a->sdr;
            wait([&] { return a->sdr>initial+10; });
            hdrSource=true;
            const int restore=a->hdr;
            wait([&] { return a->hdr>restore+10; });
            want->hdrRequested=false;
            const int before=a->sdr;
            wait([&] { return !*demand && a->sdr>before+10; });
            for(int cycle=0;cycle<3;++cycle) {
                const int firstHdr=a->hdr,otherFrames=b->sdr;
                want->hdrRequested=true;
                wait([&] { return a->hdr>firstHdr+10; });
                if (cycle==2) want->hdrFailed=true;
                else want->hdrRequested=false;
                const int firstSdr=a->sdr;
                wait([&] { return !*demand && a->sdr>firstSdr+10; });
                Check(b->sdr>otherFrames+10);
            }
            Check(!a->bad && !b->hdr);
        } catch (const std::exception& e) { result=1;std::cerr<<e.what()<<'\n'; }
        std::cerr<<"GPU "<<a->gpu<<" HDR "<<a->hdr<<" SDR "<<a->sdr<<" bad "<<a->bad<<" other "<<b->sdr<<" demand "<<*demand<<'\n';
        std::vector<std::shared_future<void>> stops;
        run([&]{ for(auto& p:peers) if(p) stops.push_back(p->BeginStop()); });
        Wait([&]{
            run([&]{ for(auto& p:peers) if(p) p->Advance(); });
            return std::all_of(stops.begin(),stops.end(),[](auto& f){return f.wait_for(0ms)==std::future_status::ready;});
        });
        run([&]{for(auto& p:peers)p.reset();});
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';result=1; }
    webrtc::CleanupSSL();
    return result;
}

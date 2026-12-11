#include "DesktopSink.h"
#include "GamepadSink.h"
#include "input/RemoteInputInjector.h"
#include <Windows.h>
#include <dwmapi.h>
#include <stdexcept>

namespace screenshare::input {
namespace {
// An XInput report repeats the whole state, even without a new press.
// Use the standard XInput trigger and thumbstick dead zones for rearming.
enum : uint32_t { LeftTrigger=1u<<16, RightTrigger=1u<<17, LeftStick=1u<<18, RightStick=1u<<19 };
uint32_t ActivePadControls(const Event& e) {
    auto displaced=[](int64_t x,int64_t y,int radius){return x*x+y*y>int64_t(radius)*radius;};
    return e.buttons | (e.leftTrigger>30?LeftTrigger:0) | (e.rightTrigger>30?RightTrigger:0) |
        (displaced(e.axes[0],e.axes[1],7849)?LeftStick:0) | (displaced(e.axes[2],e.axes[3],8689)?RightStick:0);
}
}
DesktopSink::DesktopSink(std::shared_ptr<DesktopTargetState> target,std::shared_ptr<Sink> pads,Factory factory)
    :target_(std::move(target)),pads_(std::move(pads)),factory_(std::move(factory)) {
    if(!target_ || !factory_)throw std::invalid_argument("Desktop input requires explicit dependencies");
}
bool DesktopSink::Grant(const std::string& peer,uint8_t caps,int slot) {
    if(!caps || (caps&~7) || owners_.contains(peer))return false;
    const auto target=(caps&(Mouse|Keyboard))?target_->Read():target_->Identity();
    if(!target.generation)return false;
    std::unique_ptr<DesktopDevice> device;
    if((caps&(Mouse|Keyboard)) || target.target.window) {
        if((caps&Mouse) && !target.target.mouseMapped && !target.target.window)return false;
        for(const auto& [id,owner]:owners_)if(caps&owner.capabilities&(Mouse|Keyboard))return false;
        device=factory_(target.target,caps&3);
        if(!device || !(target.awaitingFrame?device->HealthyWhileAwaitingFrame():device->Healthy()))return false;
    }
    if((caps&Gamepad) && (!pads_ || !pads_->Grant(peer,Gamepad,slot)))return false;
    owners_.emplace(peer,Owner{caps,target.generation,target.target.source,bool(target.target.window),false,std::move(device)});return true;
}
bool DesktopSink::Healthy(const std::string& peer) {
    const auto it=owners_.find(peer);if(it==owners_.end())return false;
    auto& owner=it->second;
    const auto current=target_->Identity();
    const bool healthy=current.generation && current.target.source==owner.source &&
        (!(owner.capabilities&(Mouse|Keyboard)) || current.generation==owner.generation) &&
        (!(owner.capabilities&Gamepad) || pads_->Healthy(peer)) &&
        (!owner.device || (current.awaitingFrame?owner.device->HealthyWhileAwaitingFrame():owner.device->Healthy()));
    // Release held input on focus loss or stale geometry, retaining identity and
    // ownership. Actual invalidation/generation changes still fail health.
    if(healthy && owner.device) {
        const bool focused=!current.awaitingFrame && owner.device->Focused();
        if(!focused || ((owner.capabilities&(Mouse|Keyboard)) && target_->Read().generation!=owner.generation))
            owner.device->ReleaseHeldInput();
        if(owner.window && (owner.capabilities&Gamepad)) {
            if(!focused && !owner.padPaused) {
                owner.blockedPadControls |= owner.lastPadControls;
                if(!pads_->Pause(peer))return false;
            }
            owner.padPaused=!focused;
        }
    }
    return healthy;
}
bool DesktopSink::Apply(const std::string& peer,const Event& event) {
    const auto it=owners_.find(peer);if(it==owners_.end() || !Valid(event) || !Healthy(peer))return false;
    auto& owner=it->second;
    if(event.kind==Kind::Pad) {
        if(!(owner.capabilities&Gamepad))return false;
        if(!owner.window)return pads_->Apply(peer,event);
        owner.lastPadControls=ActivePadControls(event);
        if(owner.padPaused) {
            // A viewer can also send synthetic neutral reports while video is
            // paused. They do not prove the player released a physical button.
            owner.blockedPadControls |= owner.lastPadControls;
            return true;
        }
        const auto blocked=owner.blockedPadControls;
        owner.blockedPadControls &= owner.lastPadControls;
        if(!blocked)return pads_->Apply(peer,event);
        auto fresh=event;
        fresh.buttons &= ~blocked;
        if(blocked&LeftTrigger)fresh.leftTrigger=0;
        if(blocked&RightTrigger)fresh.rightTrigger=0;
        if(blocked&LeftStick)fresh.axes[0]=fresh.axes[1]=0;
        if(blocked&RightStick)fresh.axes[2]=fresh.axes[3]=0;
        return pads_->Apply(peer,fresh);
    }
    const uint8_t required=event.kind==Kind::Key?Keyboard:Mouse;
    if(!owner.device || !(owner.capabilities&required) || event.sourceGeneration!=owner.generation)return false;
    const auto mapping=target_->Read();
    if(!owner.device->Focused() || mapping.awaitingFrame || mapping.generation!=owner.generation) {
        owner.device->ReleaseHeldInput();
        return true; // Consume and discard; never replay input after focus returns.
    }
    return owner.device->Apply(event);
}
bool DesktopSink::Pause(const std::string& peer) {
    const auto it=owners_.find(peer);if(it==owners_.end())return false;
    if(it->second.device)it->second.device->ReleaseHeldInput();
    return !(it->second.capabilities&Gamepad) || (pads_ && pads_->Pause(peer));
}
void DesktopSink::Release(const std::string& peer) noexcept {
    const auto it=owners_.find(peer);if(it==owners_.end()) {if(pads_)pads_->Release(peer);return;}
    if(it->second.device)it->second.device->Release();
    if((it->second.capabilities&Gamepad) && pads_)pads_->Release(peer);
    owners_.erase(it);
}
bool DesktopSink::Restrict(const std::string& peer,uint8_t caps) {
    const auto it=owners_.find(peer);
    if(it==owners_.end() || !caps || (caps&~it->second.capabilities))return false;
    auto& owner=it->second;
    if(!Pause(peer))return false;
    if(owner.device) {
        if((caps&(Mouse|Keyboard)) || owner.window) {
            if(!owner.device->Restrict(caps&3))return false;
        } else {owner.device->Release();owner.device.reset();}
    }
    if((owner.capabilities&Gamepad) && !(caps&Gamepad))pads_->Release(peer);
    owner.capabilities=caps;return true;
}
namespace {
class WindowsDesktopDevice final : public DesktopDevice {
    DesktopTarget target_;
    RemoteInputInjector injector_;
    uint8_t caps_;
    std::wstring property_;
public:
    WindowsDesktopDevice(DesktopTarget target,uint8_t caps):target_(target),caps_(caps),property_(WindowIdentityProperty(target.source)) {
        if(target.window)injector_.SetTargetWindow(target.window);
        else injector_.SetTargetBounds(target.left,target.top,target.width,target.height);
        injector_.SetMouseMonitoringEnabled(caps&Mouse);
    }
    ~WindowsDesktopDevice() override {Release();}
    bool Healthy() override {return CheckWindow(true);}
    bool HealthyWhileAwaitingFrame() override {return CheckWindow(false);}
    bool CheckWindow(bool checkBounds) {
        if(!target_.window)return true;
        const auto window=reinterpret_cast<HWND>(target_.window);
        DWORD pid=0;GetWindowThreadProcessId(window,&pid);
        RECT rect{};
        if (pid != target_.process || GetPropW(window,property_.c_str()) != reinterpret_cast<HANDLE>(target_.source) || !IsWindowVisible(window)) return false;
        // Minimize is a temporary input pause, including while the host grants
        // control from another window. Focused() prevents all injection here.
        if (IsIconic(window)) return true;
        if (!checkBounds || !(caps_&Mouse)) return true;
        // Raw game input only needs identity. Absolute input below still needs
        // the exact pixel mapping and is discarded when it is unavailable.
        if (!target_.mouseMapped) return true;
        return SUCCEEDED(DwmGetWindowAttribute(window,DWMWA_EXTENDED_FRAME_BOUNDS,&rect,sizeof(rect))) &&
            rect.left==target_.left && rect.top==target_.top && rect.right-rect.left==target_.width && rect.bottom-rect.top==target_.height;
    }
    bool Focused() override {return !target_.window || injector_.IsTargetWindowForeground();}
    void ReleaseHeldInput() noexcept override {injector_.ReleaseAllInjectedInput();}
    bool Apply(const Event& event) override {
        if(!Healthy())return false;
        if(!Focused()) {ReleaseHeldInput();return true;}
        if(event.kind==Kind::Key)return (caps_&Keyboard) && injector_.InjectKey(event.key,event.scan,event.down);
        if(!(caps_&Mouse))return false;
        if(event.kind==Kind::RelativePointer)return injector_.InjectRelativeMouseMove(int(event.x),int(event.y));
        if(event.kind==Kind::RelativeButton)return injector_.InjectRelativeMouseButton(RemoteInputInjector::MouseButton(event.button),event.down);
        if(event.kind==Kind::RelativeWheel)return injector_.InjectRelativeMouseScroll(event.wheelX,event.wheelY);
        if(!target_.mouseMapped)return true;
        auto point=std::pair{event.x,event.y};
        if(target_.window) {
            const auto window=reinterpret_cast<HWND>(target_.window);
            RECT client{};POINT origin{};
            if(!GetClientRect(window,&client) || !ClientToScreen(window,&origin) || client.right<2 || client.bottom<2)return false;
            const int x=target_.left+int(point.first*(target_.width-1)+.5f),y=target_.top+int(point.second*(target_.height-1)+.5f);
            // WGC captures the outer frame. Never stretch it into the client area.
            if(x<origin.x || y<origin.y || x>=origin.x+client.right || y>=origin.y+client.bottom)return false;
            if(GetAncestor(WindowFromPoint({x,y}),GA_ROOT)!=GetAncestor(window,GA_ROOT))return false;
            point={float(x-origin.x)/(client.right-1),float(y-origin.y)/(client.bottom-1)};
        }
        if(event.kind==Kind::Pointer)return injector_.InjectMouseMove(point.first,point.second);
        if(event.kind==Kind::Button)return injector_.InjectMouseButton(RemoteInputInjector::MouseButton(event.button),event.down,point.first,point.second);
        if(event.kind==Kind::Wheel)return injector_.InjectMouseMove(point.first,point.second) && injector_.InjectMouseScroll(event.wheelX,event.wheelY);
        return false;
    }
    void Release() noexcept override {injector_.ReleaseAllInjectedInput();injector_.SetMouseMonitoringEnabled(false);}
    bool Restrict(uint8_t caps) override {
        if(caps&~caps_)return false; // Zero keeps only the window identity/focus check for a controller.
        injector_.ReleaseAllInjectedInput();injector_.SetMouseMonitoringEnabled(caps&Mouse);
        caps_=caps;return true;
    }
};
}
std::shared_ptr<Sink> CreateWindowsDesktopSink(std::shared_ptr<DesktopTargetState> target) {
    return std::make_shared<DesktopSink>(std::move(target),CreateWindowsGamepadSink(),
        [](auto geometry,auto caps){return std::make_unique<WindowsDesktopDevice>(geometry,caps);});
}
}

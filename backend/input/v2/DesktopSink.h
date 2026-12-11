#pragma once
#include "DesktopTarget.h"
#include "InputService.h"
#include <functional>
#include <map>

namespace screenshare::input {
class DesktopDevice {
public:
    virtual ~DesktopDevice()=default;
    virtual bool Healthy()=0;
    virtual bool HealthyWhileAwaitingFrame() { return Healthy(); }
    // Focus is temporary availability, not a reason to revoke permission.
    virtual bool Focused()=0;
    virtual void ReleaseHeldInput() noexcept=0;
    virtual bool Apply(const Event&)=0;
    virtual void Release() noexcept=0;
    virtual bool Restrict(uint8_t) { return false; }
};
class DesktopSink final : public Sink {
public:
    using Factory=std::function<std::unique_ptr<DesktopDevice>(DesktopTarget,uint8_t)>;
    DesktopSink(std::shared_ptr<DesktopTargetState>,std::shared_ptr<Sink> gamepads,Factory);
    bool Grant(const std::string&,uint8_t,int) override;
    bool Apply(const std::string&,const Event&) override;
    bool Healthy(const std::string&) override;
    bool Pause(const std::string&) override;
    bool Restrict(const std::string&,uint8_t) override;
    void Release(const std::string&) noexcept override;
private:
    struct Owner {
        uint8_t capabilities;
        uint64_t generation, source;
        bool window, padPaused;
        std::unique_ptr<DesktopDevice> device;
        uint32_t lastPadControls = 0, blockedPadControls = 0;
    };
    std::shared_ptr<DesktopTargetState> target_;
    std::shared_ptr<Sink> pads_;
    Factory factory_;
    std::map<std::string,Owner> owners_;
};
std::shared_ptr<Sink> CreateWindowsDesktopSink(std::shared_ptr<DesktopTargetState>);
}

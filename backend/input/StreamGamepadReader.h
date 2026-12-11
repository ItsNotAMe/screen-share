#pragma once
#include "input/ViewerGamepad.h"
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace screenshare {
// Shared by the viewing subscriptions in one room. No reads are made until
// the new publisher has granted controller access.
class StreamGamepadReader {
    struct State {
        std::mutex mutex;
        uint64_t generation=0;
        std::string lastDevice,heldDevice;
        RemoteGamepadState last;
        uint16_t buttons=0;
        bool leftTrigger=false,rightTrigger=false,leftStick=false,rightStick=false;
    };
    std::shared_ptr<State> state_=std::make_shared<State>();
    // XInput's native trigger threshold and left/right thumb dead zones.
    static constexpr int TriggerThreshold=30,LeftDeadZone=7849,RightDeadZone=8689;
    static bool displaced(int64_t x,int64_t y,int radius) {return x*x+y*y>int64_t(radius)*radius;}
public:
    using Read=std::function<std::optional<RemoteGamepadState>(std::string_view)>;
private:
    static void RememberHeld(State& s) {
        s.heldDevice=s.lastDevice;
        s.buttons=s.last.buttons;
        s.leftTrigger=s.last.leftTrigger>TriggerThreshold;s.rightTrigger=s.last.rightTrigger>TriggerThreshold;
        s.leftStick=displaced(s.last.thumbLX,s.last.thumbLY,LeftDeadZone);
        s.rightStick=displaced(s.last.thumbRX,s.last.thumbRY,RightDeadZone);
    }
public:
    void SuppressHeld() {
        std::lock_guard lock(state_->mutex);
        RememberHeld(*state_);
    }
    Read Next(Read read=ViewerGamepad::ReadState) {
        std::lock_guard lock(state_->mutex);
        auto& s=*state_;RememberHeld(s);
        return [state=state_,generation=++s.generation,read=std::move(read)](std::string_view device)->std::optional<RemoteGamepadState>{
            auto v=read(device); // Never hold the room lock across a device read.
            std::lock_guard guard(state->mutex);
            if(state->generation!=generation || !v)return {};
            if(state->lastDevice!=device)state->lastDevice=device;
            state->last=*v;
            if(device!=state->heldDevice)return v;
            state->buttons&=v->buttons;v->buttons&=~state->buttons;
            if(state->leftTrigger){state->leftTrigger=v->leftTrigger>TriggerThreshold;v->leftTrigger=0;}
            if(state->rightTrigger){state->rightTrigger=v->rightTrigger>TriggerThreshold;v->rightTrigger=0;}
            if(state->leftStick){state->leftStick=displaced(v->thumbLX,v->thumbLY,LeftDeadZone);v->thumbLX=v->thumbLY=0;}
            if(state->rightStick){state->rightStick=displaced(v->thumbRX,v->thumbRY,RightDeadZone);v->thumbRX=v->thumbRY=0;}
            return v;
        };
    }
};
}

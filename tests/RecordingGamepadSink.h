#pragma once
#include "input/v2/InputService.h"
#include <atomic>
class RecordingGamepadSink final : public screenshare::input::Sink {
public:
    std::atomic<unsigned> applied{0}, released{0}, paused{0}, grants{0};
    std::atomic<uint16_t> buttons{0};
    std::atomic<uint8_t> leftTrigger{0},rightTrigger{0};
    std::atomic<int16_t> leftX{0},rightY{0};
    std::atomic<bool> fail{false};
    bool Grant(const std::string&, uint8_t caps, int) override { ++grants;return caps == screenshare::input::Gamepad && !fail; }
    bool Apply(const std::string&, const screenshare::input::Event& event) override {
        if (event.kind != screenshare::input::Kind::Pad) return false;
        buttons=event.buttons;leftTrigger=event.leftTrigger;rightTrigger=event.rightTrigger;
        leftX=event.axes[0];rightY=event.axes[3];++applied;return !fail;
    }
    void Release(const std::string&) noexcept override {Neutralize();++released;}
    bool Pause(const std::string&) override {Neutralize();++paused;return !fail;}
private:
    void Neutralize() noexcept {buttons=0;leftTrigger=rightTrigger=0;leftX=rightY=0;}
};

#pragma once
#include "media/webrtc/MicrophoneTest.h"
#include "ui/UiStyle.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <algorithm>
#include <cmath>

// The test lives only while the Audio page is on screen. Both the device
// selection and the room's permission to test are checked on each click.
class MicTestControl final : public QWidget {
    using Test = screenshare::media::MicrophoneTest;
    using Phase = Test::Phase;
    std::unique_ptr<Test> test_;
    QTimer poll_;
    int quietTicks_ = 0;
    QLabel* status_ = new QLabel;
    QProgressBar* meter_ = new QProgressBar;
    QPushButton* button_ = new QPushButton;

    void start() {
        if (!isVisible()) return;
        try {
            test_ = startTest();
            if (!test_) return;
        } catch (...) {
            finished(false);
            return error("Could not start the microphone test.");
        }
        error({});
        button_->setText("Stop");
        button_->setIcon(uiIcon("stop"));
        button_->setToolTip("Stop listening and restore voice chat");
        quietTicks_ = 0;
        status_->setText("Starting…");
        meter_->show();
        poll_.start(50);
    }
    void refresh() {
        const auto phase = test_->phase();
        switch (phase) {
        case Phase::Starting: return;
        case Phase::Monitoring: {
            const int peak = test_->takePeak();
            quietTicks_ = peak > 100 ? 0 : std::min(40, quietTicks_ + 1);
            status_->setText(quietTicks_ == 40 ? "No sound detected" : "Listening live");
            const auto level = 20 * std::log10(std::max(1, peak) / 32768.0);
            meter_->setValue(std::clamp(int(level + 60), 0, 60));
            return;
        }
        default: break;
        }
        stop();
        if (phase == Phase::InputError) error("Microphone unavailable or changed. Check the device and try again.");
        if (phase == Phase::OutputError) error("Could not play the test. Check your voice output.");
    }
    void hideEvent(QHideEvent* event) override {
        stop();
        QWidget::hideEvent(event);
    }
public:
    std::function<std::unique_ptr<Test>()> startTest;
    std::function<void(bool)> finished;
    void setNoiseSuppression(screenshare::media::NoiseSuppression level) {
        if (test_) test_->SetNoiseSuppression(level);
    }
    std::function<void(const QString&)> error;
    MicTestControl() {
        setFixedWidth(270);
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);
        auto* text = new QVBoxLayout;
        text->setSpacing(4);
        text->setAlignment(Qt::AlignVCenter);
        layout->addLayout(text, 1);
        status_->setObjectName("micTestStatus");
        text->addWidget(status_);
        meter_->setObjectName("micTestLevel");
        meter_->setAccessibleName("Microphone test level");
        meter_->setRange(0, 60);
        meter_->setTextVisible(false);
        meter_->setFixedHeight(4);
        text->addWidget(meter_);
        button_->setObjectName("testMicrophone");
        button_->setFixedSize(112, 38);
        layout->addWidget(button_);
        stop();
        connect(button_, &QPushButton::clicked, this, [this] { if (test_) stop(); else start(); });
        connect(&poll_, &QTimer::timeout, this, [this] { refresh(); });
    }
    void stop(bool restore = true) {
        poll_.stop();
        if (test_) {
            const auto result = test_->Stop();
            test_.reset();
            finished(restore && result == Phase::Done);
        }
        status_->setText("Use headphones");
        meter_->hide();
        meter_->setValue(0);
        button_->setIcon(uiIcon("mic"));
        button_->setText("Test mic");
        button_->setToolTip("Hear yourself live through your voice output. Voice chat is muted during the test.");
    }
};

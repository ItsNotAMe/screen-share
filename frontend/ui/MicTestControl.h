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
    QLabel* status_ = new QLabel;
    QProgressBar* meter_ = new QProgressBar;
    QPushButton* button_ = new QPushButton;

    void start() {
        if (!isVisible()) return;
        try {
            test_ = startTest();
            if (!test_) return;
        } catch (...) {
            finished();
            return error("Could not start the microphone test.");
        }
        error({});
        button_->setText("Stop");
        button_->setIcon(uiIcon("stop"));
        button_->setToolTip("Stop and discard this test");
        status_->setText("Starting…");
        meter_->show();
        poll_.start(50);
    }
    void refresh() {
        const auto phase = test_->phase();
        switch (phase) {
        case Phase::Starting: return;
        case Phase::Recording:
        case Phase::Playing: {
            const auto seconds = std::max(1, test_->remaining());
            status_->setText(QString(phase == Phase::Recording ? "Recording · %1 s" : "Playing · %1 s").arg(seconds));
            const auto level = 20 * std::log10(std::max(1, test_->takePeak()) / 32768.0);
            meter_->setValue(std::clamp(int(level + 60), 0, 60));
            return;
        }
        default: break;
        }
        stop();
        if (phase == Phase::NoSignal) error("No sound detected. Check the microphone and its mute switch.");
        if (phase == Phase::InputError) error("Microphone unavailable or changed. Check the device and try again.");
        if (phase == Phase::OutputError) error("Could not play the test. Check your voice output.");
    }
    void hideEvent(QHideEvent* event) override {
        stop();
        QWidget::hideEvent(event);
    }
public:
    std::function<std::unique_ptr<Test>()> startTest;
    std::function<void()> finished;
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
    void stop() {
        poll_.stop();
        if (test_) {
            test_.reset();
            finished();
        }
        status_->setText(QString("Listen back · %1 s").arg(Test::Seconds));
        meter_->hide();
        meter_->setValue(0);
        button_->setIcon(uiIcon("mic"));
        button_->setText("Test mic");
        button_->setToolTip("Record a short sample and play it through your voice output. Only you hear it.");
    }
};

#pragma once

#include "Controller.h"

#include <QLabel>
#include <QSlider>

// Volume of one sound source, 0 to 200 %. Works before and during a recording, and every instance
// for the same source follows the others.
class VolumeControl : public QWidget {
    Q_OBJECT
public:
    VolumeControl(Controller& controller, pc::AudioKind kind, int sliderWidth, QWidget* parent = nullptr);
    QSlider* slider() const { return slider_; }

private:
    void refresh();
    Controller& controller_;
    const pc::AudioKind kind_;
    QSlider* slider_;
    QLabel* percent_;
};

#pragma once

#include "Common.h"

#include <cmath>

namespace pc {

// Keeps the moments at which the screen is sampled in the middle between two of its updates.
// When a recording runs at the rate of the display, or an even share of it, sampling close to an
// update would now and then see the same picture twice and miss the next one. Both clocks also
// drift apart, so the distance is corrected all the time.
class SamplingPhase {
public:
    SamplingPhase() = default;
    SamplingPhase(double fps, double refreshHz) {
        if (fps <= 0 || refreshHz <= 1) return;
        const double share = std::round(refreshHz / fps);
        if (share >= 1 && std::abs(refreshHz / share - fps) < fps * 0.01) period_ = kTicksPerSecond / refreshHz;
    }

    // Added to every sampling time. Between zero and one and a quarter display updates.
    Ticks offset() const { return Ticks(offset_); }

    // `age`: how long the newest picture had been on the screen when it was sampled.
    void observe(Ticks age) {
        if (period_ <= 0) return;
        const double error = age - std::floor(age / period_) * period_ - period_ / 2;
        offset_ -= error * 0.1;
        // One whole update further is the same phase. The overlap avoids going back and forth.
        if (offset_ < 0) offset_ += period_;
        else if (offset_ >= period_ * 1.25) offset_ -= period_;
    }

private:
    double period_ = 0;  // of the display; 0 when its rate does not fit the recording
    double offset_ = 0;
};

}  // namespace pc

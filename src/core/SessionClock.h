#pragma once

#include "Common.h"

#include <mutex>
#include <vector>

namespace pc {

// Maps the performance counter to media time. Time spent paused does not advance media time,
// so video and audio that both use this clock stay aligned across any number of pauses.
class SessionClock {
public:
    void start(Ticks at);
    void pause(Ticks at);
    void resume(Ticks at);

    bool started() const;
    bool paused() const;

    // Media time for a performance counter time. Clamps to the pause point inside a pause.
    Ticks mediaTime(Ticks at) const;
    // True when `at` lies before the start or inside a pause.
    bool excluded(Ticks at) const;
    // Counter time at which the given media time is (or will be) reached if no further pause happens.
    Ticks wallTime(Ticks media) const;

private:
    struct Pause { Ticks begin; Ticks end; };  // end < 0 while still paused
    mutable std::mutex mutex_;
    Ticks start_ = -1;
    std::vector<Pause> pauses_;
};

}  // namespace pc

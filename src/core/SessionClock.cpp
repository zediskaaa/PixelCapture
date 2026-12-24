#include "SessionClock.h"

#include <algorithm>

namespace pc {

void SessionClock::start(Ticks at) {
    std::lock_guard lock(mutex_);
    start_ = at;
    pauses_.clear();
}

void SessionClock::pause(Ticks at) {
    std::lock_guard lock(mutex_);
    if (start_ < 0 || (!pauses_.empty() && pauses_.back().end < 0)) return;
    pauses_.push_back({std::max(at, start_), -1});
}

void SessionClock::resume(Ticks at) {
    std::lock_guard lock(mutex_);
    if (pauses_.empty() || pauses_.back().end >= 0) return;
    pauses_.back().end = std::max(at, pauses_.back().begin);
}

bool SessionClock::started() const {
    std::lock_guard lock(mutex_);
    return start_ >= 0;
}

bool SessionClock::paused() const {
    std::lock_guard lock(mutex_);
    return !pauses_.empty() && pauses_.back().end < 0;
}

Ticks SessionClock::mediaTime(Ticks at) const {
    std::lock_guard lock(mutex_);
    if (start_ < 0 || at <= start_) return 0;
    Ticks media = at - start_;
    for (const auto& p : pauses_) {
        if (at <= p.begin) break;
        media -= (p.end < 0 ? at : std::min(at, p.end)) - p.begin;
    }
    return media;
}

bool SessionClock::excluded(Ticks at) const {
    std::lock_guard lock(mutex_);
    if (start_ < 0 || at < start_) return true;
    for (const auto& p : pauses_)
        if (at >= p.begin && (p.end < 0 || at < p.end)) return true;
    return false;
}

Ticks SessionClock::wallTime(Ticks media) const {
    std::lock_guard lock(mutex_);
    Ticks wall = start_ + media;
    for (const auto& p : pauses_) {
        if (p.end < 0 || wall < p.begin) break;
        wall += p.end - p.begin;
    }
    return wall;
}

}  // namespace pc

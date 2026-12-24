#include "AudioTimeline.h"

#include <algorithm>
#include <cstring>

namespace pc {

AudioTimeline::AudioTimeline(int sampleRate, double capacitySeconds)
    : capacity_(int64_t(sampleRate * capacitySeconds)), tolerance_(sampleRate * 3 / 100) {
    ring_.resize(size_t(capacity_) * kChannels);
}

void AudioTimeline::append(const float* data, int64_t frames) {
    while (frames > 0) {
        const int64_t space = capacity_ - (write_ - read_);
        if (space <= 0) {
            dropped_ += frames;
            contiguous_ = false;
            return;
        }
        const int64_t offset = write_ % capacity_;
        const int64_t n = std::min({frames, space, capacity_ - offset});
        float* dst = ring_.data() + offset * kChannels;
        if (data) {
            std::memcpy(dst, data, size_t(n) * kChannels * sizeof(float));
            data += n * kChannels;
        } else {
            std::fill_n(dst, n * kChannels, 0.0f);
        }
        write_ += n;
        frames -= n;
    }
}

void AudioTimeline::write(int64_t index, const float* data, int frames) {
    std::lock_guard lock(mutex_);
    const int64_t gap = index - write_;
    // Timestamps jitter by a few samples; only a real discontinuity may move samples around.
    if (contiguous_ && gap >= -tolerance_ && gap <= tolerance_) {
        drift_ += (double(gap) - drift_) * 0.02;
        append(data, frames);
        return;
    }
    contiguous_ = true;
    drift_ = 0;
    if (gap > 0) {
        append(nullptr, gap);
    } else if (gap < 0) {
        const int64_t skip = std::min<int64_t>(-gap, frames);
        data += skip * kChannels;
        frames -= int(skip);
        if (frames == 0) {
            contiguous_ = false;
            return;
        }
    }
    append(data, frames);
}

void AudioTimeline::padTo(int64_t index) {
    std::lock_guard lock(mutex_);
    if (index <= write_) return;
    append(nullptr, index - write_);
    contiguous_ = false;
}

void AudioTimeline::read(float* out, int frames) {
    std::lock_guard lock(mutex_);
    while (frames > 0) {
        const int64_t available = write_ - read_;
        if (available <= 0) {
            std::fill_n(out, size_t(frames) * kChannels, 0.0f);
            read_ += frames;
            write_ = read_;
            contiguous_ = false;
            return;
        }
        const int64_t offset = read_ % capacity_;
        const int64_t n = std::min({int64_t(frames), available, capacity_ - offset});
        std::memcpy(out, ring_.data() + offset * kChannels, size_t(n) * kChannels * sizeof(float));
        out += n * kChannels;
        read_ += n;
        frames -= int(n);
    }
}

int64_t AudioTimeline::readIndex() const { std::lock_guard lock(mutex_); return read_; }
int64_t AudioTimeline::writeIndex() const { std::lock_guard lock(mutex_); return write_; }
double AudioTimeline::drift() const { std::lock_guard lock(mutex_); return drift_; }
int64_t AudioTimeline::droppedFrames() const { std::lock_guard lock(mutex_); return dropped_; }

}  // namespace pc

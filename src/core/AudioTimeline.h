#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

namespace pc {

// Bounded stereo float FIFO addressed by absolute sample index. The capture side writes blocks
// at the index their timestamp maps to; the mixer pads silence where a device delivered nothing
// (WASAPI loopback sends no packets while the system is quiet).
class AudioTimeline {
public:
    static constexpr int kChannels = 2;

    AudioTimeline(int sampleRate, double capacitySeconds = 8.0);

    // Places `frames` stereo frames whose first frame belongs at `index`.
    void write(int64_t index, const float* data, int frames);
    // Extends the written range with silence up to `index`.
    void padTo(int64_t index);
    // Copies exactly `frames` frames; missing data reads as silence.
    void read(float* out, int frames);

    int64_t readIndex() const;
    int64_t writeIndex() const;
    // Smoothed difference (in frames) between where samples should land and where they landed.
    // Positive: the device clock is slow and the resampler has to produce more samples.
    double drift() const;
    int64_t droppedFrames() const;

private:
    void append(const float* data, int64_t frames);

    mutable std::mutex mutex_;
    std::vector<float> ring_;
    int64_t capacity_;
    int64_t tolerance_;
    int64_t read_ = 0;
    int64_t write_ = 0;
    int64_t dropped_ = 0;
    double drift_ = 0;
    bool contiguous_ = false;
};

}  // namespace pc

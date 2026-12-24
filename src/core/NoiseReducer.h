#pragma once

#include <memory>
#include <vector>

namespace pc {

// Removes steady background noise (hiss, hum, fans) from speech with classic signal processing.
// The noise level is measured continuously in every frequency band, so quiet and loud
// microphones are treated alike and no threshold has to be set.
class NoiseReducer {
public:
    explicit NoiseReducer(int sampleRate);
    ~NoiseReducer();
    NoiseReducer(const NoiseReducer&) = delete;
    NoiseReducer& operator=(const NoiseReducer&) = delete;

    // Takes interleaved stereo and appends the filtered signal to `out`, delayed by delayFrames().
    void process(const float* interleaved, int frames, std::vector<float>& out);
    int delayFrames() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc

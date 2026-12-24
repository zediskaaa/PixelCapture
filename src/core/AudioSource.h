#pragma once

#include "AudioTimeline.h"
#include "SessionClock.h"
#include "Types.h"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace pc {

enum class AudioKind { System, Microphone };

struct AudioDevice {
    std::wstring id;
    std::wstring name;
    bool isDefault = false;
};

// Render devices for AudioKind::System (captured through loopback), capture devices otherwise.
std::vector<AudioDevice> listAudioDevices(AudioKind kind);

// Name of an output that is playing something right now although a different one is being recorded.
// `recordedId` is empty for the Windows default. Returns an empty string when there is none.
std::wstring otherPlayingOutput(const std::wstring& recordedId);

class NoiseReducer;

// Captures one WASAPI endpoint. With a clock the samples go to an AudioTimeline at the media time
// they were heard; without one the source only measures levels.
class AudioSource {
public:
    using Notify = std::function<void(const std::string& message)>;

    AudioSource(AudioKind kind, const AudioInputConfig& config, int sampleRate, bool noiseReduction,
                const SessionClock* clock, Notify onProblem);
    ~AudioSource();

    void setGain(float gain) { gain_ = gain; }
    void setMuted(bool muted) { muted_ = muted; }
    bool muted() const { return muted_; }
    // Highest absolute sample since the previous call, after gain and mute.
    float takePeak() { return peak_.exchange(0.0f); }
    // True once the device has delivered anything louder than its noise floor, before gain and mute.
    bool heard() const { return heard_; }
    AudioTimeline& timeline() { return timeline_; }
    AudioKind kind() const { return kind_; }
    // False while the device is missing or failed.
    bool delivering() const { return delivering_; }
    uint64_t glitches() const { return glitches_; }

private:
    void run();
    void captureOnce(const std::wstring& openedDefault);
    void process(const float* interleaved, int frames, int64_t index);

    const AudioKind kind_;
    const std::wstring deviceId_;
    const int rate_;
    const SessionClock* clock_;
    Notify notify_;
    AudioTimeline timeline_;
    std::unique_ptr<NoiseReducer> noise_;
    int64_t noiseHeld_ = 0;
    std::vector<float> work_;
    float currentGain_ = 0;
    std::atomic<float> gain_;
    std::atomic<bool> muted_;
    std::atomic<float> peak_ = 0;
    std::atomic<bool> heard_ = false;
    std::atomic<bool> delivering_ = false;
    std::atomic<uint64_t> glitches_ = 0;
    HANDLE stop_ = nullptr;
    std::thread thread_;
};

// Spectral noise gate built on FFmpeg's afftdn filter: classic signal processing, no neural network.
class NoiseReducer {
public:
    explicit NoiseReducer(int sampleRate);
    ~NoiseReducer();
    NoiseReducer(const NoiseReducer&) = delete;
    NoiseReducer& operator=(const NoiseReducer&) = delete;

    // Appends the filtered signal to `out`, delayed by delayFrames().
    void process(const float* interleaved, int frames, std::vector<float>& out);
    int delayFrames() const { return delay_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    int delay_ = 0;
};

}  // namespace pc

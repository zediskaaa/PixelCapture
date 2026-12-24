#pragma once

#include "AudioSource.h"
#include "Muxer.h"

struct AVCodecContext;
struct AVFrame;

namespace pc {

// Pulls time-aligned blocks from the audio sources, mixes them into the requested tracks and
// encodes those into the muxer.
class AudioEngine {
public:
    // Opens encoders and registers the tracks with the muxer, which must not be started yet.
    AudioEngine(const AudioConfig& config, const SessionClock& clock, Muxer& muxer, AudioSource::Notify onProblem);
    ~AudioEngine();

    void start();
    // Encodes everything up to `finalMedia` and flushes the encoders.
    void stop(Ticks finalMedia);

    AudioSource* source(AudioKind kind) const;
    int trackCount() const { return int(tracks_.size()); }

private:
    struct Track {
        AVCodecContext* encoder = nullptr;
        int stream = -1;
        std::vector<size_t> sources;
        int64_t pts = 0;
    };

    void addTrack(std::vector<size_t> sources, const std::string& title);
    void run();
    void encodeBlock(int frames);
    void send(Track& track, const AVFrame* frame);

    AudioConfig config_;
    const SessionClock& clock_;
    Muxer& muxer_;
    AudioSource::Notify notify_;
    std::vector<std::unique_ptr<AudioSource>> sources_;
    std::vector<Track> tracks_;
    std::vector<std::vector<float>> blocks_;
    std::vector<float> mix_;
    AVFrame* frame_ = nullptr;
    int blockSize_ = 1024;
    int64_t position_ = 0;
    std::atomic<int64_t> finalIndex_ = -1;
    HANDLE wake_ = nullptr;
    std::thread thread_;
};

// Leaves samples up to 0.9 untouched and rounds off anything louder, so mixing never clips hard.
float softLimit(float sample);

}  // namespace pc

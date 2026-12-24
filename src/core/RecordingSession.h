#pragma once

#include "AudioEngine.h"
#include "CapturePipeline.h"
#include "MediaTools.h"
#include "Muxer.h"
#include "SystemStats.h"

namespace pc {

struct RecordingStats {
    double seconds = 0;
    double capturedFps = 0;   // new desktop pictures per second
    double encodedFps = 0;    // pictures leaving the encoder per second
    uint64_t encodedFrames = 0;
    uint64_t repeatedFrames = 0;
    uint64_t droppedFrames = 0;
    double bitrateMbps = 0;   // video, over the last second
    SystemSample system;
    uint64_t videoMemory = 0;
    uint64_t fileBytes = 0;
    uint64_t diskFree = 0;
};

struct RecordingResult {
    bool ok = false;
    std::filesystem::path file;
    std::string problem;      // set when !ok, or when the file had to stay in another container
    std::string notice;       // worth knowing although nothing failed, such as a silent microphone
    MediaInfo info;
    RecordingStats totals;    // averages over the whole recording
};

class RecordingSession {
public:
    enum class Event {
        Warning,       // recording continues
        SourceClosed,  // the caller should stop the session
        Failed,        // the caller should stop the session
        DiskFull,      // the caller should stop the session
    };
    using EventHandler = std::function<void(Event, const std::string&)>;

    // Opens everything and starts recording. Throws when recording cannot start.
    // Events arrive on worker threads.
    RecordingSession(const RecordingConfig& config, const std::vector<EncoderInfo>& encoders, std::shared_ptr<PreviewTarget> preview,
                     const std::filesystem::path& journalDir, EventHandler onEvent);
    ~RecordingSession();

    void pause();
    void resume();
    bool paused() const { return clock_.paused(); }
    // Finishes the file, verifies it and converts it to the requested container.
    RecordingResult stop(const std::function<void(double)>& conversionProgress = {});

    double seconds() const;
    RecordingStats stats() const;
    const EncoderPlan& plan() const { return encoder_->plan(); }
    Size outputSize() const { return pipeline_->outputSize(); }
    const char* captureMethod() const { return pipeline_->methodName(); }
    const std::string& adapterName() const { return pipeline_->device()->adapterName(); }
    CapturePipeline& pipeline() { return *pipeline_; }
    AudioSource* audio(AudioKind kind) const { return audio_ ? audio_->source(kind) : nullptr; }

private:
    void monitorLoop();
    void warn(const std::string& message);

    RecordingConfig config_;
    EventHandler onEvent_;
    SessionClock clock_;
    std::filesystem::path workFile_;
    std::filesystem::path journal_;
    std::unique_ptr<VideoEncoder> encoder_;
    std::unique_ptr<Muxer> muxer_;
    std::unique_ptr<AudioEngine> audio_;
    std::unique_ptr<CapturePipeline> pipeline_;
    mutable std::mutex statsMutex_;
    RecordingStats stats_;
    double cpuSum_ = 0, gpuSum_ = 0;
    uint64_t peakMemory_ = 0;
    int samples_ = 0;
    HANDLE stopMonitor_ = nullptr;
    std::thread monitor_;
    bool stopped_ = false;
};

// Free space below which recording does not start / is stopped to keep the file intact.
inline constexpr uint64_t kMinimumStartSpace = 500ull << 20;
inline constexpr uint64_t kMinimumRunSpace = 200ull << 20;
inline constexpr uint64_t kLowSpaceWarning = 2ull << 30;

}  // namespace pc

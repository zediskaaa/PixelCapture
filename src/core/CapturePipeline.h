#pragma once

#include "Compositor.h"
#include "SessionClock.h"
#include "VideoEncoder.h"
#include "VirtualCamera.h"
#include "Webcam.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace pc {

struct OpenedSource {
    std::shared_ptr<GraphicsDevice> device;
    std::unique_ptr<CaptureSource> source;
    DisplayInfo display;  // display showing the target
};

// Opens the capture target. `encoderVendor` asks for a device on that vendor's adapter (0: any),
// which on multi-GPU machines may differ from the adapter driving the display.
OpenedSource openCaptureSource(const RecordingConfig& config, UINT encoderVendor);

// Part of the source a configuration records, in upright source pixels.
Rect captureCrop(const RecordingConfig& config, Size sourceSize);

// Settings that may change while the pipeline runs.
struct LiveOptions {
    bool captureCursor = true;
    bool highlightCursor = false;
    bool showClicks = false;
    float webcamX = 0.98f, webcamY = 0.98f, webcamSize = 0.22f;
    float webcamClarity = 0.5f, webcamBrightness = 0;
};

// Child window the pipeline presents the live picture to. Written by the UI thread.
struct PreviewTarget {
    std::atomic<HWND> window = nullptr;
    std::atomic<int> width = 0;
    std::atomic<int> height = 0;
    std::atomic<bool> visible = false;
    std::atomic<int> maxFps = 30;
};

struct PipelineCounters {
    std::atomic<uint64_t> captured = 0;   // ticks that saw a new desktop picture
    std::atomic<uint64_t> submitted = 0;  // pictures handed to the encoder
    std::atomic<uint64_t> repeated = 0;   // of those, unchanged pictures (static screen)
    std::atomic<uint64_t> encoded = 0;    // packets that came back
    std::atomic<uint64_t> dropped = 0;    // frame slots missing from the file
    std::atomic<uint64_t> dropsEncoder = 0;  // dropped because the encoder or disk fell behind
    std::atomic<uint64_t> dropsCapture = 0;  // dropped because the capture thread ran late
};

// Capture thread: samples the source on a fixed frame grid, composes overlays, feeds the encoder
// thread and the preview. Works as preview only when no encoder is attached.
class CapturePipeline {
public:
    struct Events {
        std::function<void()> sourceClosed;
        std::function<void(const std::string&)> failed;
        std::function<void(const std::string&)> warning;
        // Preview only: the first state, then every change of the picture's size or of the window
        // being minimised. Called on the capture thread.
        std::function<void(Size, bool minimised)> viewChanged;
    };

    CapturePipeline(const RecordingConfig& config, OpenedSource opened, std::shared_ptr<PreviewTarget> preview, Events events);
    ~CapturePipeline();

    // Blocks until the first picture arrived, at most `timeoutMs`.
    bool waitFirstFrame(int timeoutMs);
    Size outputSize() const { return output_; }
    const std::shared_ptr<GraphicsDevice>& device() const { return opened_.device; }
    const DisplayInfo& display() const { return opened_.display; }
    bool minimised() const { return config_.target.kind == SourceKind::Window && IsIconic(config_.target.window); }
    const char* methodName() const { return opened_.source->methodName(); }

    // Starts the threads. `clock` and `encoder` are null for a pure preview.
    void start(const SessionClock* clock, VideoEncoder* encoder, VideoEncoder::PacketSink sink);
    // Encodes the frames due before `finalMedia`, flushes the encoder and joins the threads.
    void stop(Ticks finalMedia = 0);

    void setOptions(const LiveOptions& options);
    // Starts or stops (null) sending pictures to the virtual camera. Works at any time.
    void setCamera(std::shared_ptr<CameraFeed> feed);
    using ScreenshotDone = std::function<void(const std::filesystem::path&, const std::string& error)>;
    void requestScreenshot(std::filesystem::path file, ScreenshotDone done);

    const PipelineCounters& counters() const { return counters_; }
    size_t queueLimit() const { return queueLimit_; }
    size_t queueDepth();

private:
    void captureLoop();
    void previewLoop();
    void encodeLoop();
    void followSourceSize();
    void reportView();
    bool refresh();             // polls everything and redraws the canvas when needed
    void emitFrame(int64_t index, bool changed);
    void enqueue(FramePtr frame);
    void drainReadback();
    void presentPreview(bool changed);
    std::shared_ptr<CameraFeed> camera();
    void feedCamera(bool changed);
    void takeScreenshot();
    void fail(const std::string& message);

    RecordingConfig config_;
    OpenedSource opened_;
    std::shared_ptr<PreviewTarget> preview_;
    Events events_;
    Size output_;
    std::unique_ptr<Compositor> compositor_;
    std::unique_ptr<Webcam> webcam_;  // the overlay; a camera as the source belongs to the source
    bool webcamErrorShown_ = false;
    std::optional<std::pair<Size, bool>> reportedView_;

    const SessionClock* clock_ = nullptr;
    VideoEncoder* encoder_ = nullptr;
    VideoEncoder::PacketSink sink_;
    PipelineCounters counters_;

    std::mutex optionsMutex_;
    LiveOptions options_;
    bool optionsChanged_ = true;

    // Overlay state
    struct Click { float x, y; Ticks at; bool right; };
    std::vector<Click> clicks_;
    bool buttonDown_[2] = {};
    POINT lastPointer_{-1, -1};
    bool overlayActive_ = false;
    bool changedWhilePaused_ = false;

    // Preview swap chain
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> backBuffer_;
    HWND swapWindow_ = nullptr;
    Size swapSize_;
    Ticks nextPreview_ = 0;
    Ticks previewRetry_ = 0;
    bool previewStale_ = true;

    // Virtual camera
    std::shared_ptr<CameraFeed> camera_;  // guarded by optionsMutex_
    std::shared_ptr<CameraFeed> cameraShown_;
    std::unique_ptr<Compositor> cameraCompositor_;
    Ticks nextCamera_ = 0;
    bool cameraStale_ = true;

    std::mutex screenshotMutex_;
    std::filesystem::path screenshotFile_;
    ScreenshotDone screenshotDone_;
    std::thread screenshotThread_;

    FramePtr lastFrame_;
    std::mutex queueMutex_;
    std::condition_variable queueWake_;
    std::deque<FramePtr> queue_;
    size_t queueLimit_ = 8;
    bool queueClosed_ = false;

    std::atomic<bool> failed_ = false;
    std::atomic<Ticks> finalMedia_ = -1;
    HANDLE stop_ = nullptr;
    std::thread captureThread_, encodeThread_;
};

}  // namespace pc

#include "CapturePipeline.h"

#include "MediaTools.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
}

namespace pc {
namespace {
constexpr Ticks kClickDuration = 380 * kTicksPerMs;
// Frame slots the capture thread may catch up on before it gives them up as dropped.
constexpr int64_t kCatchUpFrames = 3;
}  // namespace

OpenedSource openCaptureSource(const RecordingConfig& config, UINT encoderVendor) {
    OpenedSource o;
    const auto& target = config.target;
    const bool window = target.kind == SourceKind::Window;
    if (window) {
        if (!target.window || !IsWindow(target.window)) throw Error("The selected window is no longer open");
        const HMONITOR monitor = MonitorFromWindow(target.window, MONITOR_DEFAULTTOPRIMARY);
        for (auto& d : listDisplays())
            if (d.monitor == monitor) o.display = d;
    } else {
        const auto d = findDisplay(target.kind == SourceKind::Webcam ? std::wstring() : target.displayName);
        if (!d) throw Error("The selected display is not connected");
        o.display = *d;
    }
    o.device = GraphicsDevice::create(o.display.adapter);
    const bool camera = target.kind == SourceKind::Webcam;
    const bool wgc = camera || graphicsCaptureSupported();
    bool foreignDevice = false;
    if (encoderVendor && o.device->vendorId() != encoderVendor) {
        auto other = GraphicsDevice::createForVendor(encoderVendor);
        if (!other) throw Error("The encoder's graphics adapter is not available");
        if (!wgc) throw Error("The encoder's graphics adapter cannot capture this display");
        o.device = std::move(other);
        foreignDevice = true;
    }

    if (camera) {
        o.source = createWebcamSource(o.device, config.webcam);
        return o;
    }
    if (window) {
        if (!wgc) throw Error("Window recording needs Windows 10 version 1903 or newer");
        o.source = createGraphicsCaptureSource(o.device, nullptr, target.window, config.captureCursor);
        return o;
    }
    // Before Windows 11 Graphics Capture draws a border around the display that cannot be turned
    // off, so Desktop Duplication is the better default there.
    bool useWgc = config.method == CaptureMethod::GraphicsCapture ||
                  (config.method == CaptureMethod::Auto && wgc && graphicsCaptureBorderOptional());
    if (foreignDevice) useWgc = true;
    if (useWgc && !wgc) throw Error("Windows Graphics Capture is not supported by this version of Windows");
    if (!useWgc) {
        try {
            o.source = createDuplicationSource(o.device, o.display);
            return o;
        } catch (const std::exception& e) {
            if (!wgc || config.method == CaptureMethod::DesktopDuplication) throw;
            logWarn("{}; using Windows Graphics Capture instead", e.what());
        }
    }
    o.source = createGraphicsCaptureSource(o.device, &o.display, nullptr, config.captureCursor);
    return o;
}

Rect captureCrop(const RecordingConfig& config, Size s) {
    if (config.target.kind != SourceKind::Region || config.target.region.empty()) return {0, 0, s.width, s.height};
    Rect r = config.target.region;
    r.x = std::clamp(r.x, 0, std::max(0, s.width - 2));
    r.y = std::clamp(r.y, 0, std::max(0, s.height - 2));
    r.width = std::min(r.width, s.width - r.x);
    r.height = std::min(r.height, s.height - r.y);
    return r;
}

CapturePipeline::CapturePipeline(const RecordingConfig& config, OpenedSource opened, std::shared_ptr<PreviewTarget> preview, Events events)
    : config_(config), opened_(std::move(opened)), preview_(std::move(preview)), events_(std::move(events)) {
    const Rect crop = captureCrop(config_, opened_.source->size());
    output_ = resolveOutputSize({crop.width, crop.height}, config_);
    compositor_ = std::make_unique<Compositor>(opened_.device, output_);
    if (config_.webcam.enabled && !opened_.source->webcam()) webcam_ = std::make_unique<Webcam>(opened_.device, config_.webcam.deviceId);
    options_ = {config_.captureCursor, config_.highlightCursor, config_.showClicks, config_.webcam.x, config_.webcam.y, config_.webcam.size,
                config_.webcam.clarity, config_.webcam.brightness};
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

CapturePipeline::~CapturePipeline() {
    stop();
    if (screenshotThread_.joinable()) screenshotThread_.join();
    lastFrame_.reset();
    backBuffer_.Reset();
    swapChain_.Reset();
    webcam_.reset();
    CloseHandle(stop_);
}

bool CapturePipeline::waitFirstFrame(int timeoutMs) {
    const Ticks deadline = nowTicks() + timeoutMs * kTicksPerMs;
    do {
        if (opened_.source->poll() == CaptureSource::Poll::Closed) return false;
        if (opened_.source->texture()) return true;
        Sleep(5);
    } while (nowTicks() < deadline);
    return false;
}

void CapturePipeline::start(const SessionClock* clock, VideoEncoder* encoder, VideoEncoder::PacketSink sink) {
    clock_ = clock;
    encoder_ = encoder;
    sink_ = std::move(sink);
    if (encoder_) {
        if (!encoder_->plan().gpuInput) {
            // Bound the queue by bytes: a 4K 4:4:4 picture alone takes 25 MB.
            const int bytes = av_image_get_buffer_size(encoder_->plan().pixelFormat, output_.width, output_.height, 64);
            queueLimit_ = std::clamp<size_t>((96u << 20) / size_t(std::max(bytes, 1)), 3, 8);
        }
        encodeThread_ = std::thread([this] { encodeLoop(); });
    }
    captureThread_ = std::thread([this] { encoder_ ? captureLoop() : previewLoop(); });
}

void CapturePipeline::stop(Ticks finalMedia) {
    finalMedia_ = finalMedia;
    SetEvent(stop_);
    if (captureThread_.joinable()) captureThread_.join();
    if (encodeThread_.joinable()) {
        {
            std::lock_guard lock(queueMutex_);
            queueClosed_ = true;
        }
        queueWake_.notify_all();
        encodeThread_.join();
    }
}

void CapturePipeline::setOptions(const LiveOptions& options) {
    std::lock_guard lock(optionsMutex_);
    options_ = options;
    optionsChanged_ = true;
}

void CapturePipeline::setCamera(std::shared_ptr<CameraFeed> feed) {
    std::lock_guard lock(optionsMutex_);
    camera_ = std::move(feed);
}

std::shared_ptr<CameraFeed> CapturePipeline::camera() {
    std::lock_guard lock(optionsMutex_);
    return camera_;
}

void CapturePipeline::requestScreenshot(std::filesystem::path file, ScreenshotDone done) {
    std::lock_guard lock(screenshotMutex_);
    screenshotFile_ = std::move(file);
    screenshotDone_ = std::move(done);
}

size_t CapturePipeline::queueDepth() {
    std::lock_guard lock(queueMutex_);
    return queue_.size();
}

void CapturePipeline::fail(const std::string& message) {
    if (failed_.exchange(true)) return;
    logError("Pipeline: {}", message);
    if (events_.failed) events_.failed(message);
}

// A recording keeps the size it began with. The preview and the camera follow the window.
void CapturePipeline::followSourceSize() {
    if (encoder_ || !opened_.source->texture()) return;
    const Rect crop = captureCrop(config_, opened_.source->size());
    const Size wanted = resolveOutputSize({crop.width, crop.height}, config_);
    if (wanted == output_) return;
    compositor_ = std::make_unique<Compositor>(opened_.device, wanted);
    output_ = wanted;
}

void CapturePipeline::reportView() {
    const std::pair now{output_, minimised()};
    if (reportedView_ && reportedView_->first == now.first && reportedView_->second == now.second) return;
    reportedView_ = now;
    if (events_.viewChanged) events_.viewChanged(now.first, now.second);
}

bool CapturePipeline::refresh() {
    auto& source = *opened_.source;
    bool dirty = false;
    LiveOptions options;
    {
        std::lock_guard lock(optionsMutex_);
        options = options_;
        dirty |= std::exchange(optionsChanged_, false);
    }
    Webcam* const camera = webcam_ ? webcam_.get() : source.webcam();
    if (camera) camera->setLook(options.webcamClarity, options.webcamBrightness);
    if (source.webcam()) options.captureCursor = options.highlightCursor = options.showClicks = false;
    switch (source.poll()) {
        case CaptureSource::Poll::NewFrame:
            ++counters_.captured;
            followSourceSize();
            dirty = true;
            break;
        case CaptureSource::Poll::CursorChanged: dirty = true; break;
        case CaptureSource::Poll::Closed:
            if (!failed_.exchange(true) && events_.sourceClosed) events_.sourceClosed();
            return false;
        case CaptureSource::Poll::NoChange: break;
    }

    if (webcam_) dirty |= webcam_->update();
    if (camera) {
        const auto error = camera->error();
        if (!error.empty() && !webcamErrorShown_ && events_.warning) events_.warning("Webcam: " + error);
        webcamErrorShown_ = !error.empty();
    }

    const Rect crop = captureCrop(config_, source.size());
    const Ticks now = nowTicks();
    POINT pointer{};
    if (options.highlightCursor || options.showClicks) {
        GetCursorPos(&pointer);
        const POINT origin = source.origin();
        pointer.x -= origin.x + crop.x;
        pointer.y -= origin.y + crop.y;
        if (options.highlightCursor && (pointer.x != lastPointer_.x || pointer.y != lastPointer_.y)) dirty = true;
        lastPointer_ = pointer;
    }
    if (options.showClicks) {
        const int keys[] = {VK_LBUTTON, VK_RBUTTON};
        for (int i = 0; i < 2; ++i) {
            const bool down = GetAsyncKeyState(keys[i]) & 0x8000;
            if (down && !buttonDown_[i]) clicks_.push_back({float(pointer.x), float(pointer.y), now, i == 1});
            buttonDown_[i] = down;
        }
    }
    std::erase_if(clicks_, [&](const Click& c) { return now - c.at > kClickDuration; });
    const bool animating = !clicks_.empty();
    dirty |= animating || overlayActive_;  // one extra redraw removes the last ring
    overlayActive_ = animating;
    if (!dirty) return false;

    SourceView view;
    view.texture = source.texture();
    view.size = source.size();
    view.rotation = source.rotation();
    view.hdr = source.hdr();
    view.sdrWhiteNits = source.sdrWhiteNits();
    view.crop = crop;
    compositor_->drawSource(view);
    const bool inside = pointer.x >= 0 && pointer.y >= 0 && pointer.x < crop.width && pointer.y < crop.height;
    if (options.highlightCursor && inside) compositor_->drawCursorHighlight(float(pointer.x), float(pointer.y));
    for (const auto& c : clicks_)
        if (c.x >= 0 && c.y >= 0 && c.x < crop.width && c.y < crop.height)
            compositor_->drawClick({c.x, c.y, std::clamp(float(now - c.at) / float(kClickDuration), 0.0f, 1.0f), c.right});
    if (options.captureCursor)
        if (const auto* cursor = source.cursor()) compositor_->drawCursor(*cursor, crop);
    if (webcam_ && webcam_->texture()) {
        WebcamConfig w = config_.webcam;
        w.x = options.webcamX;
        w.y = options.webcamY;
        w.size = options.webcamSize;
        compositor_->drawWebcam(webcam_->texture(), webcam_->size(), w);
    }
    return true;
}

void CapturePipeline::previewLoop() {
    nameThread(L"PixelCapture preview");
    ComScope com;
    PreciseTimer timer;
    Ticks next = nowTicks();
    try {
        reportView();
        while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
            const bool visible = preview_ && preview_->visible;
            const auto feed = camera();
            const int fps = std::max(visible ? std::clamp(preview_->maxFps.load(), 1, 60) : 4, feed ? feed->wantedFps() : 0);
            next = std::max(next + kTicksPerSecond / fps, nowTicks());
            if (!timer.waitUntil(next, stop_)) break;
            reportView();
            bool pending;
            {
                std::lock_guard lock(screenshotMutex_);
                pending = !screenshotFile_.empty();
            }
            if (!visible && !pending && !feed) {
                feedCamera(false);  // lets go of a feed that was just switched off
                continue;
            }
            const bool changed = refresh();
            if (failed_) break;
            presentPreview(changed);
            feedCamera(changed);
            takeScreenshot();
        }
    } catch (const std::exception& e) {
        fail(e.what());
    }
}

void CapturePipeline::captureLoop() {
    nameThread(L"PixelCapture capture");
    ComScope com;
    MmcssScope priority(L"Capture");
    PreciseTimer timer;
    const int64_t fps = config_.fps;
    const auto mediaOf = [fps](int64_t index) { return (index * kTicksPerSecond + fps - 1) / fps; };
    int64_t next = 0;
    try {
        bool stopping = false;
        while (!stopping && !failed_) {
            if (clock_->paused() && WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
                // Keep the preview alive while paused, without producing frames.
                timer.waitUntil(nowTicks() + 15 * kTicksPerMs, stop_);
                if (clock_->paused()) {
                    const bool changed = refresh();
                    changedWhilePaused_ |= changed;
                    presentPreview(changed);
                    feedCamera(changed);
                    takeScreenshot();
                }
                continue;
            }
            stopping = !timer.waitUntil(clock_->wallTime(mediaOf(next)), stop_);
            if (stopping) break;
            if (clock_->paused()) continue;
            const int64_t due = clock_->mediaTime(nowTicks()) * fps / kTicksPerSecond;
            if (due - next > kCatchUpFrames) {
                counters_.dropped += uint64_t(due - next);
                counters_.dropsCapture += uint64_t(due - next);
                next = due;
            }
            const bool changed = refresh();
            if (failed_) break;
            emitFrame(next, changed || std::exchange(changedWhilePaused_, false));
            ++next;
            presentPreview(changed);
            feedCamera(changed);
            takeScreenshot();
        }
        // The last picture stays on screen until the exact end of the recording.
        const int64_t total = finalMedia_ * fps / kTicksPerSecond;
        if (!failed_ && total > next && total - next <= kCatchUpFrames)
            for (; next < total; ++next) emitFrame(next, false);
        drainReadback();
    } catch (const std::exception& e) {
        fail(e.what());
    }
}

void CapturePipeline::emitFrame(int64_t index, bool changed) {
    const bool gpu = encoder_->plan().gpuInput;
    if (!changed && (lastFrame_ || compositor_->readbackPending())) {
        // Static screen: hand the encoder the same picture again instead of converting it anew.
        drainReadback();
        FramePtr repeat(av_frame_clone(lastFrame_.get()));
        if (!repeat) throw Error("Out of memory");
        repeat->pts = index;
        ++counters_.repeated;
        enqueue(std::move(repeat));
        return;
    }
    if (gpu) {
        auto frame = encoder_->allocateFrame();
        compositor_->convertToNv12(reinterpret_cast<ID3D11Texture2D*>(frame->data[0]), unsigned(reinterpret_cast<uintptr_t>(frame->data[1])));
        frame->pts = index;
        lastFrame_.reset(av_frame_clone(frame.get()));
        enqueue(std::move(frame));
        return;
    }
    if (compositor_->readbackFull()) {
        auto frame = encoder_->allocateFrame();
        frame->pts = compositor_->finishReadback(frame.get());
        lastFrame_.reset(av_frame_clone(frame.get()));
        enqueue(std::move(frame));
    }
    compositor_->beginReadback(encoder_->plan().pixelFormat, index);
}

void CapturePipeline::drainReadback() {
    while (compositor_->readbackPending()) {
        auto frame = encoder_->allocateFrame();
        frame->pts = compositor_->finishReadback(frame.get());
        lastFrame_.reset(av_frame_clone(frame.get()));
        enqueue(std::move(frame));
    }
}

void CapturePipeline::enqueue(FramePtr frame) {
    {
        std::lock_guard lock(queueMutex_);
        if (queue_.size() >= queueLimit_) {
            ++counters_.dropped;
            ++counters_.dropsEncoder;
            return;
        }
        queue_.push_back(std::move(frame));
    }
    ++counters_.submitted;
    queueWake_.notify_one();
}

void CapturePipeline::encodeLoop() {
    nameThread(L"PixelCapture encoder");
    ComScope com;
    MmcssScope priority(L"Capture");
    const auto sink = [this](AVPacket* p) {
        ++counters_.encoded;
        sink_(p);
    };
    try {
        while (true) {
            FramePtr frame;
            {
                std::unique_lock lock(queueMutex_);
                queueWake_.wait(lock, [this] { return !queue_.empty() || queueClosed_; });
                if (queue_.empty()) break;
                frame = std::move(queue_.front());
                queue_.pop_front();
            }
            encoder_->encode(frame.get(), sink);
        }
        encoder_->encode(nullptr, sink);
    } catch (const std::exception& e) {
        fail(e.what());
        // Keep accepting frames so the capture thread never waits on a dead encoder.
        std::unique_lock lock(queueMutex_);
        queueWake_.wait(lock, [this] { queue_.clear(); return queueClosed_; });
    }
}

void CapturePipeline::presentPreview(bool changed) {
    previewStale_ |= changed;
    if (!preview_ || !preview_->visible) return;
    const HWND window = preview_->window;
    const Size size{preview_->width, preview_->height};
    if (!window || size.empty()) return;
    const Ticks now = nowTicks();
    const bool resized = window != swapWindow_ || !(size == swapSize_);
    if ((!previewStale_ && !resized) || now < nextPreview_ || now < previewRetry_) return;
    nextPreview_ = now + kTicksPerSecond / std::clamp(preview_->maxFps.load(), 1, 60) - 2 * kTicksPerMs;

    DeviceLock lock(*opened_.device);
    const auto attempt = [&]() -> HRESULT {
        HRESULT hr = S_OK;
        if (window != swapWindow_ || !swapChain_) {
            backBuffer_.Reset();
            swapChain_.Reset();
            opened_.device->context()->ClearState();
            opened_.device->context()->Flush();
            ComPtr<IDXGIFactory2> factory;
            if (FAILED(hr = opened_.device->adapter()->GetParent(IID_PPV_ARGS(&factory)))) return hr;
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = UINT(size.width);
            desc.Height = UINT(size.height);
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            hr = factory->CreateSwapChainForHwnd(opened_.device->device(), window, &desc, nullptr, nullptr, &swapChain_);
            if (FAILED(hr)) return hr;
            factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
            swapWindow_ = window;
            swapSize_ = size;
        } else if (!(size == swapSize_)) {
            backBuffer_.Reset();
            hr = swapChain_->ResizeBuffers(0, UINT(size.width), UINT(size.height), DXGI_FORMAT_UNKNOWN, 0);
            if (FAILED(hr)) return hr;
            swapSize_ = size;
        }
        ComPtr<ID3D11Texture2D> buffer;
        if (!backBuffer_) {
            if (FAILED(hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return hr;
            if (FAILED(hr = opened_.device->device()->CreateRenderTargetView(buffer.Get(), nullptr, &backBuffer_))) return hr;
        }
        compositor_->drawPreview(backBuffer_.Get(), size);
        return swapChain_->Present(0, 0);
    };
    const HRESULT hr = attempt();
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
            throw Error("The graphics driver was reset: " + hresultText(opened_.device->device()->GetDeviceRemovedReason()));
        backBuffer_.Reset();
        swapChain_.Reset();
        swapWindow_ = nullptr;
        previewRetry_ = now + kTicksPerSecond;
        return;
    }
    previewStale_ = false;
}

void CapturePipeline::feedCamera(bool changed) {
    const auto feed = camera();
    if (feed != cameraShown_) {
        cameraShown_ = feed;
        cameraCompositor_.reset();
        cameraStale_ = true;
        nextCamera_ = 0;
    }
    cameraStale_ |= changed;
    if (!feed) return;
    try {
        // The camera has a fixed size, so the picture is drawn a second time on a canvas of its own.
        if (!cameraCompositor_) cameraCompositor_ = std::make_unique<Compositor>(opened_.device, CameraFeed::size());
        feed->beat();
        if (cameraCompositor_->readbackPending()) {
            AVFrame target{};
            feed->prepare(target);
            cameraCompositor_->finishReadback(&target);
            feed->publish();
        }
        const Ticks now = nowTicks();
        cameraStale_ |= now > nextCamera_ + kTicksPerSecond;  // a still screen, once in a while
        if (!cameraStale_ || now < nextCamera_) return;
        nextCamera_ = now + kTicksPerSecond / feed->wantedFps() - 4 * kTicksPerMs;
        SourceView view;
        view.texture = compositor_->canvasView();
        view.size = output_;
        view.crop = {0, 0, output_.width, output_.height};
        cameraCompositor_->drawSource(view);
        cameraCompositor_->beginReadback(AV_PIX_FMT_NV12, 0);
        cameraStale_ = false;
    } catch (const std::exception& e) {
        // A camera problem must never stop a recording.
        setCamera(nullptr);
        logError("Virtual camera: {}", e.what());
        if (events_.warning) events_.warning(std::string("The virtual camera stopped. ") + e.what());
    }
}

void CapturePipeline::takeScreenshot() {
    std::filesystem::path file;
    ScreenshotDone done;
    {
        std::lock_guard lock(screenshotMutex_);
        if (screenshotFile_.empty()) return;
        // A minimised window is being opened for the screenshot; its picture follows in a moment.
        if (!encoder_ && (!opened_.source->texture() || minimised())) return;
        file = std::exchange(screenshotFile_, {});
        done = std::exchange(screenshotDone_, nullptr);
    }
    Picture picture{output_, compositor_->snapshot()};
    if (screenshotThread_.joinable()) screenshotThread_.join();
    screenshotThread_ = std::thread([file, done, picture = std::move(picture)] {
        std::string error;
        try {
            writePng(file, picture);
        } catch (const std::exception& e) {
            error = e.what();
        }
        if (done) done(file, error);
    });
}

}  // namespace pc

#include "RecordingSession.h"

#include <algorithm>

extern "C" {
#include <libavcodec/packet.h>
}

namespace pc {
namespace fs = std::filesystem;

namespace {

UINT vendorOf(EncoderBackend b) {
    switch (b) {
        case EncoderBackend::Nvenc: return kVendorNvidia;
        case EncoderBackend::Amf: return kVendorAmd;
        default: return 0;  // Quick Sync and CPU encoders take pictures from system memory
    }
}

}  // namespace

RecordingSession::RecordingSession(const RecordingConfig& config, const std::vector<EncoderInfo>& encoders,
                                   std::shared_ptr<PreviewTarget> preview, const fs::path& journalDir, EventHandler onEvent)
    : config_(config), onEvent_(std::move(onEvent)) {
    if (const auto problem = containerProblem(config.container, config.codec, config.quality, config.audio.codec); !problem.empty())
        throw Error(problem);
    std::error_code ec;
    fs::create_directories(config_.outputDir, ec);
    if (!fs::is_directory(config_.outputDir, ec)) throw Error("The output folder does not exist and could not be created");
    if (freeDiskSpace(config_.outputDir) < kMinimumStartSpace) throw Error("Less than 500 MB of disk space is left in the output folder");

    const auto plans = candidatePlans(config_, encoders);
    if (plans.empty())
        throw Error(std::format("No encoder for {} {} with the setting \"{}\" works on this computer", displayName(config.codec),
                                displayName(config.chroma), displayName(config.backend)));

    if (const HWND window = config_.target.window; config_.target.kind == SourceKind::Window && IsWindow(window) && IsIconic(window)) {
        // The size of the recording is fixed at the start, so the window needs its real size first.
        openMinimisedWindow(window);
        for (int i = 0; i < 100 && IsIconic(window); ++i) Sleep(20);
        if (IsIconic(window)) throw Error("The selected window is minimised and could not be opened. Open it, then start again.");
        Sleep(300);  // the opening animation
    }

    CapturePipeline::Events events;
    events.sourceClosed = [this] { onEvent_(Event::SourceClosed, "The recorded window was closed."); };
    events.failed = [this](const std::string& m) { onEvent_(Event::Failed, m); };
    events.warning = [this](const std::string& m) { onEvent_(Event::Warning, m); };

    std::string failures;
    for (const auto& plan : plans) {
        try {
            pipeline_ = std::make_unique<CapturePipeline>(config_, openCaptureSource(config_, vendorOf(plan.backend)), preview, events);
            encoder_ = std::make_unique<VideoEncoder>(plan, pipeline_->outputSize(), config_.fps, pipeline_->device());
            break;
        } catch (const std::exception& e) {
            logWarn("{} failed: {}", plan.encoder, e.what());
            failures += (failures.empty() ? "" : "; ") + std::string(e.what());
            encoder_.reset();
            pipeline_.reset();
        }
    }
    if (!encoder_) throw Error(failures);
    if (!failures.empty()) warn(std::format("The preferred encoder could not start. Recording with {} instead.", encoder_->plan().label()));

    const auto name = timestampedName(config_.filePrefix);
    workFile_ = uniquePath(config_.outputDir / (name + L".mkv"));
    muxer_ = std::make_unique<Muxer>(workFile_, [this](const std::string& m) { onEvent_(Event::Failed, m); });
    muxer_->addStream(encoder_->context(), "");
    audio_ = std::make_unique<AudioEngine>(config_.audio, clock_, *muxer_, [this](const std::string& m) { warn(m); });

    if (!pipeline_->waitFirstFrame(3000)) throw Error("Windows delivered no picture. The window may be minimised or protected.");
    journal_ = writeJournal(journalDir, workFile_, config_.container);
    try {
        muxer_->start();
        audio_->start();
        const Ticks begin = nowTicks();
        clock_.start(begin);
        const int fps = config_.fps;
        pipeline_->start(&clock_, encoder_.get(), [this, fps](AVPacket* p) { muxer_->write(p, 0, 1, fps); });
    } catch (...) {
        muxer_.reset();
        fs::remove(journal_, ec);
        throw;
    }
    logInfo("Recording {}x{} at {} fps, {}, {}, to {}", outputSize().width, outputSize().height, config_.fps, encoder_->plan().label(),
            captureMethod(), pathUtf8(workFile_));

    const auto& display = pipeline_->display();
    const bool camera = config_.target.kind == SourceKind::Webcam;
    if (!camera && display.refreshHz > 1 && config_.fps > display.refreshHz + 1)
        warn(std::format("The display refreshes {:.0f} times per second, so a {} FPS recording contains repeated pictures. Choose {:.0f} FPS or "
                         "less, or raise the refresh rate in Windows.", display.refreshHz, config_.fps, display.refreshHz));
    if (!camera && display.hdr) warn("This display is in HDR mode. The recording is converted to SDR; highlights brighter than SDR white are clipped.");
    if (config_.target.kind == SourceKind::Window && windowIsProtected(config_.target.window))
        warn("This application blocks screen capture, so its window will appear black.");

    stopMonitor_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    monitor_ = std::thread([this] { monitorLoop(); });
}

RecordingSession::~RecordingSession() {
    if (!stopped_ && muxer_ && monitor_.joinable()) stop();
    pipeline_.reset();
    encoder_.reset();
    if (stopMonitor_) CloseHandle(stopMonitor_);
}

void RecordingSession::warn(const std::string& message) {
    logWarn("{}", message);
    onEvent_(Event::Warning, message);
}

void RecordingSession::pause() { clock_.pause(nowTicks()); }
void RecordingSession::resume() { clock_.resume(nowTicks()); }

double RecordingSession::seconds() const { return double(clock_.mediaTime(nowTicks())) / kTicksPerSecond; }

RecordingStats RecordingSession::stats() const {
    RecordingStats s;
    {
        std::lock_guard lock(statsMutex_);
        s = stats_;
    }
    s.seconds = seconds();
    return s;
}

void RecordingSession::monitorLoop() {
    nameThread(L"PixelCapture monitor");
    SystemStats system;
    const auto& c = pipeline_->counters();
    uint64_t lastCaptured = c.captured, lastEncoded = c.encoded, lastDropped = c.dropped, lastBytes = muxer_->videoBytes();
    Ticks lastTime = nowTicks(), lastWarning = 0;
    Ticks lastMedia = clock_.mediaTime(lastTime);
    int slowSeconds = 0;
    bool lowSpaceShown = false, diskFullShown = false, wrongOutputShown = false, wasMinimised = false;
    while (WaitForSingleObject(stopMonitor_, 1000) != WAIT_OBJECT_0) {
        const Ticks now = nowTicks(), media = clock_.mediaTime(now);
        const double elapsed = double(now - lastTime) / kTicksPerSecond;
        const double active = double(media - lastMedia) / kTicksPerSecond;
        const uint64_t captured = c.captured, encoded = c.encoded, dropped = c.dropped, bytes = muxer_->videoBytes();
        const auto sample = system.sample();
        const uint64_t disk = freeDiskSpace(config_.outputDir);
        {
            std::lock_guard lock(statsMutex_);
            stats_.capturedFps = double(captured - lastCaptured) / elapsed;
            stats_.encodedFps = double(encoded - lastEncoded) / elapsed;
            stats_.encodedFrames = encoded;
            stats_.repeatedFrames = c.repeated;
            stats_.droppedFrames = dropped;
            stats_.bitrateMbps = double(bytes - lastBytes) * 8 / 1e6 / elapsed;
            stats_.system = sample;
            stats_.videoMemory = pipeline_->device()->videoMemoryUsage();
            stats_.fileBytes = muxer_->bytesWritten();
            stats_.diskFree = disk;
            cpuSum_ += sample.cpuPercent;
            if (sample.gpuPercent > 0) gpuSum_ += sample.gpuPercent;
            peakMemory_ = std::max(peakMemory_, sample.privateBytes);
            ++samples_;
        }
        // More than 2 % of the frame slots lost, three seconds in a row.
        const double expected = active * config_.fps;
        const bool slow = expected > 1 && double(dropped - lastDropped) > expected * 0.02;
        slowSeconds = slow ? slowSeconds + 1 : 0;
        if (slowSeconds >= 3 && (!lastWarning || now - lastWarning > 30 * kTicksPerSecond)) {
            lastWarning = now;
            const bool encoderBound = c.dropsEncoder > c.dropsCapture;
            const int lower = config_.fps > 60 ? 60 : 30;
            std::string advice = config_.fps > 30 ? std::format("Try {} FPS", lower) : "Try a smaller output size";
            if (encoder_->plan().backend == EncoderBackend::Software) advice += ", 4:2:0 colour with a hardware encoder, or a lower quality preset";
            else advice += " or a lower quality preset";
            warn(std::format("This computer cannot keep up with {} FPS: {} frames dropped so far because the {} is too slow. {}.", config_.fps,
                             dropped, encoderBound ? "encoder" : "capture", advice));
        }
        if (disk < kLowSpaceWarning && !lowSpaceShown) {
            lowSpaceShown = true;
            warn(std::format("Only {} MB of disk space is left.", disk >> 20));
        }
        if (disk < kMinimumRunSpace && !diskFullShown) {
            diskFullShown = true;
            onEvent_(Event::DiskFull, "The disk is almost full. The recording was stopped to keep the file intact.");
        }
        if (const bool minimised = pipeline_->minimised(); minimised != std::exchange(wasMinimised, minimised) && minimised)
            warn("The recorded window is minimised. The recording shows its last picture until you open it again.");
        // The usual reason for a recording without sound: it plays on another output.
        if (const auto* s = audio(AudioKind::System); s && !wrongOutputShown && active > 0 && !s->muted() && !s->heard()) {
            if (const auto name = otherPlayingOutput(config_.audio.system.deviceId); !name.empty()) {
                wrongOutputShown = true;
                warn(std::format("Sound is playing on \"{}\", but a different output is being recorded. Choose it under Audio > Output.", toUtf8(name)));
            }
        }
        lastCaptured = captured;
        lastEncoded = encoded;
        lastDropped = dropped;
        lastBytes = bytes;
        lastTime = now;
        lastMedia = media;
    }
}

RecordingResult RecordingSession::stop(const std::function<void(double)>& progress) {
    RecordingResult r;
    stopped_ = true;
    clock_.pause(nowTicks());
    const Ticks final = clock_.mediaTime(nowTicks());
    SetEvent(stopMonitor_);
    monitor_.join();
    pipeline_->stop(final);
    if (final >= 3 * kTicksPerSecond) {
        const auto silent = [this](AudioKind kind) {
            const auto* s = audio(kind);
            return s && !s->muted() && !s->heard();
        };
        if (silent(AudioKind::Microphone))
            r.notice = "The microphone stayed silent. Check its mute switch and Windows Settings > Privacy > Microphone.";
        if (silent(AudioKind::System)) r.notice += (r.notice.empty() ? "" : " ") + std::string("No system sound was playing during this recording.");
    }
    audio_->stop(final);
    const bool written = muxer_->finish();

    const auto& c = pipeline_->counters();
    const double seconds = std::max(double(final) / kTicksPerSecond, 0.001);
    r.totals = stats_;
    r.totals.seconds = seconds;
    r.totals.capturedFps = double(c.captured) / seconds;
    r.totals.encodedFps = double(c.encoded) / seconds;
    r.totals.encodedFrames = c.encoded;
    r.totals.repeatedFrames = c.repeated;
    r.totals.droppedFrames = c.dropped;
    r.totals.fileBytes = muxer_->bytesWritten();
    r.totals.bitrateMbps = double(muxer_->videoBytes()) * 8 / 1e6 / seconds;
    if (samples_) {
        r.totals.system.cpuPercent = cpuSum_ / samples_;
        r.totals.system.gpuPercent = gpuSum_ / samples_;
        r.totals.system.privateBytes = peakMemory_;
    }
    muxer_.reset();
    logInfo("Stopped after {:.2f} s: {} encoded, {} repeated, {} dropped ({} encoder, {} capture)", seconds, c.encoded.load(), c.repeated.load(),
            c.dropped.load(), c.dropsEncoder.load(), c.dropsCapture.load());

    r.file = workFile_;
    const auto check = verifyRecording(workFile_);
    r.info = check.info;
    std::error_code ec;
    if (!check.ok) {
        // Leave the file and its journal alone: the next start offers recovery.
        r.problem = "The recording could not be verified: " + check.problem;
        return r;
    }
    r.ok = true;
    if (!written) r.problem = "The disk reported an error; the recording may be incomplete.";
    if (config_.container != Container::Mkv) {
        auto wanted = workFile_;
        const auto target = uniquePath(wanted.replace_extension(fileExtension(config_.container)));
        try {
            remux(workFile_, target, [&](double p) {
                if (progress) progress(p);
                return true;
            });
            const auto converted = verifyRecording(target);
            if (!converted.ok) {
                fs::remove(target, ec);
                throw Error(converted.problem);
            }
            fs::remove(workFile_, ec);
            r.file = target;
            r.info = converted.info;
        } catch (const std::exception& e) {
            r.problem = std::string("The recording was kept as MKV because the conversion failed: ") + e.what();
            logWarn("{}", r.problem);
        }
    }
    fs::remove(journal_, ec);
    return r;
}

}  // namespace pc

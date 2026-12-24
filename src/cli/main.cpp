// Command line front end of the recording engine. Used by the automated recording tests and handy
// for scripting. Recording always runs for an explicit duration or until Ctrl+C.
#include "RecordingSession.h"

#include <cstdio>
#include <iostream>
#include <map>

using namespace pc;

namespace {

HANDLE g_interrupt = nullptr;

BOOL WINAPI onConsoleEvent(DWORD) {
    SetEvent(g_interrupt);
    return TRUE;
}

constexpr const char* kUsage = R"(PixelCapture command line

  pixelcapture-cli list                      displays, windows, audio devices, cameras
  pixelcapture-cli encoders                  test every encoder on this computer
  pixelcapture-cli record [options]          record for --seconds, or until Ctrl+C
  pixelcapture-cli screenshot --out FILE.png [source options]
  pixelcapture-cli camera [options]          feed the virtual camera for --seconds, or until Ctrl+C
  pixelcapture-cli install-camera | remove-camera
  pixelcapture-cli verify FILE
  pixelcapture-cli remux INPUT OUTPUT
  pixelcapture-cli recover JOURNAL_DIR       repair interrupted recordings

Source:   --display \\.\DISPLAY1 | --window-title TEXT | --region X,Y,W,H | --webcam-only   --method auto|wgc|dxgi
Video:    --fps N  --size WxH  --codec h264|hevc|av1|ffv1  --encoder auto|nvenc|amf|qsv|cpu
          --quality standard|high|ultra|visual|lossless  --chroma 420|444|rgb
          --no-cursor --highlight --clicks --webcam --clarity 0..1 --brightness -1..1
Audio:    --no-system --mic --denoise --tracks mixed|separate|both --audio-codec aac|flac|pcm
Output:   --out-dir DIR --prefix NAME --container mkv|mp4|mov --journal-dir DIR
Control:  --seconds S --pause-at S --pause-for S --stats
)";

template <class T> T pick(const std::string& value, std::initializer_list<std::pair<const char*, T>> options) {
    for (const auto& [name, v] : options)
        if (value == name) return v;
    throw Error("Unknown value: " + value);
}

void print(const std::string& s) { fwrite(s.data(), 1, s.size(), stdout); }

int listEverything() {
    for (const auto& d : listDisplays())
        print(std::format("display  {}  {}x{} at {},{}  {:.2f} Hz  scale {:.0f}%  rotation {}  {}{}\n", toUtf8(d.name), d.rect.width, d.rect.height,
                          d.rect.x, d.rect.y, d.refreshHz, d.scale * 100, d.rotation * 90, d.hdr ? "HDR " : "", d.primary ? "primary" : ""));
    for (const auto& w : listWindows())
        print(std::format("window   {}  {}x{}  [{}] {}{}\n", reinterpret_cast<uintptr_t>(w.handle), w.size.width, w.size.height, toUtf8(w.process),
                          toUtf8(w.title), w.isProtected ? "  (protected)" : w.size.empty() ? "  (minimised)" : ""));
    for (const auto& a : listAudioDevices(AudioKind::System)) print(std::format("output   {}{}\n", toUtf8(a.name), a.isDefault ? "  (default)" : ""));
    for (const auto& a : listAudioDevices(AudioKind::Microphone)) print(std::format("input    {}{}\n", toUtf8(a.name), a.isDefault ? "  (default)" : ""));
    for (const auto& c : listWebcams()) print(std::format("camera   {}\n", toUtf8(c.name)));
    return 0;
}

std::string describe(const MediaInfo& m) {
    std::string audio;
    for (const auto& a : m.audioTracks) audio += (audio.empty() ? "" : "+") + a;
    return std::format("{}x{} {:.3f} fps {:.3f} s {} {} audio[{}] {:.2f} MB", m.size.width, m.size.height, m.fps, m.duration, m.videoCodec, m.pixelFormat,
                       audio, double(m.fileBytes) / 1e6);
}

int run(std::vector<std::string> args) {
    if (args.empty()) {
        print(kUsage);
        return 2;
    }
    const auto command = args[0];
    if (command == "list") return listEverything();
    if (command == "encoders") {
        for (const auto& e : probeEncoders()) print(std::format("{:12} {}\n", e.name, e.available ? "available" : "unavailable: " + e.detail));
        return 0;
    }
    if (command == "install-camera") {
        installCamera(cameraDirectory());
        return 0;
    }
    if (command == "remove-camera") {
        removeCamera();
        return 0;
    }
    if (command == "verify" && args.size() == 2) {
        const auto r = verifyRecording(toWide(args[1]));
        print(r.ok ? "OK  " + describe(r.info) + "\n" : "FAILED  " + r.problem + "\n");
        return r.ok ? 0 : 1;
    }
    if (command == "remux" && args.size() == 3) {
        remux(toWide(args[1]), toWide(args[2]));
        return 0;
    }
    if (command == "recover" && args.size() == 2) {
        for (const auto& e : findInterrupted(toWide(args[1]))) print("recovered  " + pathUtf8(recoverRecording(e)) + "\n");
        return 0;
    }
    if (command != "record" && command != "screenshot" && command != "camera") {
        print(kUsage);
        return 2;
    }

    RecordingConfig c;
    c.outputDir = std::filesystem::current_path();
    std::filesystem::path journalDir = std::filesystem::temp_directory_path() / L"PixelCapture-cli";
    std::filesystem::path screenshot;
    double seconds = 0, pauseAt = -1, pauseFor = 0;
    bool live = false;
    for (size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= args.size()) throw Error("Missing value for " + a);
            return args[++i];
        };
        if (a == "--display") c.target.displayName = toWide(value());
        else if (a == "--window-title") {
            const auto text = toWide(value());
            c.target.kind = SourceKind::Window;
            for (const auto& w : listWindows())
                if (w.title.find(text) != std::wstring::npos) {
                    c.target.window = w.handle;
                    break;
                }
        } else if (a == "--region") {
            auto& r = c.target.region;
            if (sscanf_s(value().c_str(), "%d,%d,%d,%d", &r.x, &r.y, &r.width, &r.height) != 4) throw Error("--region needs X,Y,W,H");
            c.target.kind = SourceKind::Region;
        } else if (a == "--method") c.method = pick<CaptureMethod>(value(), {{"auto", CaptureMethod::Auto}, {"wgc", CaptureMethod::GraphicsCapture}, {"dxgi", CaptureMethod::DesktopDuplication}});
        else if (a == "--fps") c.fps = std::stoi(value());
        else if (a == "--size") { if (sscanf_s(value().c_str(), "%dx%d", &c.outputSize.width, &c.outputSize.height) != 2) throw Error("--size needs WxH"); }
        else if (a == "--codec") c.codec = pick<VideoCodec>(value(), {{"h264", VideoCodec::H264}, {"hevc", VideoCodec::Hevc}, {"av1", VideoCodec::Av1}, {"ffv1", VideoCodec::Ffv1}});
        else if (a == "--encoder") c.backend = pick<EncoderBackend>(value(), {{"auto", EncoderBackend::Auto}, {"nvenc", EncoderBackend::Nvenc}, {"amf", EncoderBackend::Amf}, {"qsv", EncoderBackend::Qsv}, {"cpu", EncoderBackend::Software}});
        else if (a == "--quality") c.quality = pick<Quality>(value(), {{"standard", Quality::Standard}, {"high", Quality::High}, {"ultra", Quality::Ultra}, {"visual", Quality::VisuallyLossless}, {"lossless", Quality::TrueLossless}});
        else if (a == "--chroma") c.chroma = pick<ChromaMode>(value(), {{"420", ChromaMode::Yuv420}, {"444", ChromaMode::Yuv444}, {"rgb", ChromaMode::Rgb}});
        else if (a == "--no-cursor") c.captureCursor = false;
        else if (a == "--highlight") c.highlightCursor = true;
        else if (a == "--clicks") c.showClicks = true;
        else if (a == "--webcam") c.webcam.enabled = true;
        else if (a == "--webcam-only") c.target.kind = SourceKind::Webcam;
        else if (a == "--clarity") c.webcam.clarity = std::stof(value());
        else if (a == "--brightness") c.webcam.brightness = std::stof(value());
        else if (a == "--no-system") c.audio.system.enabled = false;
        else if (a == "--mic") c.audio.microphone.enabled = true;
        else if (a == "--denoise") c.audio.noiseReduction = true;
        else if (a == "--tracks") c.audio.layout = pick<TrackLayout>(value(), {{"mixed", TrackLayout::Mixed}, {"separate", TrackLayout::Separate}, {"both", TrackLayout::MixedAndSeparate}});
        else if (a == "--audio-codec") c.audio.codec = pick<AudioCodec>(value(), {{"aac", AudioCodec::Aac}, {"flac", AudioCodec::Flac}, {"pcm", AudioCodec::Pcm}});
        else if (a == "--out-dir") c.outputDir = toWide(value());
        else if (a == "--out") screenshot = toWide(value());
        else if (a == "--prefix") c.filePrefix = toWide(value());
        else if (a == "--container") c.container = pick<Container>(value(), {{"mkv", Container::Mkv}, {"mp4", Container::Mp4}, {"mov", Container::Mov}});
        else if (a == "--journal-dir") journalDir = toWide(value());
        else if (a == "--seconds") seconds = std::stod(value());
        else if (a == "--pause-at") pauseAt = std::stod(value());
        else if (a == "--pause-for") pauseFor = std::stod(value());
        else if (a == "--stats") live = true;
        else throw Error("Unknown option " + a);
    }

    if (command == "screenshot") {
        if (screenshot.empty()) throw Error("--out FILE.png is required");
        CapturePipeline pipeline(c, openCaptureSource(c, 0), nullptr, {});
        if (!pipeline.waitFirstFrame(3000)) throw Error("Windows delivered no picture");
        const HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::string error;
        pipeline.requestScreenshot(screenshot, [&](auto&, const std::string& e) {
            error = e;
            SetEvent(done);
        });
        pipeline.start(nullptr, nullptr, {});
        WaitForSingleObject(done, 5000);
        pipeline.stop();
        if (!error.empty()) throw Error(error);
        return 0;
    }

    if (command == "camera") {
        const auto feed = std::make_shared<CameraFeed>();
        std::string problem;
        CapturePipeline::Events events;
        events.failed = events.warning = [&](const std::string& m) {
            problem = m;
            SetEvent(g_interrupt);
        };
        events.sourceClosed = [&] { events.failed("The window was closed"); };
        CapturePipeline pipeline(c, openCaptureSource(c, 0), nullptr, events);
        pipeline.setCamera(feed);
        pipeline.start(nullptr, nullptr, {});
        uint64_t before = 0;
        for (int t = 1; WaitForSingleObject(g_interrupt, 1000) != WAIT_OBJECT_0; ++t) {
            const auto now = feed->published();
            print(std::format("t={} pictures={} {}\n", t, now - std::exchange(before, now), feed->inUse() ? "in use" : "not in use"));
            fflush(stdout);
            if (seconds > 0 && t >= seconds) break;
        }
        pipeline.stop();
        if (!problem.empty()) throw Error(problem);
        return 0;
    }

    // A full probe loads every vendor runtime; the presence of a matching adapter is enough here.
    std::vector<EncoderInfo> encoders = knownEncoders();
    const bool nvidia = GraphicsDevice::createForVendor(kVendorNvidia) != nullptr, amd = GraphicsDevice::createForVendor(kVendorAmd) != nullptr,
               intel = GraphicsDevice::createForVendor(kVendorIntel) != nullptr;
    for (auto& e : encoders)
        e.available = e.backend == EncoderBackend::Software || (e.backend == EncoderBackend::Nvenc && nvidia) ||
                      (e.backend == EncoderBackend::Amf && amd) || (e.backend == EncoderBackend::Qsv && intel);

    std::atomic<bool> mustStop = false;
    RecordingSession session(c, encoders, nullptr, journalDir, [&](RecordingSession::Event e, const std::string& m) {
        print(std::format("{}  {}\n", e == RecordingSession::Event::Warning ? "WARNING" : "STOP", m));
        if (e != RecordingSession::Event::Warning) {
            mustStop = true;
            SetEvent(g_interrupt);
        }
    });
    print(std::format("recording  {}x{} {} fps  {}  {}  {}\n", session.outputSize().width, session.outputSize().height, c.fps, session.plan().label(),
                      session.captureMethod(), session.adapterName()));
    fflush(stdout);
    bool pausedOnce = false;
    int lastPrinted = 0;
    while (WaitForSingleObject(g_interrupt, 5) != WAIT_OBJECT_0) {
        const double t = session.seconds();
        if (pauseAt >= 0 && !pausedOnce && t >= pauseAt) {
            pausedOnce = true;
            session.pause();
            WaitForSingleObject(g_interrupt, DWORD(pauseFor * 1000));
            session.resume();
        }
        if (seconds > 0 && t >= seconds) break;
        if (live && int(t) != lastPrinted) {
            lastPrinted = int(t);
            const auto s = session.stats();
            print(std::format("t={:.0f} captured={:.1f} encoded={:.1f} dropped={} repeated={} bitrate={:.2f}Mbps cpu={:.1f}% gpu={:.0f}% enc={:.0f}% ram={:.0f}MB ws={:.0f}MB vram={:.0f}MB file={:.1f}MB\n",
                              s.seconds, s.capturedFps, s.encodedFps, s.droppedFrames, s.repeatedFrames, s.bitrateMbps, s.system.cpuPercent, s.system.gpuPercent,
                              s.system.gpuEncodePercent, double(s.system.privateBytes) / 1048576, double(s.system.workingSet) / 1048576, double(s.videoMemory) / 1048576, double(s.fileBytes) / 1e6));
            fflush(stdout);
        }
    }
    const auto r = session.stop();
    const auto& t = r.totals;
    print(std::format("result  {}  {}\n", r.ok ? "OK" : "FAILED", r.problem));
    if (!r.notice.empty()) print("notice  " + r.notice + "\n");
    print(std::format("file  {}\nmedia  {}\n", pathUtf8(r.file), describe(r.info)));
    print(std::format("totals  seconds={:.3f} captured={:.2f}fps encoded={} dropped={} repeated={} bitrate={:.2f}Mbps cpu={:.1f}% gpu={:.1f}% peakram={:.0f}MB\n", t.seconds,
                      t.capturedFps, t.encodedFrames, t.droppedFrames, t.repeatedFrames, t.bitrateMbps, t.system.cpuPercent, t.system.gpuPercent, double(t.system.privateBytes) / 1048576));
    return r.ok ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    ComScope com;
    g_interrupt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(toUtf8(argv[i]));
    if (GetEnvironmentVariableW(L"PIXELCAPTURE_LOG", nullptr, 0)) setLogToStderr(true);
    try {
        return run(std::move(args));
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

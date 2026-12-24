#include "AppSettings.h"

#include <QDir>
#include <QPoint>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>

using namespace pc;

namespace {
QString w(const std::wstring& s) { return QString::fromStdWString(s); }

template <class E> E readEnum(const QSettings& s, const char* key, E fallback, int count) {
    const int v = s.value(QLatin1String(key), int(fallback)).toInt();
    return v >= 0 && v < count ? E(v) : fallback;
}
constexpr int kSettingsVersion = 4;
}  // namespace

const std::vector<Preset>& presets() {
    static const std::vector<Preset> list = {
        {"Recommended", "Sharp at the original size, smooth, plays everywhere", 60, Quality::Ultra, ChromaMode::Yuv420, VideoCodec::H264},
        {"High performance", "120 FPS on the graphics card's encoder", 120, Quality::High, ChromaMode::Yuv420, VideoCodec::H264},
        {"Code and text", "Full colour detail for small text, encoded on the CPU", 30, Quality::VisuallyLossless, ChromaMode::Yuv444, VideoCodec::H264},
        {"Lossless archive", "Every pixel exactly as on screen, large files", 60, Quality::TrueLossless, ChromaMode::Rgb, VideoCodec::H264},
    };
    return list;
}

int presetFps(const RecordingConfig& c, const Preset& p) { return c.target.kind == SourceKind::Webcam ? std::min(p.fps, 30) : p.fps; }

void applyPreset(RecordingConfig& c, const Preset& p) {
    c.fps = presetFps(c, p);
    c.quality = p.quality;
    c.chroma = p.chroma;
    c.codec = p.codec;
    c.backend = EncoderBackend::Auto;
    c.method = CaptureMethod::Auto;
    c.outputSize = {};  // any other size resamples the picture and softens text
    c.exactOutputSize = false;
    c.audio.codec = AudioCodec::Aac;
    c.container = p.quality == Quality::TrueLossless ? Container::Mkv : Container::Mp4;
}

int matchingPreset(const RecordingConfig& c) {
    if (!c.outputSize.empty()) return -1;
    const auto& list = presets();
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& p = list[i];
        const bool chroma = p.quality == Quality::TrueLossless || p.chroma == c.chroma;
        if (presetFps(c, p) == c.fps && p.quality == c.quality && p.codec == c.codec && chroma) return int(i);
    }
    return -1;
}

AppSettings::AppSettings(QObject* parent) : QObject(parent) { load(); }

void AppSettings::setSourceKind(SourceKind kind) {
    auto& r = recording;
    if ((kind == SourceKind::Webcam) != (r.target.kind == SourceKind::Webcam)) std::swap(r.fps, otherFps_);
    r.target.kind = kind;
}

QString AppSettings::dataDir() {
    const auto custom = qEnvironmentVariable("PIXELCAPTURE_DATA_DIR");  // used by tests
    return custom.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/PixelCapture") : custom;
}

QString AppSettings::defaultOutputDir() {
    return QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/PixelCapture"));
}

void AppSettings::load() {
    const QSettings s(dataDir() + QStringLiteral("/settings.ini"), QSettings::IniFormat);
    const auto text = [&](const char* k, const QString& d = {}) { return s.value(QLatin1String(k), d).toString(); };
    const auto flag = [&](const char* k, bool d) { return s.value(QLatin1String(k), d).toBool(); };
    const auto number = [&](const char* k, int d, int lo, int hi) { return std::clamp(s.value(QLatin1String(k), d).toInt(), lo, hi); };
    const auto real = [&](const char* k, float d, float lo, float hi) { return std::clamp(s.value(QLatin1String(k), d).toFloat(), lo, hi); };
    auto& r = recording;

    r.target.kind = readEnum(s, "source/kind", SourceKind::Display, 4);
    if (r.target.kind == SourceKind::Window) r.target.kind = SourceKind::Display;  // window handles do not survive a restart
    r.target.displayName = text("source/display").toStdWString();
    const auto region = s.value(QStringLiteral("source/region")).toRect();
    r.target.region = {region.x(), region.y(), region.width(), region.height()};
    if (r.target.kind == SourceKind::Region && r.target.region.empty()) r.target.kind = SourceKind::Display;
    r.method = readEnum(s, "video/method", CaptureMethod::Auto, 3);
    r.fps = number("video/fps", 60, 1, 240);
    otherFps_ = number("webcam/fps", 30, 1, 240);
    if (r.target.kind == SourceKind::Webcam) std::swap(r.fps, otherFps_);
    r.outputSize = {number("video/width", 0, 0, 16384), number("video/height", 0, 0, 16384)};
    r.exactOutputSize = flag("video/exactSize", false);
    r.codec = readEnum(s, "video/codec", VideoCodec::H264, 4);
    r.backend = readEnum(s, "video/encoder", EncoderBackend::Auto, 5);
    r.quality = readEnum(s, "video/quality", Quality::Ultra, 5);
    r.chroma = readEnum(s, "video/chroma", ChromaMode::Yuv420, 3);
    r.container = readEnum(s, "video/container", Container::Mp4, 3);
    r.captureCursor = flag("overlay/cursor", true);
    r.highlightCursor = flag("overlay/highlight", false);
    r.showClicks = flag("overlay/clicks", false);
    r.webcam.enabled = flag("webcam/enabled", false);
    r.webcam.deviceId = text("webcam/device").toStdWString();
    r.webcam.x = real("webcam/x", 0.98f, 0, 1);
    r.webcam.y = real("webcam/y", 0.98f, 0, 1);
    r.webcam.size = real("webcam/size", 0.22f, 0.08f, 0.6f);
    // The filter of version 1.2.0 was a different one, so its setting does not carry over.
    if (number("app/settingsVersion", 1, 1, 1000) >= 3) r.webcam.clarity = real("webcam/clarity", 0.5f, 0, 1);
    // Until version 1.2.1 many cameras stayed too dark, so a brightness chosen then does not fit any more.
    if (number("app/settingsVersion", 1, 1, 1000) >= 4) r.webcam.brightness = real("webcam/brightness", 0, -1, 1);
    r.audio.system.enabled = flag("audio/system", true);
    r.audio.system.deviceId = text("audio/systemDevice").toStdWString();
    r.audio.system.gain = real("audio/systemGain", 1, 0, 2);
    r.audio.microphone.enabled = flag("audio/microphone", false);
    r.audio.microphone.deviceId = text("audio/microphoneDevice").toStdWString();
    r.audio.microphone.gain = real("audio/microphoneGain", 1, 0, 2);
    r.audio.noiseReduction = flag("audio/noiseReduction", false);
    r.audio.sampleRate = number("audio/sampleRate", 48000, 44100, 96000);
    r.audio.bitrateKbps = number("audio/bitrate", 256, 96, 320);
    r.audio.codec = readEnum(s, "audio/codec", AudioCodec::Aac, 3);
    r.audio.layout = readEnum(s, "audio/tracks", TrackLayout::Mixed, 3);
    r.outputDir = text("files/folder", defaultOutputDir()).toStdWString();
    r.filePrefix = text("files/prefix", QStringLiteral("PixelCapture")).toStdWString();

    // Version 1.0.3 changed the defaults. Older files get them once, and the window says so.
    if (s.contains(QStringLiteral("video/fps")) && number("app/settingsVersion", 1, 1, 1000) < 2 && matchingPreset(r) != 0) {
        applyPreset(r, presets().front());
        updatedDefaults = true;
    }

    countdownSeconds = number("app/countdown", 3, 0, 10);
    limitMinutes = number("app/limitMinutes", 0, 0, 24 * 60);
    minimizeOnRecord = flag("app/minimizeOnRecord", true);
    showToolbar = flag("app/toolbar", true);
    excludeOwnWindows = flag("app/excludeOwnWindows", true);
    livePreview = flag("app/livePreview", true);
    r.previewWhileRecording = flag("app/previewWhileRecording", true);
    closeToTray = flag("app/closeToTray", true);
    showWhenFinished = flag("app/showWhenFinished", true);
    toolbarPosition = s.value(QStringLiteral("app/toolbarPosition"), QPoint(-1, -1)).toPoint();
    const auto key = [&](const char* k, const char* d) { return QKeySequence(text(k, QLatin1String(d)), QKeySequence::PortableText); };
    hotkeyRecord = key("hotkeys/record", "Ctrl+Shift+F9");
    hotkeyPause = key("hotkeys/pause", "Ctrl+Shift+F10");
    hotkeyScreenshot = key("hotkeys/screenshot", "Ctrl+Shift+F11");
    hotkeyMute = key("hotkeys/mute", "Ctrl+Shift+F12");
}

void AppSettings::save() {
    QDir().mkpath(dataDir());
    QSettings s(dataDir() + QStringLiteral("/settings.ini"), QSettings::IniFormat);
    const auto put = [&](const char* k, const QVariant& v) { s.setValue(QLatin1String(k), v); };
    const auto& r = recording;
    put("app/settingsVersion", kSettingsVersion);
    put("source/kind", int(r.target.kind));
    put("source/display", w(r.target.displayName));
    put("source/region", QRect(r.target.region.x, r.target.region.y, r.target.region.width, r.target.region.height));
    put("video/method", int(r.method));
    const bool camera = r.target.kind == SourceKind::Webcam;
    put("video/fps", camera ? otherFps_ : r.fps);
    put("webcam/fps", camera ? r.fps : otherFps_);
    put("video/width", r.outputSize.width);
    put("video/height", r.outputSize.height);
    put("video/exactSize", r.exactOutputSize);
    put("video/codec", int(r.codec));
    put("video/encoder", int(r.backend));
    put("video/quality", int(r.quality));
    put("video/chroma", int(r.chroma));
    put("video/container", int(r.container));
    put("overlay/cursor", r.captureCursor);
    put("overlay/highlight", r.highlightCursor);
    put("overlay/clicks", r.showClicks);
    put("webcam/enabled", r.webcam.enabled);
    put("webcam/device", w(r.webcam.deviceId));
    put("webcam/x", r.webcam.x);
    put("webcam/y", r.webcam.y);
    put("webcam/size", r.webcam.size);
    put("webcam/clarity", r.webcam.clarity);
    put("webcam/brightness", r.webcam.brightness);
    put("audio/system", r.audio.system.enabled);
    put("audio/systemDevice", w(r.audio.system.deviceId));
    put("audio/systemGain", r.audio.system.gain);
    put("audio/microphone", r.audio.microphone.enabled);
    put("audio/microphoneDevice", w(r.audio.microphone.deviceId));
    put("audio/microphoneGain", r.audio.microphone.gain);
    put("audio/noiseReduction", r.audio.noiseReduction);
    put("audio/sampleRate", r.audio.sampleRate);
    put("audio/bitrate", r.audio.bitrateKbps);
    put("audio/codec", int(r.audio.codec));
    put("audio/tracks", int(r.audio.layout));
    put("files/folder", w(r.outputDir.wstring()));
    put("files/prefix", w(r.filePrefix));
    put("app/countdown", countdownSeconds);
    put("app/limitMinutes", limitMinutes);
    put("app/minimizeOnRecord", minimizeOnRecord);
    put("app/toolbar", showToolbar);
    put("app/excludeOwnWindows", excludeOwnWindows);
    put("app/livePreview", livePreview);
    put("app/previewWhileRecording", r.previewWhileRecording);
    put("app/closeToTray", closeToTray);
    put("app/showWhenFinished", showWhenFinished);
    put("app/toolbarPosition", toolbarPosition);
    put("hotkeys/record", hotkeyRecord.toString(QKeySequence::PortableText));
    put("hotkeys/pause", hotkeyPause.toString(QKeySequence::PortableText));
    put("hotkeys/screenshot", hotkeyScreenshot.toString(QKeySequence::PortableText));
    put("hotkeys/mute", hotkeyMute.toString(QKeySequence::PortableText));
}

void AppSettings::touch() {
    if (!saveScheduled_) {
        saveScheduled_ = true;
        QTimer::singleShot(400, this, [this] {
            saveScheduled_ = false;
            save();
        });
    }
    Q_EMIT changed();
}

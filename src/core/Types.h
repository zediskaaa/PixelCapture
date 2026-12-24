#pragma once

#include "Common.h"

#include <optional>
#include <string>
#include <vector>

namespace pc {

struct Size {
    int width = 0;
    int height = 0;
    bool operator==(const Size&) const = default;
    bool empty() const { return width <= 0 || height <= 0; }
};

struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool operator==(const Rect&) const = default;
    bool empty() const { return width <= 0 || height <= 0; }
};

enum class SourceKind { Display, Window, Region };
enum class CaptureMethod { Auto, GraphicsCapture, DesktopDuplication };
enum class VideoCodec { H264, Hevc, Av1, Ffv1 };
enum class EncoderBackend { Auto, Nvenc, Amf, Qsv, Software };
enum class Quality { Standard, High, Ultra, VisuallyLossless, TrueLossless };
enum class ChromaMode { Yuv420, Yuv444, Rgb };
enum class Container { Mkv, Mp4, Mov };
enum class AudioCodec { Aac, Flac, Pcm };
enum class TrackLayout { Mixed, Separate, MixedAndSeparate };

struct CaptureTarget {
    SourceKind kind = SourceKind::Display;
    std::wstring displayName;  // \\.\DISPLAY1; empty means the primary display
    HWND window = nullptr;
    Rect region;               // physical pixels, relative to the display's top-left corner
};

struct AudioInputConfig {
    bool enabled = false;
    std::wstring deviceId;  // empty follows the Windows default device
    float gain = 1.0f;
    bool muted = false;
};

struct AudioConfig {
    AudioInputConfig system{true};
    AudioInputConfig microphone{false};
    bool noiseReduction = false;
    int sampleRate = 48000;
    int bitrateKbps = 256;
    AudioCodec codec = AudioCodec::Aac;
    TrackLayout layout = TrackLayout::Mixed;
};

struct RecordingConfig {
    CaptureTarget target;
    CaptureMethod method = CaptureMethod::Auto;
    int fps = 60;
    Size outputSize;           // empty records at native resolution
    bool exactOutputSize = false;  // letterbox into outputSize instead of fitting the aspect ratio
    VideoCodec codec = VideoCodec::H264;
    EncoderBackend backend = EncoderBackend::Auto;
    Quality quality = Quality::Ultra;
    ChromaMode chroma = ChromaMode::Yuv420;
    bool captureCursor = true;
    bool highlightCursor = false;
    bool showClicks = false;
    AudioConfig audio;
    std::filesystem::path outputDir;
    std::wstring filePrefix = L"PixelCapture";
    Container container = Container::Mkv;
    bool previewWhileRecording = true;
};

// Highest frame rate that shows every picture of a display equally long and stays within H.264 level 5.2,
// which common players, phones and graphics cards decode.
int smoothFps(double refreshHz, Size picture);

const char* displayName(VideoCodec v);
const char* displayName(EncoderBackend v);
const char* displayName(Quality v);
const char* displayName(ChromaMode v);
const wchar_t* fileExtension(Container v);

// Size of the encoded picture for a source of `source` pixels. 4:2:0 needs even dimensions,
// so an odd source loses its last row/column rather than being resampled.
Size resolveOutputSize(Size source, const RecordingConfig& config);

// Largest rectangle with the aspect ratio of `content` centred in `frame`.
// Content that already fits is never enlarged when `allowUpscale` is false.
Rect fitRect(Size content, Size frame, bool allowUpscale);

}  // namespace pc

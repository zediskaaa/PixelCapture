#include "Types.h"

#include <algorithm>
#include <cmath>

namespace pc {

int smoothFps(double refreshHz, Size picture) {
    if (refreshHz <= 1) return 60;
    const double blocks = std::ceil(picture.width / 16.0) * std::ceil(picture.height / 16.0);
    const double most = std::min(165.0, blocks > 0 ? 2073600 / blocks : 165.0);
    for (int n = 1; refreshHz / n > 59; ++n)
        if (refreshHz / n <= most) return int(std::lround(refreshHz / n));
    return int(std::lround(std::min(refreshHz, 60.0)));
}

const char* displayName(VideoCodec v) {
    switch (v) {
        case VideoCodec::H264: return "H.264";
        case VideoCodec::Hevc: return "HEVC";
        case VideoCodec::Av1: return "AV1";
        case VideoCodec::Ffv1: return "FFV1";
    }
    return "";
}
const char* displayName(EncoderBackend v) {
    switch (v) {
        case EncoderBackend::Auto: return "Automatic";
        case EncoderBackend::Nvenc: return "NVIDIA NVENC";
        case EncoderBackend::Amf: return "AMD AMF";
        case EncoderBackend::Qsv: return "Intel Quick Sync";
        case EncoderBackend::Software: return "CPU";
    }
    return "";
}
const char* displayName(Quality v) {
    switch (v) {
        case Quality::Standard: return "Standard";
        case Quality::High: return "High quality";
        case Quality::Ultra: return "Ultra quality";
        case Quality::VisuallyLossless: return "Visually lossless";
        case Quality::TrueLossless: return "True lossless";
    }
    return "";
}
const char* displayName(ChromaMode v) {
    switch (v) {
        case ChromaMode::Yuv420: return "4:2:0";
        case ChromaMode::Yuv444: return "4:4:4";
        case ChromaMode::Rgb: return "RGB";
    }
    return "";
}
const wchar_t* fileExtension(Container v) {
    switch (v) {
        case Container::Mkv: return L".mkv";
        case Container::Mp4: return L".mp4";
        case Container::Mov: return L".mov";
    }
    return L".mkv";
}

Size resolveOutputSize(Size source, const RecordingConfig& config) {
    Size out = source;
    if (!config.outputSize.empty()) {
        if (config.exactOutputSize) {
            out = config.outputSize;
        } else {
            // Presets such as 1080p describe a box; a portrait source uses the box on its side.
            Size box = config.outputSize;
            if (source.height > source.width) std::swap(box.width, box.height);
            const double scale = std::min(double(box.width) / source.width, double(box.height) / source.height);
            out = {int(std::lround(source.width * scale)), int(std::lround(source.height * scale))};
        }
    }
    const bool lossless = config.quality == Quality::TrueLossless || config.codec == VideoCodec::Ffv1;
    if (config.chroma == ChromaMode::Yuv420 && !lossless) {
        out.width &= ~1;
        out.height &= ~1;
    }
    out.width = std::max(out.width, 2);
    out.height = std::max(out.height, 2);
    return out;
}

Rect fitRect(Size content, Size frame, bool allowUpscale) {
    if (content.empty() || frame.empty()) return {};
    double scale = std::min(double(frame.width) / content.width, double(frame.height) / content.height);
    if (!allowUpscale) scale = std::min(scale, 1.0);
    const int w = std::clamp(int(std::lround(content.width * scale)), 1, frame.width);
    const int h = std::clamp(int(std::lround(content.height * scale)), 1, frame.height);
    return {(frame.width - w) / 2, (frame.height - h) / 2, w, h};
}

}  // namespace pc

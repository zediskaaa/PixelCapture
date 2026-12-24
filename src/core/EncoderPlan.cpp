#include "EncoderPlan.h"

#include <algorithm>

namespace pc {
namespace {

// Quantiser per preset. Lower is better. Hardware encoders need a slightly lower value than the
// CRF scale of x264/x265 for the same visual result because they have no psychovisual tuning.
int quantiser(VideoCodec codec, EncoderBackend backend, Quality q) {
    const int i = std::min(int(q), 3);
    if (codec == VideoCodec::Av1) {
        static constexpr int crf[] = {32, 24, 16, 10};     // libsvtav1 0..63
        static constexpr int qidx[] = {110, 80, 50, 28};   // av1_amf / av1_nvenc 0..255
        static constexpr int icq[] = {27, 22, 17, 12};     // av1_qsv 1..51
        if (backend == EncoderBackend::Software) return crf[i];
        return backend == EncoderBackend::Qsv ? icq[i] : qidx[i];
    }
    if (backend == EncoderBackend::Software) {
        static constexpr int h264[] = {23, 18, 14, 10};
        static constexpr int hevc[] = {20, 15, 11, 7};  // ultrafast x265 needs more bits than x264
        return codec == VideoCodec::Hevc ? hevc[i] : h264[i];
    }
    static constexpr int h264[] = {24, 19, 15, 11};
    static constexpr int hevc[] = {25, 20, 16, 12};
    return codec == VideoCodec::Hevc ? hevc[i] : h264[i];
}

const char* encoderName(VideoCodec codec, EncoderBackend backend, bool rgb) {
    switch (codec) {
        case VideoCodec::H264:
            switch (backend) {
                case EncoderBackend::Nvenc: return "h264_nvenc";
                case EncoderBackend::Amf: return "h264_amf";
                case EncoderBackend::Qsv: return "h264_qsv";
                default: return rgb ? "libx264rgb" : "libx264";
            }
        case VideoCodec::Hevc:
            switch (backend) {
                case EncoderBackend::Nvenc: return "hevc_nvenc";
                case EncoderBackend::Amf: return "hevc_amf";
                case EncoderBackend::Qsv: return "hevc_qsv";
                default: return "libx265";
            }
        case VideoCodec::Av1:
            switch (backend) {
                case EncoderBackend::Nvenc: return "av1_nvenc";
                case EncoderBackend::Amf: return "av1_amf";
                case EncoderBackend::Qsv: return "av1_qsv";
                default: return "libsvtav1";
            }
        case VideoCodec::Ffv1: return "ffv1";
    }
    return "";
}

}  // namespace

std::string EncoderPlan::label() const {
    return std::format("{} ({}) · {} · {}", displayName(codec), displayName(backend), displayName(chroma), rateControl);
}

const std::vector<EncoderInfo>& knownEncoders() {
    static const std::vector<EncoderInfo> list = [] {
        std::vector<EncoderInfo> v;
        for (auto codec : {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Av1})
            for (auto backend : {EncoderBackend::Nvenc, EncoderBackend::Amf, EncoderBackend::Qsv, EncoderBackend::Software})
                v.push_back({encoderName(codec, backend, false), codec, backend});
        v.push_back({"ffv1", VideoCodec::Ffv1, EncoderBackend::Software});
        return v;
    }();
    return list;
}

bool supportsChroma(EncoderBackend backend, VideoCodec codec, ChromaMode chroma) {
    if (codec == VideoCodec::Ffv1) return chroma == ChromaMode::Rgb;
    if (chroma == ChromaMode::Yuv420) return true;
    if (backend == EncoderBackend::Software)
        return codec == VideoCodec::H264 || codec == VideoCodec::Hevc;
    // NVENC encodes 4:4:4 H.264 and HEVC. AMF has no 4:4:4 mode; Quick Sync support varies too
    // much between generations to promise it, so the CPU encoder takes over in both cases.
    return backend == EncoderBackend::Nvenc && chroma == ChromaMode::Yuv444 && codec != VideoCodec::Av1;
}

EncoderPlan makePlan(VideoCodec codec, EncoderBackend backend, Quality quality, ChromaMode chroma, int fps) {
    EncoderPlan p;
    p.codec = codec;
    p.gop = std::max(1, fps * 2);
    p.lossless = quality == Quality::TrueLossless || codec == VideoCodec::Ffv1;
    if (p.lossless) {
        // Converting RGB to 8-bit YUV already rounds, so lossless recording always stays in RGB
        // and always runs on an encoder with a mathematically lossless RGB mode.
        backend = EncoderBackend::Software;
        chroma = ChromaMode::Rgb;
        if (codec == VideoCodec::Av1) codec = p.codec = VideoCodec::Ffv1;
    }
    p.backend = backend;
    p.chroma = chroma;
    p.encoder = encoderName(codec, backend, chroma == ChromaMode::Rgb);
    p.qp = p.lossless ? 0 : quantiser(codec, backend, quality);
    const auto qp = std::to_string(p.qp);
    // x264 and x265 quantise full-resolution chroma harder than luma by default. People choose 4:4:4
    // for its colour detail, so undo that.
    const bool fullChroma = chroma == ChromaMode::Yuv444;
    auto& o = p.options;

    switch (backend) {
        case EncoderBackend::Nvenc:
            p.gpuInput = chroma == ChromaMode::Yuv420;
            p.pixelFormat = p.gpuInput ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV444P;
            o = {{"preset", "p4"}, {"tune", "hq"}, {"rc", "constqp"}, {"qp", qp}, {"bf", "0"}, {"delay", "0"}, {"surfaces", "8"}};
            if (codec == VideoCodec::H264) o.push_back({"profile", chroma == ChromaMode::Yuv444 ? "high444p" : "high"});
            if (codec == VideoCodec::Hevc) o.push_back({"profile", chroma == ChromaMode::Yuv444 ? "rext" : "main"});
            p.rateControl = "CQP " + qp;
            break;
        case EncoderBackend::Amf:
            p.gpuInput = true;
            p.pixelFormat = AV_PIX_FMT_NV12;
            o = {{"usage", "transcoding"}, {"rc", "cqp"}, {"qp_i", qp}, {"qp_p", qp}, {"async_depth", "4"}};
            // The balanced preset keeps 1080p120 real time on integrated Radeon graphics.
            o.push_back({"quality", fps > 120 ? "speed" : "balanced"});
            if (codec == VideoCodec::H264) o.push_back({"profile", "high"});
            p.rateControl = "CQP " + qp;
            break;
        case EncoderBackend::Qsv:
            p.pixelFormat = AV_PIX_FMT_NV12;
            o = {{"preset", "faster"}, {"global_quality", qp}, {"async_depth", "4"}, {"bf", "0"}};
            if (codec == VideoCodec::H264) o.push_back({"look_ahead", "0"});  // plain ICQ, no lookahead latency
            p.rateControl = "ICQ " + qp;
            break;
        default:
            switch (codec) {
                case VideoCodec::H264:
                    p.pixelFormat = chroma == ChromaMode::Rgb   ? AV_PIX_FMT_BGR0
                                    : chroma == ChromaMode::Yuv444 ? AV_PIX_FMT_YUV444P
                                                                   : AV_PIX_FMT_NV12;
                    if (p.lossless) {
                        o = {{"preset", "ultrafast"}, {"qp", "0"}};
                        p.rateControl = "Lossless QP 0";
                    } else {
                        // Short lookahead and no B-frames keep the frame queue, and so RAM, small.
                        o = {{"preset", fps > 60 ? "ultrafast" : "superfast"}, {"crf", qp}, {"bf", "0"},
                             {"x264-params", std::string("rc-lookahead=5:sync-lookahead=0:aq-mode=1") + (fullChroma ? ":chroma-qp-offset=-9" : "")}};
                        p.rateControl = "CRF " + qp;
                    }
                    break;
                case VideoCodec::Hevc:
                    p.pixelFormat = chroma == ChromaMode::Rgb   ? AV_PIX_FMT_GBRP
                                    : chroma == ChromaMode::Yuv444 ? AV_PIX_FMT_YUV444P
                                                                   : AV_PIX_FMT_YUV420P;
                    if (p.lossless) {
                        o = {{"preset", "ultrafast"}, {"x265-params", "lossless=1:log-level=error:frame-threads=2:rc-lookahead=5:bframes=0"}};
                        p.rateControl = "Lossless";
                    } else {
                        o = {{"preset", "ultrafast"}, {"crf", qp}, {"x265-params", std::string("log-level=error:frame-threads=2:rc-lookahead=5:bframes=0") + (fullChroma ? ":cbqpoffs=-6:crqpoffs=-6" : "")}};
                        p.rateControl = "CRF " + qp;
                    }
                    break;
                case VideoCodec::Av1:
                    p.pixelFormat = AV_PIX_FMT_YUV420P;
                    o = {{"preset", fps > 60 ? "12" : "10"}, {"crf", qp}, {"svtav1-params", "scm=1:lookahead=0"}};
                    p.rateControl = "CRF " + qp;
                    break;
                case VideoCodec::Ffv1:
                    p.pixelFormat = AV_PIX_FMT_BGR0;
                    p.gop = 1;
                    o = {{"level", "3"}, {"coder", "0"}, {"context", "0"}, {"slices", "12"}, {"slicecrc", "1"}};
                    p.rateControl = "Lossless";
                    break;
            }
            break;
    }
    return p;
}

std::vector<EncoderPlan> candidatePlans(const RecordingConfig& config, const std::vector<EncoderInfo>& encoders) {
    std::vector<EncoderPlan> plans;
    const bool lossless = config.quality == Quality::TrueLossless || config.codec == VideoCodec::Ffv1;
    if (lossless) {
        plans.push_back(makePlan(config.codec, EncoderBackend::Software, config.quality, ChromaMode::Rgb, config.fps));
        return plans;
    }
    const auto add = [&](EncoderBackend b) {
        if (!supportsChroma(b, config.codec, config.chroma)) return;
        const auto plan = makePlan(config.codec, b, config.quality, config.chroma, config.fps);
        const bool usable = std::any_of(encoders.begin(), encoders.end(), [&](const EncoderInfo& e) {
            return e.available && e.codec == config.codec && e.backend == b;
        });
        if (usable) plans.push_back(plan);
    };
    if (config.backend != EncoderBackend::Auto) {
        add(config.backend);
    } else {
        for (auto b : {EncoderBackend::Nvenc, EncoderBackend::Amf, EncoderBackend::Qsv, EncoderBackend::Software}) add(b);
    }
    return plans;
}

std::string containerProblem(Container container, VideoCodec codec, Quality quality, AudioCodec audio) {
    if (container == Container::Mkv) return {};
    const bool ffv1 = codec == VideoCodec::Ffv1 || (codec == VideoCodec::Av1 && quality == Quality::TrueLossless);
    if (ffv1) return "FFV1 video can only be stored in MKV.";
    if (container == Container::Mov && codec == VideoCodec::Av1) return "AV1 video cannot be stored in MOV. Use MKV or MP4.";
    if (container == Container::Mov && audio == AudioCodec::Flac) return "FLAC audio cannot be stored in MOV. Use PCM or AAC.";
    return {};
}

}  // namespace pc

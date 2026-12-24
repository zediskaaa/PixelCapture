#pragma once

#include "Types.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <utility>

namespace pc {

// The concrete FFmpeg configuration a set of user choices resolves to. Pure data, so tests can
// check that every preset maps to real encoder parameters.
struct EncoderPlan {
    std::string encoder;          // FFmpeg encoder name, e.g. "h264_amf"
    VideoCodec codec = VideoCodec::H264;
    EncoderBackend backend = EncoderBackend::Software;
    ChromaMode chroma = ChromaMode::Yuv420;
    AVPixelFormat pixelFormat = AV_PIX_FMT_NONE;  // layout of the picture handed to the encoder
    bool gpuInput = false;        // pictures stay in Direct3D 11 textures
    bool lossless = false;
    int qp = 0;                   // QP / CRF value in the encoder's own scale
    int gop = 0;
    std::vector<std::pair<std::string, std::string>> options;
    std::string rateControl;      // human readable, e.g. "CQP 18"

    std::string label() const;
};

struct EncoderInfo {
    std::string name;
    VideoCodec codec;
    EncoderBackend backend;
    bool available = false;       // an actual test encode succeeded on this machine
    std::string detail;           // failure reason
};

// Every encoder PixelCapture knows, in order of preference.
const std::vector<EncoderInfo>& knownEncoders();

bool supportsChroma(EncoderBackend backend, VideoCodec codec, ChromaMode chroma);

EncoderPlan makePlan(VideoCodec codec, EncoderBackend backend, Quality quality, ChromaMode chroma, int fps);

// Plans to try in order for a configuration, given the encoders that passed the probe.
// An explicit backend choice yields only that backend.
std::vector<EncoderPlan> candidatePlans(const RecordingConfig& config, const std::vector<EncoderInfo>& encoders);

// Containers that can hold the combination without re-encoding. Returns an empty string when fine.
std::string containerProblem(Container container, VideoCodec codec, Quality quality, AudioCodec audio);

}  // namespace pc

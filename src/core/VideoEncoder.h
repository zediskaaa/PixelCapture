#pragma once

#include "EncoderPlan.h"
#include "GraphicsDevice.h"

#include <functional>
#include <memory>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace pc {

struct FrameDeleter { void operator()(AVFrame* f) const; };
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

class VideoEncoder {
public:
    // Opens the encoder. Throws when the hardware or driver refuses the configuration.
    VideoEncoder(const EncoderPlan& plan, Size size, int fps, std::shared_ptr<GraphicsDevice> device);
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    const EncoderPlan& plan() const { return plan_; }
    const AVCodecContext* context() const { return codec_; }

    // Empty picture in the layout the encoder expects, taken from a reused pool.
    FramePtr allocateFrame();

    using PacketSink = std::function<void(AVPacket*)>;
    // Encodes one picture; null flushes. Finished packets go to `sink`.
    void encode(const AVFrame* frame, const PacketSink& sink);

private:
    EncoderPlan plan_;
    std::shared_ptr<GraphicsDevice> device_;
    AVCodecContext* codec_ = nullptr;
    AVPacket* packet_ = nullptr;
    struct SoftwarePool;
    std::unique_ptr<SoftwarePool> pool_;
};

// Test-encodes a few pictures with every known encoder to learn what really works here.
// Loads vendor runtimes, so the application runs it in a short-lived helper process.
std::vector<EncoderInfo> probeEncoders();

}  // namespace pc

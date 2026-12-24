#include "VideoEncoder.h"

#include <algorithm>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
}

namespace pc {

void FrameDeleter::operator()(AVFrame* f) const { av_frame_free(&f); }

struct VideoEncoder::SoftwarePool {
    AVBufferPool* pool = nullptr;
    int size = 0;
    ~SoftwarePool() { av_buffer_pool_uninit(&pool); }
};

VideoEncoder::VideoEncoder(const EncoderPlan& plan, Size size, int fps, std::shared_ptr<GraphicsDevice> device)
    : plan_(plan), device_(std::move(device)) {
    const AVCodec* codec = avcodec_find_encoder_by_name(plan.encoder.c_str());
    if (!codec) throw Error("Encoder " + plan.encoder + " is not part of this build");
    codec_ = avcodec_alloc_context3(codec);
    packet_ = av_packet_alloc();
    try {
        codec_->width = size.width;
        codec_->height = size.height;
        codec_->time_base = {1, fps};
        codec_->framerate = {fps, 1};
        codec_->pkt_timebase = codec_->time_base;
        codec_->sample_aspect_ratio = {1, 1};
        codec_->gop_size = plan.gop;
        codec_->max_b_frames = 0;
        codec_->color_primaries = AVCOL_PRI_BT709;
        codec_->color_trc = AVCOL_TRC_IEC61966_2_1;
        const bool rgb = plan.chroma == ChromaMode::Rgb;
        if (!rgb) codec_->color_trc = AVCOL_TRC_BT709;
        codec_->colorspace = rgb ? AVCOL_SPC_RGB : AVCOL_SPC_BT709;
        codec_->color_range = rgb ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        if (plan.chroma == ChromaMode::Yuv420) codec_->chroma_sample_location = AVCHROMA_LOC_LEFT;
        codec_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (plan.encoder == "ffv1") {
            codec_->thread_count = 0;
            codec_->thread_type = FF_THREAD_SLICE;
        }

        if (plan.gpuInput) {
            codec_->pix_fmt = AV_PIX_FMT_D3D11;
            codec_->hw_device_ctx = av_buffer_ref(device_->ffmpegDevice());
            AVBufferRef* ref = av_hwframe_ctx_alloc(device_->ffmpegDevice());
            if (!ref) throw Error("Out of memory");
            auto* frames = reinterpret_cast<AVHWFramesContext*>(ref->data);
            frames->format = AV_PIX_FMT_D3D11;
            frames->sw_format = plan.pixelFormat;
            frames->width = size.width;
            frames->height = size.height;
            frames->initial_pool_size = 0;  // textures are created on demand and then reused
            static_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            const int err = av_hwframe_ctx_init(ref);
            codec_->hw_frames_ctx = ref;
            checkAv(err, "GPU frame pool");
        } else {
            codec_->pix_fmt = plan.pixelFormat;
            pool_ = std::make_unique<SoftwarePool>();
            pool_->size = checkAv(av_image_get_buffer_size(plan.pixelFormat, size.width, size.height, 64), "Frame size");
            pool_->pool = av_buffer_pool_init(size_t(pool_->size), nullptr);
        }

        AVDictionary* options = nullptr;
        for (const auto& [key, value] : plan.options) av_dict_set(&options, key.c_str(), value.c_str(), 0);
        const int err = avcodec_open2(codec_, codec, &options);
        std::string unknown;
        const AVDictionaryEntry* e = nullptr;
        while ((e = av_dict_iterate(options, e))) unknown += std::string(unknown.empty() ? "" : ", ") + e->key;
        av_dict_free(&options);
        checkAv(err, (plan.encoder + " could not be opened").c_str());
        // A silently ignored option would make a quality preset meaningless.
        if (!unknown.empty()) throw Error(plan.encoder + " does not know the option(s) " + unknown);
    } catch (...) {
        av_packet_free(&packet_);
        avcodec_free_context(&codec_);
        throw;
    }
}

VideoEncoder::~VideoEncoder() {
    av_packet_free(&packet_);
    avcodec_free_context(&codec_);
}

FramePtr VideoEncoder::allocateFrame() {
    FramePtr frame(av_frame_alloc());
    if (!frame) throw Error("Out of memory");
    if (plan_.gpuInput) {
        checkAv(av_hwframe_get_buffer(codec_->hw_frames_ctx, frame.get(), 0), "GPU frame");
    } else {
        frame->format = codec_->pix_fmt;
        frame->width = codec_->width;
        frame->height = codec_->height;
        frame->buf[0] = av_buffer_pool_get(pool_->pool);
        if (!frame->buf[0]) throw Error("Out of memory");
        checkAv(av_image_fill_arrays(frame->data, frame->linesize, frame->buf[0]->data, codec_->pix_fmt, codec_->width, codec_->height, 64),
                "Frame layout");
        frame->extended_data = frame->data;
    }
    frame->color_primaries = codec_->color_primaries;
    frame->color_trc = codec_->color_trc;
    frame->colorspace = codec_->colorspace;
    frame->color_range = codec_->color_range;
    frame->chroma_location = codec_->chroma_sample_location;
    frame->sample_aspect_ratio = {1, 1};
    return frame;
}

void VideoEncoder::encode(const AVFrame* frame, const PacketSink& sink) {
    const auto drain = [&] {
        while (true) {
            const int err = avcodec_receive_packet(codec_, packet_);
            if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) return;
            checkAv(err, "Video encoder");
            if (!packet_->duration) packet_->duration = 1;
            sink(packet_);
            av_packet_unref(packet_);
        }
    };
    int err = avcodec_send_frame(codec_, frame);
    for (int attempt = 0; err == AVERROR(EAGAIN) && attempt < 2000; ++attempt) {
        drain();
        err = avcodec_send_frame(codec_, frame);
        if (err == AVERROR(EAGAIN)) Sleep(1);
    }
    if (err != AVERROR_EOF) checkAv(err, "Video encoder");
    drain();
}

std::vector<EncoderInfo> probeEncoders() {
    auto list = knownEncoders();
    const int previousLevel = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    for (auto& e : list) {
        try {
            std::shared_ptr<GraphicsDevice> device;
            switch (e.backend) {
                case EncoderBackend::Nvenc: device = GraphicsDevice::createForVendor(kVendorNvidia); break;
                case EncoderBackend::Amf: device = GraphicsDevice::createForVendor(kVendorAmd); break;
                case EncoderBackend::Qsv: device = GraphicsDevice::createForVendor(kVendorIntel); break;
                default: break;
            }
            if (e.backend != EncoderBackend::Software && !device) throw Error("No matching graphics adapter");
            const auto chroma = e.codec == VideoCodec::Ffv1 ? ChromaMode::Rgb : ChromaMode::Yuv420;
            const auto plan = makePlan(e.codec, e.backend, Quality::High, chroma, 60);
            VideoEncoder encoder(plan, {1280, 720}, 60, device);
            int packets = 0;
            const auto count = [&](AVPacket*) { ++packets; };
            for (int i = 0; i < 6; ++i) {
                auto frame = encoder.allocateFrame();
                frame->pts = i;
                if (!plan.gpuInput) std::memset(frame->buf[0]->data, 64 + i, frame->buf[0]->size);
                encoder.encode(frame.get(), count);
            }
            encoder.encode(nullptr, count);
            if (packets < 6) throw Error("The encoder produced no output");
            e.available = true;
        } catch (const std::exception& ex) {
            e.detail = ex.what();
        }
        logInfo("Encoder {}: {}", e.name, e.available ? "available" : e.detail);
    }
    av_log_set_level(previousLevel);
    return list;
}

}  // namespace pc

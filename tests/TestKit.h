#pragma once
// Minimal test harness plus decoding helpers shared by the unit and the live recording tests.
#include "Common.h"
#include "Types.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace test {

struct Case { const char* name; void (*fn)(); };
inline std::vector<Case>& cases() { static std::vector<Case> c; return c; }
inline int& failures() { static int f = 0; return f; }
struct Register { Register(const char* n, void (*f)()) { cases().push_back({n, f}); } };

#define TEST(name) \
    static void test_##name(); \
    static test::Register reg_##name(#name, test_##name); \
    static void test_##name()
#define CHECK(expr) \
    do { if (!(expr)) { ++test::failures(); printf("    %s:%d  CHECK(%s)\n", __FILE__, __LINE__, #expr); } } while (0)
#define CHECK_NEAR(a, b, tolerance) \
    do { const double va = double(a), vb = double(b); if (!(std::abs(va - vb) <= double(tolerance))) { ++test::failures(); \
        printf("    %s:%d  %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, va, vb, double(tolerance)); } } while (0)

// Runs the cases whose name contains `filter`. Returns the process exit code.
inline int runAll(const std::string& filter) {
    int failed = 0, ran = 0;
    for (const auto& c : cases()) {
        if (!filter.empty() && std::string(c.name).find(filter) == std::string::npos) continue;
        ++ran;
        const int before = failures();
        const auto start = pc::nowTicks();
        try {
            c.fn();
        } catch (const std::exception& e) {
            ++failures();
            printf("    exception: %s\n", e.what());
        }
        const bool ok = failures() == before;
        failed += !ok;
        printf("%s  %s (%.0f ms)\n", ok ? "ok    " : "FAILED", c.name, double(pc::nowTicks() - start) / pc::kTicksPerMs);
        fflush(stdout);
    }
    printf("%d of %d tests passed\n", ran - failed, ran);
    return failed || !ran ? 1 : 0;
}

struct DecodedAudio {
    int stream = 0;
    int rate = 0;
    double start = 0;            // seconds of the first sample
    std::vector<float> left, right;
};

// Decodes the whole file. `onVideo` receives every picture with its time in seconds.
inline std::vector<DecodedAudio> decodeFile(const std::filesystem::path& file, const std::function<void(const AVFrame*, double)>& onVideo,
                                            bool wantAudio = false) {
    AVFormatContext* in = nullptr;
    pc::checkAv(avformat_open_input(&in, pc::pathUtf8(file).c_str(), nullptr, nullptr), "open");
    pc::checkAv(avformat_find_stream_info(in, nullptr), "stream info");
    std::vector<AVCodecContext*> dec(in->nb_streams);
    std::vector<DecodedAudio> audio;
    std::vector<int> audioIndex(in->nb_streams, -1);
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        const auto* par = in->streams[i]->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_AUDIO && !wantAudio) continue;
        if (par->codec_type == AVMEDIA_TYPE_VIDEO && !onVideo) continue;
        const AVCodec* codec = par->codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("libdav1d") : avcodec_find_decoder(par->codec_id);
        dec[i] = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(dec[i], par);
        dec[i]->pkt_timebase = in->streams[i]->time_base;
        dec[i]->thread_count = 0;
        pc::checkAv(avcodec_open2(dec[i], codec, nullptr), "decoder");
        if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
            audioIndex[i] = int(audio.size());
            audio.push_back({int(i), par->sample_rate, -1});
        }
    }
    AVPacket* p = av_packet_alloc();
    AVFrame* f = av_frame_alloc();
    const auto drain = [&](unsigned i) {
        while (avcodec_receive_frame(dec[i], f) >= 0) {
            const double t = double(f->best_effort_timestamp) * av_q2d(in->streams[i]->time_base);
            if (audioIndex[i] < 0) {
                onVideo(f, t);
            } else {
                auto& a = audio[size_t(audioIndex[i])];
                if (a.start < 0) a.start = t;
                const bool planar = av_sample_fmt_is_planar(AVSampleFormat(f->format));
                const auto packed = av_get_packed_sample_fmt(AVSampleFormat(f->format));
                for (int n = 0; n < f->nb_samples; ++n)
                    for (int c = 0; c < 2; ++c) {
                        const int at = planar ? n : n * 2 + c;
                        const uint8_t* d = f->data[planar ? c : 0];
                        float v = 0;
                        if (packed == AV_SAMPLE_FMT_FLT) v = reinterpret_cast<const float*>(d)[at];
                        else if (packed == AV_SAMPLE_FMT_S16) v = reinterpret_cast<const int16_t*>(d)[at] / 32768.0f;
                        else if (packed == AV_SAMPLE_FMT_S32) v = float(reinterpret_cast<const int32_t*>(d)[at] / 2147483648.0);
                        (c ? a.right : a.left).push_back(v);
                    }
            }
            av_frame_unref(f);
        }
    };
    while (av_read_frame(in, p) >= 0) {
        const auto i = unsigned(p->stream_index);
        if (dec[i]) {
            avcodec_send_packet(dec[i], p);
            drain(i);
        }
        av_packet_unref(p);
    }
    for (unsigned i = 0; i < in->nb_streams; ++i)
        if (dec[i]) {
            avcodec_send_packet(dec[i], nullptr);
            drain(i);
            avcodec_free_context(&dec[i]);
        }
    av_frame_free(&f);
    av_packet_free(&p);
    avformat_close_input(&in);
    return audio;
}

// Converts a decoded picture to tightly packed BGRA. RGB pictures are copied bit for bit.
inline std::vector<uint8_t> toBgra(const AVFrame* f) {
    std::vector<uint8_t> out(size_t(f->width) * f->height * 4, 255);
    if (f->format == AV_PIX_FMT_GBRP) {
        for (int y = 0; y < f->height; ++y)
            for (int x = 0; x < f->width; ++x) {
                uint8_t* d = &out[(size_t(y) * f->width + x) * 4];
                d[0] = f->data[1][y * f->linesize[1] + x];
                d[1] = f->data[0][y * f->linesize[0] + x];
                d[2] = f->data[2][y * f->linesize[2] + x];
            }
        return out;
    }
    if (f->format == AV_PIX_FMT_BGR0 || f->format == AV_PIX_FMT_BGRA) {
        for (int y = 0; y < f->height; ++y)
            for (int x = 0; x < f->width; ++x) std::copy_n(f->data[0] + y * f->linesize[0] + x * 4, 3, &out[(size_t(y) * f->width + x) * 4]);
        return out;
    }
    SwsContext* s = sws_getContext(f->width, f->height, AVPixelFormat(f->format), f->width, f->height, AV_PIX_FMT_BGRA,
                                   SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr, nullptr, nullptr);
    const int* c = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(s, c, f->color_range == AVCOL_RANGE_JPEG, c, 1, 0, 1 << 16, 1 << 16);
    uint8_t* d[] = {out.data()};
    const int stride[] = {f->width * 4};
    sws_scale(s, f->data, f->linesize, 0, f->height, d, stride);
    sws_freeContext(s);
    return out;
}

}  // namespace test

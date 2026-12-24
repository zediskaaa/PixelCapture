#include "TestKit.h"
#include "../src/camera/CameraPicture.h"

#include "AudioEngine.h"
#include "AudioTimeline.h"
#include "NoiseReducer.h"
#include "CapturePipeline.h"
#include "Compositor.h"
#include "EncoderPlan.h"
#include "MediaTools.h"
#include "Muxer.h"
#include "SessionClock.h"
#include "SystemStats.h"
#include "VideoEncoder.h"
#include "Webcam.h"
// Its Quality would hide the one of PixelCapture.
#define Quality DirectShowQuality
#include <strmif.h>
#undef Quality

#include <algorithm>
#include <fstream>
#include <map>
#include <random>

extern "C" {
#include <libavutil/opt.h>
}

using namespace pc;
namespace fs = std::filesystem;

namespace {

fs::path tempDir() {
    static const fs::path dir = [] {
        auto d = fs::temp_directory_path() / std::format(L"pixelcapture-tests-{}", GetCurrentProcessId());
        fs::create_directories(d);
        return d;
    }();
    return dir;
}

std::shared_ptr<GraphicsDevice> gpu() {
    static const auto d = GraphicsDevice::create();
    return d;
}

struct Image {
    Size size;
    std::vector<uint32_t> px;
    uint32_t& at(int x, int y) { return px[size_t(y) * size.width + x]; }
    uint32_t at(int x, int y) const { return px[size_t(y) * size.width + x]; }
};

Image noise(int w, int h, unsigned seed = 1) {
    Image i{{w, h}, std::vector<uint32_t>(size_t(w) * h)};
    std::mt19937 r(seed);
    for (auto& p : i.px) p = r() | 0xFF000000u;
    return i;
}

ComPtr<ID3D11ShaderResourceView> upload(const void* data, Size s, DXGI_FORMAT format, int bytes) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(s.width);
    d.Height = UINT(s.height);
    d.MipLevels = d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{data, UINT(s.width * bytes), 0};
    ComPtr<ID3D11Texture2D> t;
    ComPtr<ID3D11ShaderResourceView> v;
    checkHr(gpu()->device()->CreateTexture2D(&d, &init, &t), "texture");
    checkHr(gpu()->device()->CreateShaderResourceView(t.Get(), nullptr, &v), "view");
    return v;
}
ComPtr<ID3D11ShaderResourceView> upload(const Image& i) { return upload(i.px.data(), i.size, DXGI_FORMAT_B8G8R8A8_UNORM, 4); }

Image canvasOf(Compositor& c) {
    const auto bytes = c.snapshot();
    Image i{c.outputSize(), std::vector<uint32_t>(bytes.size() / 4)};
    memcpy(i.px.data(), bytes.data(), bytes.size());
    return i;
}

SourceView view(ID3D11ShaderResourceView* t, Size s) {
    SourceView v;
    v.texture = t;
    v.size = s;
    v.crop = {0, 0, s.width, s.height};
    return v;
}

FramePtr readback(Compositor& c, AVPixelFormat format) {
    FramePtr f(av_frame_alloc());
    f->format = format;
    f->width = c.outputSize().width;
    f->height = c.outputSize().height;
    av_frame_get_buffer(f.get(), 0);
    c.beginReadback(format, 7);
    CHECK(c.finishReadback(f.get()) == 7);
    return f;
}

bool sameRgb(const std::vector<uint8_t>& bgra, const Image& i) {
    if (bgra.size() != i.px.size() * 4) return false;
    for (size_t n = 0; n < i.px.size(); ++n)
        if (memcmp(&bgra[n * 4], &i.px[n], 3) != 0) return false;
    return true;
}

// Encodes `count` distinct noise pictures the way a recording does; returns the pictures.
std::vector<Image> recordNoise(const fs::path& file, const EncoderPlan& plan, Size size, int fps, int count, std::shared_ptr<GraphicsDevice> device) {
    std::vector<Image> images;
    VideoEncoder encoder(plan, size, fps, device);
    Muxer muxer(file, {});
    muxer.addStream(encoder.context(), "");
    muxer.start();
    Compositor c(gpu(), size);
    const auto sink = [&](AVPacket* p) { muxer.write(p, 0, 1, fps); };
    for (int i = 0; i < count; ++i) {
        images.push_back(noise(size.width, size.height, unsigned(i + 1)));
        const auto t = upload(images.back());
        c.drawSource(view(t.Get(), size));
        auto f = encoder.allocateFrame();
        if (plan.gpuInput) {
            c.convertToNv12(reinterpret_cast<ID3D11Texture2D*>(f->data[0]), unsigned(reinterpret_cast<uintptr_t>(f->data[1])));
        } else {
            c.beginReadback(plan.pixelFormat, i);
            c.finishReadback(f.get());
        }
        f->pts = i;
        encoder.encode(f.get(), sink);
    }
    encoder.encode(nullptr, sink);
    CHECK(muxer.finish());
    return images;
}

}  // namespace

// ---------------------------------------------------------------- timing

TEST(clock_pauses_do_not_advance_media_time) {
    SessionClock c;
    CHECK(c.excluded(5));
    c.start(1000);
    CHECK(c.mediaTime(1500) == 500);
    c.pause(2000);
    CHECK(c.paused() && c.excluded(2500));
    CHECK(c.mediaTime(9000) == 1000);
    c.resume(5000);
    CHECK(!c.paused());
    CHECK(c.mediaTime(5500) == 1500);
    CHECK(c.mediaTime(1500) == 500);  // times before the pause keep their mapping
    c.pause(6000);
    c.resume(7000);
    CHECK(c.mediaTime(7000) == 2000);
    CHECK(c.wallTime(500) == 1500);
    CHECK(c.wallTime(1500) == 5500);
    CHECK(c.wallTime(2100) == 7100);
}

TEST(clock_ignores_repeated_pause_and_resume) {
    SessionClock c;
    c.start(0);
    c.resume(10);
    c.pause(100);
    c.pause(200);
    c.resume(300);
    c.resume(400);
    CHECK(c.mediaTime(500) == 300);
}

TEST(precise_timer_hits_240_fps_grid) {
    PreciseTimer t;
    const Ticks period = kTicksPerSecond / 240, start = nowTicks();
    std::vector<double> late;
    for (int i = 1; i <= 120; ++i) {
        t.waitUntil(start + i * period);
        late.push_back(double(nowTicks() - (start + i * period)) / kTicksPerMs);
    }
    std::sort(late.begin(), late.end());
    CHECK(late.front() >= 0);
    CHECK(late[60] < 1.5);
}

// ---------------------------------------------------------------- audio

TEST(timeline_fills_gaps_and_keeps_positions) {
    AudioTimeline t(1000);
    std::vector<float> ones(100 * 2, 1.0f), out(400 * 2);
    t.write(50, ones.data(), 100);   // silence for 0..50
    t.padTo(200);                    // device went quiet
    t.write(250, ones.data(), 100);  // sound again at 250
    CHECK(t.writeIndex() == 350);
    t.read(out.data(), 400);
    const auto level = [&](int i) { return out[size_t(i) * 2]; };
    CHECK(level(49) == 0 && level(50) == 1 && level(149) == 1 && level(150) == 0);
    CHECK(level(249) == 0 && level(250) == 1 && level(349) == 1 && level(350) == 0);
    CHECK(t.readIndex() == 400);
}

TEST(timeline_ignores_jitter_but_reports_drift) {
    AudioTimeline t(48000);
    std::vector<float> block(480 * 2, 0.5f), out(480 * 2);
    int64_t index = 0;
    for (int i = 0; i < 400; ++i) {
        t.write(index + i / 2, block.data(), 480);  // device slowly falls behind the clock
        index += 480;
        t.read(out.data(), 480);
        CHECK(out[0] == 0.5f && out[959] == 0.5f);  // never cut or padded
    }
    CHECK(t.drift() > 100 && t.drift() < 200);
}

TEST(timeline_drops_overlap_and_stays_bounded) {
    AudioTimeline t(1000, 1.0);
    std::vector<float> a(300 * 2, 1.0f), out(100 * 2);
    t.padTo(100);
    t.write(50, a.data(), 100);  // half of it is late
    CHECK(t.writeIndex() == 150);
    for (int i = 0; i < 20; ++i) t.write(150 + i * 300, a.data(), 300);
    CHECK(t.writeIndex() - t.readIndex() <= 1000);
    CHECK(t.droppedFrames() > 0);
}

TEST(soft_limiter_is_transparent_then_bounded) {
    CHECK(softLimit(0.5f) == 0.5f && softLimit(-0.9f) == -0.9f);
    CHECK(softLimit(2.0f) <= 1.0f && softLimit(-5.0f) >= -1.0f);
    CHECK(softLimit(0.95f) < 0.95f && softLimit(0.95f) > 0.9f);
}

TEST(noise_reducer_delay_and_effect) {
    const auto db = [](double x) { return 20 * std::log10(x); };
    for (const int rate : {48000, 44100, 96000}) {
        // From a quiet headset to a boosted laptop microphone; the filter has to find the level itself.
        for (const float level : {0.002f, 0.02f}) {
            NoiseReducer reducer(rate);
            std::mt19937 random(3);
            std::normal_distribution<float> hiss(0, level);
            std::vector<float> in(size_t(rate) * 5 * 2), out;
            const int burst = rate * 4;
            for (int i = 0; i < rate * 5; ++i) {
                float s = hiss(random);
                if (i < rate / 5) s = 0;  // devices start with digital silence
                if (i >= burst && i < burst + rate / 2) s += 0.4f * std::sin(6.2831853f * 700 * float(i - burst) / float(rate));
                in[size_t(i) * 2] = in[size_t(i) * 2 + 1] = s;
            }
            for (int i = 0; i + 441 <= rate * 5; i += 441) reducer.process(&in[size_t(i) * 2], 441, out);
            const auto rms = [&](const std::vector<float>& v, int from, int n) {
                double sum = 0;
                for (int i = from; i < from + n; ++i) sum += double(v[size_t(i) * 2]) * v[size_t(i) * 2];
                return std::sqrt(sum / n);
            };
            // The burst has to come out delayFrames() later, within a millisecond or two, and at its old level.
            int onset = 0;
            for (size_t i = size_t(burst - rate / 10); i < out.size() / 2; ++i)
                if (std::abs(out[i * 2]) > 0.2f) { onset = int(i); break; }
            CHECK_NEAR(onset - burst, reducer.delayFrames(), rate / 400);
            const double early = db(rms(out, rate, rate / 2) / rms(in, rate, rate / 2));
            const double late = db(rms(out, rate * 3, rate / 2) / rms(in, rate * 3, rate / 2));
            const double tone = db(rms(out, burst + rate / 5, rate / 5) / (0.4 / std::sqrt(2.0)));
            printf("    %d Hz, noise at %.0f dB: %.1f dB after one second, %.1f dB later, tone %+.2f dB\n", rate, db(level), early, late, tone);
            CHECK(early < -15 && late < -15);
            CHECK(std::abs(tone) < 0.5);
        }
    }
}

TEST(noise_reducer_keeps_channels_apart) {
    NoiseReducer reducer(48000);
    std::mt19937 random(5);
    std::normal_distribution<float> hiss(0, 0.001f);
    std::vector<float> in(48000 * 3 * 2), out;
    for (int i = 0; i < 48000 * 3; ++i) {
        in[size_t(i) * 2] = hiss(random) + (i > 48000 * 2 ? 0.3f * std::sin(6.2831853f * 440 * float(i) / 48000) : 0.0f);
        in[size_t(i) * 2 + 1] = hiss(random);
    }
    reducer.process(in.data(), 48000 * 3, out);
    CHECK(out.size() / 2 == 48000 * 3 / size_t(reducer.delayFrames() / 3) * size_t(reducer.delayFrames() / 3));
    float left = 0, right = 0;
    for (size_t i = 48000 * 5 / 2; i < 48000 * 29 / 10; ++i) left = std::max(left, std::abs(out[i * 2])), right = std::max(right, std::abs(out[i * 2 + 1]));
    CHECK(left > 0.27f && right < 0.01f);
}

// ---------------------------------------------------------------- configuration

TEST(presets_map_to_real_and_ordered_quantisers) {
    for (const auto& e : knownEncoders()) {
        if (e.codec == VideoCodec::Ffv1) continue;
        int previous = 1000;
        for (auto q : {Quality::Standard, Quality::High, Quality::Ultra, Quality::VisuallyLossless}) {
            const auto p = makePlan(e.codec, e.backend, q, ChromaMode::Yuv420, 60);
            CHECK(p.encoder == e.name);
            CHECK(p.qp < previous && p.qp > 0);
            previous = p.qp;
            const auto qp = std::to_string(p.qp);
            CHECK(std::any_of(p.options.begin(), p.options.end(), [&](auto& o) { return o.second == qp; }));
        }
    }
}

TEST(every_encoder_option_exists_in_ffmpeg) {
    // Catches misspelt options even for hardware this computer does not have.
    for (const auto& e : knownEncoders()) {
        const AVCodec* codec = avcodec_find_encoder_by_name(e.name.c_str());
        CHECK(codec != nullptr);
        if (!codec) continue;
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        for (auto q : {Quality::High, Quality::TrueLossless})
            for (auto chroma : {ChromaMode::Yuv420, ChromaMode::Yuv444}) {
                if (e.codec != VideoCodec::Ffv1 && !supportsChroma(e.backend, e.codec, chroma)) continue;
                const auto p = makePlan(e.codec, e.backend, q, chroma, 60);
                if (p.encoder != e.name) continue;
                for (const auto& [key, value] : p.options) {
                    int err = av_opt_set(ctx->priv_data, key.c_str(), value.c_str(), 0);
                    if (err == AVERROR_OPTION_NOT_FOUND) err = av_opt_set(ctx, key.c_str(), value.c_str(), 0);
                    if (err < 0) printf("    %s: %s=%s: %s\n", e.name.c_str(), key.c_str(), value.c_str(), avErrorText(err).c_str());
                    CHECK(err >= 0);
                }
            }
        avcodec_free_context(&ctx);
    }
}

TEST(lossless_always_uses_an_rgb_encoder) {
    for (auto codec : {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Av1, VideoCodec::Ffv1}) {
        const auto p = makePlan(codec, EncoderBackend::Amf, Quality::TrueLossless, ChromaMode::Yuv420, 60);
        CHECK(p.lossless && p.chroma == ChromaMode::Rgb && p.backend == EncoderBackend::Software);
    }
}

TEST(encoder_selection_falls_back_in_order) {
    auto list = knownEncoders();
    for (auto& e : list) e.available = e.backend == EncoderBackend::Amf || e.backend == EncoderBackend::Software;
    RecordingConfig c;
    auto plans = candidatePlans(c, list);
    CHECK(plans.size() == 2 && plans[0].encoder == "h264_amf" && plans[1].encoder == "libx264");
    c.chroma = ChromaMode::Yuv444;  // no hardware 4:4:4 on AMD
    plans = candidatePlans(c, list);
    CHECK(plans.size() == 1 && plans[0].encoder == "libx264");
    c.chroma = ChromaMode::Yuv420;
    c.backend = EncoderBackend::Nvenc;  // explicit choice never switches silently
    CHECK(candidatePlans(c, list).empty());
}

TEST(output_size_rules) {
    RecordingConfig c;
    CHECK((resolveOutputSize({1367, 767}, c) == Size{1366, 766}));
    c.chroma = ChromaMode::Yuv444;
    CHECK((resolveOutputSize({1367, 767}, c) == Size{1367, 767}));
    c.chroma = ChromaMode::Yuv420;
    c.outputSize = {1280, 720};
    CHECK((resolveOutputSize({1920, 1200}, c) == Size{1152, 720}));
    CHECK((resolveOutputSize({1080, 1920}, c) == Size{720, 1280}));  // portrait display
    c.exactOutputSize = true;
    CHECK((resolveOutputSize({1080, 1920}, c) == Size{1280, 720}));
    CHECK((fitRect({1080, 1920}, {1280, 720}, true) == Rect{437, 0, 405, 720}));
    CHECK((fitRect({100, 50}, {1280, 720}, false) == Rect{590, 335, 100, 50}));
}

TEST(region_is_clamped_to_the_display) {
    RecordingConfig c;
    c.target.kind = SourceKind::Region;
    c.target.region = {1800, 1000, 400, 400};
    CHECK((captureCrop(c, {1920, 1080}) == Rect{1800, 1000, 120, 80}));
}

TEST(container_rules_match_ffmpeg) {
    CHECK(containerProblem(Container::Mkv, VideoCodec::Ffv1, Quality::High, AudioCodec::Flac).empty());
    CHECK(!containerProblem(Container::Mp4, VideoCodec::Ffv1, Quality::High, AudioCodec::Aac).empty());
    CHECK(!containerProblem(Container::Mov, VideoCodec::Av1, Quality::High, AudioCodec::Aac).empty());
    CHECK(containerProblem(Container::Mp4, VideoCodec::Av1, Quality::High, AudioCodec::Pcm).empty());
}

// ---------------------------------------------------------------- compositor

TEST(native_capture_is_pixel_exact) {
    const auto img = noise(641, 363);
    const auto t = upload(img);
    Compositor same(gpu(), img.size);
    same.drawSource(view(t.Get(), img.size));
    CHECK(canvasOf(same).px == img.px);
    // An odd source loses its last row and column; nothing is resampled.
    Compositor even(gpu(), {640, 362});
    even.drawSource(view(t.Get(), img.size));
    const auto out = canvasOf(even);
    bool equal = true;
    for (int y = 0; y < 362; ++y)
        for (int x = 0; x < 640; ++x) equal &= out.at(x, y) == img.at(x, y);
    CHECK(equal);
}

TEST(region_crop_is_pixel_exact) {
    const auto img = noise(320, 200);
    const auto t = upload(img);
    Compositor c(gpu(), {100, 60});
    auto v = view(t.Get(), img.size);
    v.crop = {33, 47, 100, 60};
    c.drawSource(v);
    const auto out = canvasOf(c);
    bool equal = true;
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 100; ++x) equal &= out.at(x, y) == img.at(x + 33, y + 47);
    CHECK(equal);
}

TEST(rotated_displays_come_out_upright) {
    const auto upright = noise(90, 50);
    for (int rotation = 0; rotation < 4; ++rotation) {
        const bool swap = rotation & 1;
        Image raw{{swap ? 50 : 90, swap ? 90 : 50}, std::vector<uint32_t>(90 * 50)};
        const int rw = raw.size.width, rh = raw.size.height;
        // Desktop Duplication delivers the panel's own orientation; this is Microsoft's documented mapping.
        for (int y = 0; y < rh; ++y)
            for (int x = 0; x < rw; ++x) {
                int dx = x, dy = y;
                if (rotation == 1) { dx = rh - 1 - y; dy = x; }
                if (rotation == 2) { dx = rw - 1 - x; dy = rh - 1 - y; }
                if (rotation == 3) { dx = y; dy = rw - 1 - x; }
                raw.at(x, y) = upright.at(dx, dy);
            }
        const auto t = upload(raw);
        Compositor c(gpu(), upright.size);
        auto v = view(t.Get(), upright.size);
        v.rotation = rotation;
        c.drawSource(v);
        CHECK(canvasOf(c).px == upright.px);
    }
}

TEST(scaling_keeps_colours_and_letterboxes) {
    Image flat{{400, 300}, std::vector<uint32_t>(400 * 300, 0xFF3C78B4u)};
    const auto t = upload(flat);
    Compositor c(gpu(), {640, 360});
    c.drawSource(view(t.Get(), flat.size));
    CHECK((c.contentRect() == Rect{80, 0, 480, 360}));
    const auto out = canvasOf(c);
    CHECK((out.at(40, 100) & 0xFFFFFF) == 0);
    for (int ch = 0; ch < 3; ++ch) CHECK_NEAR((out.at(320, 180) >> (ch * 8)) & 0xFF, (0x3C78B4u >> (ch * 8)) & 0xFF, 1);
}

TEST(doubling_the_size_keeps_edges_sharp) {
    Image noise{{321, 181}, std::vector<uint32_t>(321 * 181)};
    uint32_t v = 1;
    for (auto& p : noise.px) p = 0xFF000000u | ((v = v * 1664525u + 1013904223u) >> 8);
    const auto t = upload(noise);
    Compositor c(gpu(), {642, 362});
    c.drawSource(view(t.Get(), noise.size));
    const auto out = canvasOf(c);
    int wrong = 0;
    for (int y = 0; y < 362; ++y)
        for (int x = 0; x < 642; ++x) wrong += (out.at(x, y) & 0xFFFFFF) != (noise.px[size_t(y / 2) * 321 + x / 2] & 0xFFFFFF);
    CHECK(wrong == 0);
}

TEST(downscaling_averages_instead_of_aliasing) {
    Image stripes{{512, 512}, std::vector<uint32_t>(512 * 512)};
    for (int y = 0; y < 512; ++y)
        for (int x = 0; x < 512; ++x) stripes.at(x, y) = (x & 1) ? 0xFFFFFFFFu : 0xFF000000u;
    const auto t = upload(stripes);
    Compositor c(gpu(), {170, 170});
    c.drawSource(view(t.Get(), stripes.size));
    const auto out = canvasOf(c);
    int low = 255, high = 0;
    for (int x = 10; x < 160; ++x) {
        const int v = out.at(x, 80) & 0xFF;
        low = std::min(low, v);
        high = std::max(high, v);
    }
    CHECK(low > 100 && high < 155);
}

TEST(yuv_conversion_matches_bt709) {
    const auto img = noise(64, 48);
    const auto t = upload(img);
    Compositor c(gpu(), img.size);
    c.drawSource(view(t.Get(), img.size));
    const auto rgb = [&](int x, int y, int ch) { return double((img.at(std::clamp(x, 0, 63), std::clamp(y, 0, 47)) >> (ch * 8)) & 0xFF); };
    const auto luma = [](double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; };
    const auto f444 = readback(c, AV_PIX_FMT_YUV444P);
    const auto i420 = readback(c, AV_PIX_FMT_YUV420P);
    const auto nv12 = readback(c, AV_PIX_FMT_NV12);
    double worst = 0;
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x) {
            const double b = rgb(x, y, 0), g = rgb(x, y, 1), r = rgb(x, y, 2), l = luma(r, g, b);
            const double expected[] = {16 + 219 * l / 255, 128 + 224 * (b - l) / 1.8556 / 255, 128 + 224 * (r - l) / 1.5748 / 255};
            for (int p = 0; p < 3; ++p) worst = std::max(worst, std::abs(f444->data[p][y * f444->linesize[p] + x] - expected[p]));
            worst = std::max(worst, std::abs(i420->data[0][y * i420->linesize[0] + x] - expected[0]));
            worst = std::max(worst, std::abs(nv12->data[0][y * nv12->linesize[0] + x] - expected[0]));
        }
    for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 32; ++x) {
            double c3[3];
            for (int ch = 0; ch < 3; ++ch) {
                double sum = 0;
                for (int dy = 0; dy < 2; ++dy) sum += 2 * rgb(2 * x, 2 * y + dy, ch) + rgb(2 * x - 1, 2 * y + dy, ch) + rgb(2 * x + 1, 2 * y + dy, ch);
                c3[ch] = sum / 8;
            }
            const double l = luma(c3[2], c3[1], c3[0]);
            const double u = 128 + 224 * (c3[0] - l) / 1.8556 / 255, v = 128 + 224 * (c3[2] - l) / 1.5748 / 255;
            worst = std::max({worst, std::abs(i420->data[1][y * i420->linesize[1] + x] - u), std::abs(i420->data[2][y * i420->linesize[2] + x] - v),
                              std::abs(nv12->data[1][y * nv12->linesize[1] + x * 2] - u), std::abs(nv12->data[1][y * nv12->linesize[1] + x * 2 + 1] - v)});
        }
    printf("    largest deviation %.3f of 255\n", worst);
    CHECK(worst < 0.51);  // rounding only
}

TEST(hdr_input_maps_sdr_white_to_white) {
    // scRGB floats: 203 nits is SDR white on this imaginary display, 1000 nits is a highlight.
    const float white = 203.0f / 80.0f;
    const auto half = [](float v) { uint32_t b; memcpy(&b, &v, 4); return v == 0 ? uint16_t(0) : uint16_t((((b >> 23) - 112) << 10) | ((b >> 13) & 0x3FF)); };
    std::vector<uint16_t> px;
    for (const float v : {0.0f, white, white * 0.2140411f, 12.5f}) px.insert(px.end(), {half(v), half(v), half(v), half(1.0f)});
    const auto t = upload(px.data(), {4, 1}, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    Compositor c(gpu(), {4, 1});
    auto v = view(t.Get(), {4, 1});
    v.hdr = true;
    v.sdrWhiteNits = 203;
    c.drawSource(v);
    const auto out = canvasOf(c);
    CHECK((out.px[0] & 0xFF) == 0 && (out.px[1] & 0xFF) == 255 && (out.px[3] & 0xFF) == 255);
    CHECK_NEAR(out.px[2] & 0xFF, 127.5, 1.5);  // linear 0.214 is sRGB 0.5
}

TEST(cursor_shapes_are_drawn_correctly) {
    Image bg{{32, 32}, std::vector<uint32_t>(32 * 32, 0xFF204060u)};
    const auto t = upload(bg);
    Compositor c(gpu(), bg.size);
    CursorState cursor;
    cursor.visible = true;
    cursor.x = 8;
    cursor.y = 8;
    // Monochrome: black, white, transparent and inverted pixels.
    uint8_t mono[4 * 16] = {};
    DXGI_OUTDUPL_POINTER_SHAPE_INFO info{DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME, 8, 16, 4, {}};
    mono[0] = 0b00110000;      // AND
    mono[8 * 4] = 0b01010000;  // XOR
    for (int y = 1; y < 8; ++y) mono[y * 4] = 0xFF;
    convertPointerShape(info, mono, cursor.image);
    c.drawSource(view(t.Get(), bg.size));
    c.drawCursor(cursor, {0, 0, 32, 32});
    auto out = canvasOf(c);
    CHECK((out.at(8, 8) & 0xFFFFFF) == 0x000000 && (out.at(9, 8) & 0xFFFFFF) == 0xFFFFFF);
    CHECK((out.at(10, 8) & 0xFFFFFF) == 0x204060 && (out.at(11, 8) & 0xFFFFFF) == (0x204060 ^ 0xFFFFFF));
    CHECK((out.at(8, 9) & 0xFFFFFF) == 0x204060);
    // Colour with alpha, partly outside the picture.
    const uint32_t colour[2] = {0xFFFF0000u, 0x80FFFFFFu};
    info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR, 2, 1, 8, {}};
    convertPointerShape(info, reinterpret_cast<const uint8_t*>(colour), cursor.image);
    cursor.x = 30;
    cursor.y = 31;
    c.drawSource(view(t.Get(), bg.size));
    c.drawCursor(cursor, {0, 0, 32, 32});
    out = canvasOf(c);
    CHECK((out.at(30, 31) & 0xFFFFFF) == 0xFF0000);
    CHECK_NEAR(out.at(31, 31) & 0xFF, 0x60 + (255 - 0x60) * 128 / 255, 1);
}

TEST(webcam_overlay_is_drawn_at_its_place) {
    Image bg{{640, 360}, std::vector<uint32_t>(640 * 360, 0xFF102030u)};
    Image camera{{64, 36}, std::vector<uint32_t>(64 * 36, 0xFF3080F0u)};
    const auto t = upload(bg), w = upload(camera);
    Compositor c(gpu(), bg.size);
    WebcamConfig config;
    config.size = 0.25f;  // 160 x 90
    config.x = 1;
    config.y = 0;
    c.drawSource(view(t.Get(), bg.size));
    c.drawWebcam(w.Get(), camera.size, config);
    const auto out = canvasOf(c);
    CHECK((out.at(560, 45) & 0xFFFFFF) == 0x3080F0 && (out.at(481, 45) & 0xFFFFFF) == 0x3080F0 && (out.at(560, 88) & 0xFFFFFF) == 0x3080F0);
    CHECK((out.at(478, 45) & 0xFFFFFF) == 0x102030 && (out.at(560, 91) & 0xFFFFFF) == 0x102030);
    CHECK((out.at(639, 0) & 0xFFFFFF) == 0x102030);  // rounded corner
}

TEST(webcam_overlay_keeps_edges_sharp_when_it_shrinks) {
    // A camera picture shown at a third of its size: one edge must not spread over several pixels.
    Image camera{{1920, 1080}, std::vector<uint32_t>(1920 * 1080)};
    for (int y = 0; y < 1080; ++y)
        for (int x = 0; x < 1920; ++x) camera.px[size_t(y) * 1920 + x] = x < 960 ? 0xFF202020u : 0xFFE0E0E0u;
    Image bg{{1920, 1080}, std::vector<uint32_t>(1920 * 1080, 0xFF000000u)};
    const auto t = upload(bg), w = upload(camera);
    Compositor c(gpu(), bg.size);
    WebcamConfig config;
    config.size = 0.31f;
    config.x = config.y = 0;
    c.drawSource(view(t.Get(), bg.size));
    c.drawWebcam(w.Get(), camera.size, config);
    const auto out = canvasOf(c);
    int between = 0;
    for (int x = 100; x < 500; ++x) between += (out.at(x, 100) & 0xFF) > 0x30 && (out.at(x, 100) & 0xFF) < 0xD0;
    CHECK(between <= 2);
    CHECK_NEAR(out.at(150, 100) & 0xFF, 0x20, 1);
    CHECK_NEAR(out.at(450, 100) & 0xFF, 0xE0, 1);
}

TEST(webcam_mode_is_the_clearest_fluent_one) {
    const std::vector<WebcamMode> modes{{{640, 480}, 30}, {{1920, 1080}, 30, true}, {{1920, 1080}, 5}, {{1280, 720}, 30}, {{1920, 1080}, 25}, {{1920, 1080}, 30}, {{3840, 2160}, 30}};
    CHECK(bestWebcamMode(modes) == 5);
    CHECK(bestWebcamMode({{{1280, 720}, 10}, {{640, 480}, 30}}) == 1);
    CHECK(bestWebcamMode({}) == -1);
}

namespace {
// A camera that only remembers its exposure.
struct FakeExposure : IAMCameraControl {
    long value = -7, flags = CameraControl_Flags_Auto;
    int sets = 0;
    STDMETHODIMP QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetRange(long, long* low, long* high, long* step, long* usual, long* caps) override {
        *low = -11, *high = -2, *step = 1, *usual = -7, *caps = CameraControl_Flags_Auto | CameraControl_Flags_Manual;
        return S_OK;
    }
    STDMETHODIMP Set(long, long v, long f) override { value = v, flags = f, ++sets; return S_OK; }
    STDMETHODIMP Get(long, long* v, long* f) override { *v = value, *f = flags; return S_OK; }
};
}  // namespace

TEST(webcam_automatic_exposure_is_restarted_once) {
    FakeExposure camera;
    ExposureWaker waker{ComPtr<IAMCameraControl>(&camera)};
    CHECK(!waker.ready(1000));
    CHECK(camera.flags == CameraControl_Flags_Manual);
    CHECK(!waker.ready(1000 + ExposureWaker::kManualMs));
    CHECK(camera.flags == CameraControl_Flags_Auto && camera.value == -7);
    CHECK(waker.ready(1000 + ExposureWaker::kManualMs + ExposureWaker::kSettleMs));
    CHECK(waker.ready(99999));
    CHECK(camera.sets == 2);
}

TEST(webcam_exposure_is_restored_when_closed_early_and_left_alone_when_manual) {
    FakeExposure camera;
    {
        ExposureWaker waker{ComPtr<IAMCameraControl>(&camera)};
        CHECK(!waker.ready(0));
    }
    CHECK(camera.flags == CameraControl_Flags_Auto && camera.value == -7);
    FakeExposure manual;
    manual.flags = CameraControl_Flags_Manual;
    ExposureWaker waker{ComPtr<IAMCameraControl>(&manual)};
    CHECK(waker.ready(0));
    CHECK(manual.sets == 0);
    CHECK(ExposureWaker{nullptr}.ready(0));  // a camera without this control
}

TEST(webcam_colours_follow_the_range_of_the_camera) {
    const Size size{64, 32};
    const auto colour = [&](int y, int u, int v, bool full, bool bt709) {
        std::vector<uint8_t> luma(64 * 32, uint8_t(y)), chroma(64 * 16);
        for (size_t i = 0; i < chroma.size(); i += 2) {
            chroma[i] = uint8_t(u);
            chroma[i + 1] = uint8_t(v);
        }
        const auto a = upload(luma.data(), size, DXGI_FORMAT_R8_UNORM, 1), b = upload(chroma.data(), {32, 16}, DXGI_FORMAT_R8G8_UNORM, 2);
        WebcamFilter filter(gpu());
        Compositor c(gpu(), size);
        c.drawSource(view(filter.convert(a.Get(), b.Get(), size, full, bt709), size));
        return canvasOf(c).at(20, 10) & 0xFFFFFF;
    };
    CHECK(colour(5, 128, 128, true, false) == 0x050505);  // dark detail stays
    CHECK(colour(255, 128, 128, true, false) == 0xFFFFFF);
    CHECK(colour(16, 128, 128, false, false) == 0x000000);
    CHECK(colour(235, 128, 128, false, false) == 0xFFFFFF);
    const auto alike = [](uint32_t a, uint32_t b) {
        for (int s = 0; s < 24; s += 8)
            if (std::abs(int(a >> s & 255) - int(b >> s & 255)) > 2) return false;
        return true;
    };
    CHECK(alike(colour(76, 85, 255, true, false), 0xFF0000));   // pure red as JPEG stores it
    CHECK(alike(colour(63, 102, 240, false, true), 0xFF0000));  // and as HD video does
}

TEST(webcam_filter_keeps_faint_detail_in_motion) {
    // Skin and hair: detail of only a few levels that moves by a pixel with every picture.
    const Size size{320, 180};
    uint32_t seed = 7;
    const auto picture = [&](int shift) {
        Image i{size, std::vector<uint32_t>(size_t(size.width) * size.height)};
        for (int y = 0; y < size.height; ++y)
            for (int x = 0; x < size.width; ++x) {
                seed = seed * 1664525 + 1013904223;
                const double skin = 140 + 4 * std::sin((x + shift) * 0.7) * std::sin(y * 0.5);
                i.px[size_t(y) * size.width + x] = 0xFF000000u | uint32_t(int(skin + 0.5 + int(seed >> 16) % 3 - 1) * 0x010101);
            }
        return i;
    };
    const auto contrast = [&](const Image& i, int shift) {  // of the pattern itself, without the grain
        double sum = 0, norm = 0;
        for (int y = 40; y < 140; ++y)
            for (int x = 40; x < 280; ++x) {
                const double p = std::sin((x + shift) * 0.7) * std::sin(y * 0.5);
                sum += p * (i.at(x, y) & 0xFF);
                norm += p * p;
            }
        return sum / norm;
    };
    WebcamFilter filter(gpu());
    GrainMeter meter;
    Image out;
    float grain = 0;
    for (int n = 0; n < 12; ++n) {
        const auto in = picture(n);
        std::vector<uint8_t> luma(in.px.size());
        for (size_t k = 0; k < luma.size(); ++k) luma[k] = uint8_t(in.px[k]);
        grain = meter.add(luma.data(), size);
        const auto t = upload(in);
        Compositor c(gpu(), size);
        c.drawSource(view(filter.apply(t.Get(), size, 0.5f, 0, 0.8f), size));
        out = canvasOf(c);
    }
    printf("    faint moving detail %.1f of 4 levels\n", contrast(out, 11));
    CHECK(contrast(out, 11) >= 4);
}

TEST(webcam_grain_is_measured_despite_movement) {
    const Size size{640, 360};
    std::vector<uint8_t> luma(size_t(size.width) * size.height);
    GrainMeter meter;
    uint32_t seed = 3;
    float grain = 0;
    for (int n = 0; n < 40; ++n) {
        for (int y = 0; y < size.height; ++y)
            for (int x = 0; x < size.width; ++x) {
                int sum = 0;  // four dice of -2..2: standard deviation 2.83
                for (int k = 0; k < 4; ++k) {
                    seed = seed * 1664525 + 1013904223;
                    sum += int(seed >> 16) % 5 - 2;
                }
                const int base = x < 300 ? 60 + ((x + n * 9) / 20 % 2) * 120 : 120;  // the left half moves
                luma[size_t(y) * size.width + x] = uint8_t(base + sum);
            }
        grain = meter.add(luma.data(), size);
    }
    printf("    measured %.2f, real 2.83\n", grain);
    CHECK_NEAR(grain, 2.83, 0.3);
}

TEST(webcam_filter_removes_grain_and_sharpens) {
    // A soft edge under random grain, twelve pictures of it, then the edge moves.
    const Size size{320, 180};
    uint32_t seed = 1;
    const auto picture = [&](int edge, int grain) {
        Image i{size, std::vector<uint32_t>(size_t(size.width) * size.height)};
        for (int y = 0; y < size.height; ++y)
            for (int x = 0; x < size.width; ++x) {
                const double soft = std::clamp((x - edge) / 8.0 + 0.5, 0.0, 1.0);
                seed = seed * 1664525 + 1013904223;
                const int v = std::clamp(int(80 + 90 * soft) + (grain ? int(seed >> 16) % (2 * grain + 1) - grain : 0), 0, 255);
                i.px[size_t(y) * size.width + x] = 0xFF000000u | uint32_t(v * 0x010101);
            }
        return i;
    };
    const auto read = [&](ID3D11ShaderResourceView* v) {
        Compositor c(gpu(), size);
        c.drawSource(view(v, size));
        return canvasOf(c);
    };
    const auto grainOf = [](const Image& i) {
        double sum = 0, squares = 0;
        int n = 0;
        for (int y = 20; y < 160; ++y)
            for (int x = 20; x < 100; ++x, ++n) {
                const double v = i.at(x, y) & 0xFF;
                sum += v;
                squares += v * v;
            }
        return std::sqrt(std::max(squares / n - sum / n * sum / n, 0.0));
    };
    const auto steepest = [](const Image& i, int from, int to) {
        int best = 0;
        for (int x = from; x < to; ++x) best = std::max(best, int(i.at(x + 1, 90) & 0xFF) - int(i.at(x, 90) & 0xFF));
        return best;
    };
    WebcamFilter filter(gpu());
    Image in, out;
    for (int n = 0; n < 12; ++n) {
        in = picture(160, 5);
        const auto t = upload(in);
        out = read(filter.apply(t.Get(), size, 0.5f, 0, 3.2f));
    }
    printf("    grain %.2f -> %.2f\n", grainOf(in), grainOf(out));
    CHECK(grainOf(out) < grainOf(in) * 0.7);

    // Without grain: the edge is steeper, flat areas and their brightness stay.
    for (int n = 0; n < 2; ++n) {
        in = picture(200, 0);
        const auto t = upload(in);
        out = read(filter.apply(t.Get(), size, 0.5f, 0, 1));
    }
    printf("    edge %d -> %d per pixel\n", steepest(in, 185, 215), steepest(out, 185, 215));
    CHECK(steepest(out, 185, 215) > steepest(in, 185, 215));
    CHECK_NEAR(out.at(40, 90) & 0xFF, 80, 1);
    CHECK_NEAR(out.at(300, 90) & 0xFF, 170, 1);
    CHECK_NEAR(out.at(170, 90) & 0xFF, 80, 1);  // nothing is left behind where the edge was

    const auto t = upload(in);
    CHECK((read(filter.apply(t.Get(), size, 0, 0.5f, 1)).at(40, 90) & 0xFF) > 95);
    CHECK(filter.apply(t.Get(), size, 0, 0, 1) == t.Get());
}

// ---------------------------------------------------------------- encoding and files

TEST(lossless_modes_are_bit_exact) {
    for (auto codec : {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Ffv1}) {
        const auto plan = makePlan(codec, EncoderBackend::Software, Quality::TrueLossless, ChromaMode::Rgb, 60);
        const auto file = tempDir() / std::format(L"lossless-{}.mkv", int(codec));
        const auto images = recordNoise(file, plan, {322, 182}, 60, 8, gpu());
        size_t n = 0;
        bool equal = true;
        test::decodeFile(file, [&](const AVFrame* f, double) {
            equal &= n < images.size() && sameRgb(test::toBgra(f), images[n]);
            ++n;
        });
        printf("    %s: %zu pictures, %s\n", plan.encoder.c_str(), n, equal ? "identical" : "DIFFERENT");
        CHECK(n == images.size() && equal);
    }
}

TEST(remux_keeps_packets_and_restores_exact_timing) {
    for (const int fps : {60, 144}) {
        const auto source = tempDir() / std::format(L"remux-{}.mkv", fps);
        recordNoise(source, makePlan(VideoCodec::H264, EncoderBackend::Software, Quality::Standard, ChromaMode::Yuv420, fps), {320, 180}, fps, 50, gpu());
        for (const wchar_t* ext : {L".mp4", L".mov"}) {
            auto target = source;
            target.replace_extension(ext);
            remux(source, target);
            const auto check = verifyRecording(target);
            CHECK(check.ok);
            CHECK_NEAR(check.info.fps, fps, 0.001);
            CHECK_NEAR(check.info.duration, 50.0 / fps, 0.001);
            int n = 0;
            double worst = 0;
            test::decodeFile(target, [&](const AVFrame*, double t) { worst = std::max(worst, std::abs(t - double(n++) / fps)); });
            CHECK(n == 50);
            CHECK(worst < 1e-4);
        }
    }
}

TEST(interrupted_recording_is_recovered) {
    const auto dir = tempDir() / L"recovery";
    fs::create_directories(dir);
    const auto full = dir / L"full.mkv", cut = dir / L"cut.mkv";
    recordNoise(full, makePlan(VideoCodec::H264, EncoderBackend::Software, Quality::Standard, ChromaMode::Yuv420, 30), {320, 180}, 30, 150, gpu());
    fs::copy_file(full, cut);
    fs::resize_file(cut, fs::file_size(full) * 7 / 10);  // power loss after 70 % of the data
    std::ofstream(dir / L"dead.journal", std::ios::binary) << "4294967290\n1\n" << pathUtf8(cut) << "\n";
    std::ofstream(dir / L"gone.journal", std::ios::binary) << "4294967290\n0\n" << pathUtf8(dir / L"missing.mkv") << "\n";
    const auto live = writeJournal(dir, full, Container::Mkv);
    const auto entries = findInterrupted(dir);
    CHECK(!fs::exists(dir / L"gone.journal"));
    // The journal of this very process: only skipped when it is a PixelCapture executable.
    const auto it = std::find_if(entries.begin(), entries.end(), [&](auto& e) { return e.recording == cut; });
    CHECK(it != entries.end());
    if (it == entries.end()) return;
    const auto repaired = recoverRecording(*it);
    CHECK(repaired.extension() == L".mp4");
    int n = 0;
    test::decodeFile(repaired, [&](const AVFrame*, double) { ++n; });
    printf("    recovered %d of 150 pictures from 70 %% of the file\n", n);
    CHECK(n > 85);
    CHECK(!fs::exists(cut) && !fs::exists(dir / L"dead.journal") && fs::exists(live));
}

TEST(files_are_never_overwritten) {
    const auto file = tempDir() / L"take.mkv";
    CHECK(uniquePath(file) == file);
    std::ofstream(file) << "x";
    CHECK(uniquePath(file) == tempDir() / L"take (2).mkv");
    std::ofstream(tempDir() / L"take (2).mkv") << "x";
    CHECK(uniquePath(file) == tempDir() / L"take (3).mkv");
    const auto name = timestampedName(L"a:b/c?. ");
    CHECK(name.starts_with(L"a_b_c_ 20"));
}

TEST(damaged_files_fail_verification) {
    const auto file = tempDir() / L"garbage.mkv";
    std::ofstream(file, std::ios::binary) << std::string(100000, 'x');
    CHECK(!verifyRecording(file).ok);
    CHECK(!verifyRecording(tempDir() / L"does-not-exist.mkv").ok);
}

TEST(muxer_reports_unwritable_target) {
    bool threw = false;
    try {
        VideoEncoder e(makePlan(VideoCodec::H264, EncoderBackend::Software, Quality::Standard, ChromaMode::Yuv420, 30), {320, 180}, 30, nullptr);
        Muxer m(tempDir() / L"no-such-folder" / L"x.mkv", {});
        m.addStream(e.context(), "");
        m.start();
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(png_and_thumbnail) {
    const auto img = noise(200, 100);
    Picture p{{200, 100}, std::vector<uint8_t>(img.px.size() * 4)};
    memcpy(p.bgra.data(), img.px.data(), p.bgra.size());
    writePng(tempDir() / L"shot.png", p);
    CHECK(fs::file_size(tempDir() / L"shot.png") > 50000);
    const auto file = tempDir() / L"thumb.mkv";
    recordNoise(file, makePlan(VideoCodec::Hevc, EncoderBackend::Software, Quality::Standard, ChromaMode::Yuv420, 30), {320, 180}, 30, 20, gpu());
    const auto t = extractThumbnail(file, 160);
    CHECK((t.size == Size{160, 90}));
}

TEST(system_statistics_are_measured) {
    SystemStats s;
    const Ticks until = nowTicks() + 300 * kTicksPerMs;
    volatile double x = 1;
    while (nowTicks() < until) x = std::sqrt(x + 1);
    const auto sample = s.sample();
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    CHECK_NEAR(sample.cpuPercent, 100.0 / info.dwNumberOfProcessors, 60.0 / info.dwNumberOfProcessors);
    CHECK(sample.privateBytes > (1u << 20));
    CHECK(freeDiskSpace(tempDir() / L"not" / L"yet" / L"there") > 0);
}

// ---------------------------------------------------------------- virtual camera

TEST(camera_scaling_keeps_brightness_and_edges) {
    // Two halves of 40 and 200: every size has to keep the edge in the middle and the levels exact.
    constexpr int w = 192, h = 108;
    std::vector<uint8_t> in(size_t(w) * h * 2);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) in[size_t(y * w + x) * 2] = x < w / 2 ? 40 : 200, in[size_t(y * w + x) * 2 + 1] = uint8_t(255 - y);
    for (const auto& [tw, th] : std::vector<std::pair<int, int>>{{192, 108}, {128, 72}, {96, 54}, {64, 36}, {300, 200}}) {
        const int stride = tw * 2 + 6;
        std::vector<uint8_t> out(size_t(stride) * th, 7);
        camera::resample(in.data(), w, h, out.data(), tw, th, stride, 2);
        for (int y = 0; y < th; ++y) {
            const uint8_t* row = out.data() + size_t(y) * stride;
            CHECK(row[0] == 40 && row[(tw / 2 - 2) * 2] == 40 && row[(tw / 2 + 2) * 2] == 200 && row[(tw - 1) * 2] == 200);
            CHECK_NEAR(row[1], 255 - ((y + 0.5) * h / th - 0.5), 1);
            CHECK(row[tw * 2] == 7);  // nothing written beyond the row
        }
    }
}

TEST(camera_matrix_conversion_matches_reference_colours) {
    // Pure red, green, blue and white in limited range, BT.709 and BT.601.
    const int from[][3] = {{63, 102, 240}, {173, 42, 26}, {32, 240, 118}, {235, 128, 128}};
    const int to[][3] = {{81, 90, 240}, {145, 54, 34}, {41, 240, 110}, {235, 128, 128}};
    for (int i = 0; i < 4; ++i) {
        std::vector<uint8_t> luma(16, uint8_t(from[i][0])), chroma;
        for (int k = 0; k < 4; ++k) chroma.push_back(uint8_t(from[i][1])), chroma.push_back(uint8_t(from[i][2]));
        camera::convertToBt601(luma.data(), chroma.data(), 4, 4);
        CHECK_NEAR(luma[5], to[i][0], 1);
        CHECK_NEAR(chroma[2], to[i][1], 1);
        CHECK_NEAR(chroma[3], to[i][2], 1);
    }
}

int main(int argc, char** argv) {
    ComScope com;
    av_log_set_level(AV_LOG_ERROR);
    const int code = test::runAll(argc > 1 ? argv[1] : "");
    std::error_code ec;
    fs::remove_all(tempDir(), ec);
    return code;
}

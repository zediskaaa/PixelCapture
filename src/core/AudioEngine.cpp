#include "AudioEngine.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
}

namespace pc {
namespace {
// Audio is encoded this far behind real time, which leaves devices time to deliver their packets.
constexpr Ticks kLatency = 250 * kTicksPerMs;
}  // namespace

float softLimit(float x) {
    constexpr float knee = 0.9f;
    const float a = std::abs(x);
    return a <= knee ? x : std::copysign(knee + (1 - knee) * std::tanh((a - knee) / (1 - knee)), x);
}

AudioEngine::AudioEngine(const AudioConfig& config, const SessionClock& clock, Muxer& muxer, AudioSource::Notify onProblem)
    : config_(config), clock_(clock), muxer_(muxer), notify_(std::move(onProblem)) {
    std::vector<std::string> names;
    if (config.system.enabled) names.push_back("System audio");
    if (config.microphone.enabled) names.push_back("Microphone");
    if (names.empty()) return;
    std::vector<size_t> all;
    for (size_t i = 0; i < names.size(); ++i) all.push_back(i);
    if (config.layout != TrackLayout::Separate || names.size() == 1) addTrack(all, names.size() == 1 ? names[0] : "Mixed audio");
    if (config.layout != TrackLayout::Mixed && names.size() > 1)
        for (size_t i = 0; i < names.size(); ++i) addTrack({i}, names[i]);
    blocks_.resize(names.size());
    frame_ = av_frame_alloc();
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

AudioEngine::~AudioEngine() {
    if (thread_.joinable()) stop(position_ * kTicksPerSecond / config_.sampleRate);
    sources_.clear();
    for (auto& t : tracks_) avcodec_free_context(&t.encoder);
    av_frame_free(&frame_);
    if (wake_) CloseHandle(wake_);
}

void AudioEngine::addTrack(std::vector<size_t> sources, const std::string& title) {
    const AVCodecID id = config_.codec == AudioCodec::Aac    ? AV_CODEC_ID_AAC
                         : config_.codec == AudioCodec::Flac ? AV_CODEC_ID_FLAC
                                                             : AV_CODEC_ID_PCM_S24LE;
    const AVCodec* codec = avcodec_find_encoder(id);
    if (!codec) throw Error("The audio encoder is not part of this build");
    Track t;
    t.sources = std::move(sources);
    t.encoder = avcodec_alloc_context3(codec);
    auto* c = t.encoder;
    c->sample_rate = config_.sampleRate;
    c->time_base = {1, config_.sampleRate};
    av_channel_layout_default(&c->ch_layout, 2);
    c->sample_fmt = id == AV_CODEC_ID_AAC ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S32;
    if (id == AV_CODEC_ID_AAC) c->bit_rate = int64_t(config_.bitrateKbps) * 1000;
    else c->bits_per_raw_sample = 24;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    const int err = avcodec_open2(c, codec, nullptr);
    if (err < 0) {
        avcodec_free_context(&t.encoder);
        checkAv(err, "Audio encoder");
    }
    if (c->frame_size > 0) blockSize_ = c->frame_size;
    t.stream = muxer_.addStream(c, title);
    tracks_.push_back(std::move(t));
}

void AudioEngine::start() {
    if (tracks_.empty()) return;
    if (config_.system.enabled)
        sources_.push_back(std::make_unique<AudioSource>(AudioKind::System, config_.system, config_.sampleRate, false, &clock_, notify_));
    if (config_.microphone.enabled)
        sources_.push_back(std::make_unique<AudioSource>(AudioKind::Microphone, config_.microphone, config_.sampleRate,
                                                         config_.noiseReduction, &clock_, notify_));
    thread_ = std::thread([this] { run(); });
}

void AudioEngine::stop(Ticks finalMedia) {
    if (!thread_.joinable()) return;
    finalIndex_ = std::max<int64_t>(finalMedia * config_.sampleRate / kTicksPerSecond, 0);
    SetEvent(wake_);
    thread_.join();
    sources_.clear();
}

AudioSource* AudioEngine::source(AudioKind kind) const {
    for (const auto& s : sources_)
        if (s->kind() == kind) return s.get();
    return nullptr;
}

void AudioEngine::run() {
    nameThread(L"PixelCapture audio mixer");
    MmcssScope priority(L"Audio");
    Ticks deadline = 0;
    try {
        while (true) {
            WaitForSingleObject(wake_, 15);
            const int64_t final = finalIndex_;
            int64_t target = (clock_.mediaTime(nowTicks()) - kLatency) * config_.sampleRate / kTicksPerSecond;
            if (final >= 0) {
                // Give the devices a moment to hand over the last packets, then close the gap.
                if (!deadline) deadline = nowTicks() + kLatency;
                const bool complete = std::all_of(sources_.begin(), sources_.end(), [&](auto& s) { return s->timeline().writeIndex() >= final; });
                if (complete || nowTicks() >= deadline) target = final;
                target = std::min(target, final);
            }
            if (target > position_)
                for (auto& s : sources_) s->timeline().padTo(target);
            while (target - position_ >= blockSize_) encodeBlock(blockSize_);
            if (final >= 0 && target == final) {
                if (target > position_) encodeBlock(int(target - position_));
                for (auto& t : tracks_) send(t, nullptr);
                return;
            }
        }
    } catch (const std::exception& e) {
        logError("Audio encoding: {}", e.what());
        if (notify_) notify_(std::string("Audio encoding failed: ") + e.what());
    }
}

void AudioEngine::encodeBlock(int frames) {
    for (size_t i = 0; i < sources_.size(); ++i) {
        blocks_[i].resize(size_t(frames) * 2);
        sources_[i]->timeline().read(blocks_[i].data(), frames);
    }
    for (auto& t : tracks_) {
        const std::vector<float>* samples = &blocks_[t.sources[0]];
        if (t.sources.size() > 1) {
            mix_.assign(size_t(frames) * 2, 0.0f);
            for (const size_t s : t.sources)
                for (size_t i = 0; i < mix_.size(); ++i) mix_[i] += blocks_[s][i];
            samples = &mix_;
        }
        av_frame_unref(frame_);
        frame_->nb_samples = frames;
        frame_->format = t.encoder->sample_fmt;
        frame_->sample_rate = config_.sampleRate;
        frame_->pts = t.pts;
        t.pts += frames;
        av_channel_layout_copy(&frame_->ch_layout, &t.encoder->ch_layout);
        checkAv(av_frame_get_buffer(frame_, 0), "Audio buffer");
        if (t.encoder->sample_fmt == AV_SAMPLE_FMT_FLTP) {
            for (int c = 0; c < 2; ++c) {
                auto* out = reinterpret_cast<float*>(frame_->data[c]);
                for (int i = 0; i < frames; ++i) out[i] = softLimit((*samples)[size_t(i) * 2 + c]);
            }
        } else {
            auto* out = reinterpret_cast<int32_t*>(frame_->data[0]);
            for (int i = 0; i < frames * 2; ++i) out[i] = int32_t(std::lround(softLimit((*samples)[i]) * 8388607.0f)) * 256;
        }
        send(t, frame_);
    }
    position_ += frames;
}

void AudioEngine::send(Track& t, const AVFrame* frame) {
    checkAv(avcodec_send_frame(t.encoder, frame), "Audio encoder");
    AVPacket* p = av_packet_alloc();
    while (avcodec_receive_packet(t.encoder, p) >= 0) muxer_.write(p, t.stream, 1, config_.sampleRate);
    av_packet_free(&p);
}

}  // namespace pc

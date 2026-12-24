#include "Muxer.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

namespace pc {

Muxer::Muxer(std::filesystem::path path, ErrorHandler onError) : path_(std::move(path)), onError_(std::move(onError)) {
    checkAv(avformat_alloc_output_context2(&format_, nullptr, "matroska", pathUtf8(path_).c_str()), "Matroska writer");
}

Muxer::~Muxer() {
    if (thread_.joinable()) finish();
    for (auto* p : queue_) av_packet_free(&p);
    if (format_) {
        avio_closep(&format_->pb);
        avformat_free_context(format_);
    }
}

int Muxer::addStream(const AVCodecContext* encoder, const std::string& title) {
    AVStream* s = avformat_new_stream(format_, nullptr);
    if (!s) throw Error("Out of memory");
    checkAv(avcodec_parameters_from_context(s->codecpar, encoder), "Stream parameters");
    s->time_base = encoder->time_base;
    s->avg_frame_rate = encoder->framerate;
    s->r_frame_rate = encoder->framerate;
    s->disposition = AV_DISPOSITION_DEFAULT;
    for (unsigned i = 0; i + 1 < format_->nb_streams; ++i)
        if (format_->streams[i]->codecpar->codec_type == s->codecpar->codec_type) s->disposition = 0;
    if (!title.empty()) av_dict_set(&s->metadata, "title", title.c_str(), 0);
    return s->index;
}

void Muxer::start() {
    checkAv(avio_open(&format_->pb, pathUtf8(path_).c_str(), AVIO_FLAG_WRITE), "The recording file could not be created");
    AVDictionary* options = nullptr;
    av_dict_set(&options, "cluster_time_limit", "1000", 0);
    // Reserves room so the seek index lands at the front when it fits.
    av_dict_set(&options, "reserve_index_space", "65536", 0);
    format_->flags |= AVFMT_FLAG_FLUSH_PACKETS;
    const int err = avformat_write_header(format_, &options);
    av_dict_free(&options);
    checkAv(err, "The recording file could not be started");
    started_ = true;
    thread_ = std::thread([this] { run(); });
}

void Muxer::write(AVPacket* source, int stream, int num, int den) {
    AVPacket* p = av_packet_alloc();
    av_packet_move_ref(p, source);
    p->stream_index = stream;
    av_packet_rescale_ts(p, AVRational{num, den}, format_->streams[stream]->time_base);
    std::unique_lock lock(mutex_);
    space_.wait(lock, [this] { return queued_ < kMaxQueuedBytes || failed_ || finishing_; });
    if (failed_) {
        av_packet_free(&p);
        return;
    }
    queued_ += size_t(p->size);
    if (stream == 0) videoBytes_ += uint64_t(p->size);
    queue_.push_back(p);
    wake_.notify_one();
}

void Muxer::fail(const std::string& message) {
    if (failed_.exchange(true)) return;
    logError("Muxer: {}", message);
    if (onError_) onError_(message);
}

void Muxer::run() {
    nameThread(L"PixelCapture disk writer");
    while (true) {
        AVPacket* p = nullptr;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return !queue_.empty() || finishing_; });
            if (queue_.empty()) return;
            p = queue_.front();
            queue_.pop_front();
        }
        const auto size = size_t(p->size);
        if (!failed_) {
            const int err = av_interleaved_write_frame(format_, p);
            if (err < 0 || (format_->pb && format_->pb->error < 0))
                fail("Writing to disk failed: " + avErrorText(err < 0 ? err : format_->pb->error));
            bytes_ = uint64_t(avio_tell(format_->pb));
        }
        av_packet_free(&p);
        {
            std::lock_guard lock(mutex_);
            queued_ -= size;
        }
        space_.notify_all();
    }
}

bool Muxer::finish() {
    if (!started_) return false;
    {
        std::lock_guard lock(mutex_);
        finishing_ = true;
    }
    wake_.notify_all();
    space_.notify_all();
    if (thread_.joinable()) thread_.join();
    started_ = false;
    const int err = av_write_trailer(format_);
    if (err < 0) fail("The recording file could not be completed: " + avErrorText(err));
    const auto size = avio_size(format_->pb);
    if (size > 0) bytes_ = uint64_t(size);
    const int closeErr = avio_closep(&format_->pb);
    if (closeErr < 0) fail("Closing the recording file failed: " + avErrorText(closeErr));
    return !failed_;
}

}  // namespace pc

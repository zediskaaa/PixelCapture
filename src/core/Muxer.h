#pragma once

#include "Types.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

struct AVCodecContext;
struct AVFormatContext;
struct AVPacket;

namespace pc {

// Writes encoded packets to a Matroska file on its own thread. Clusters reach the disk every
// second, so everything up to the last one survives a crash.
class Muxer {
public:
    using ErrorHandler = std::function<void(const std::string&)>;

    Muxer(std::filesystem::path path, ErrorHandler onError);
    ~Muxer();

    // Streams must be added before start().
    int addStream(const AVCodecContext* encoder, const std::string& title);
    void start();

    // Takes ownership of the packet's data. Blocks while the disk is too far behind, which makes
    // the video pipeline drop (and count) frames instead of buffering without limit.
    void write(AVPacket* packet, int stream, int timeBaseNum, int timeBaseDen);
    // Writes everything queued plus the index. Returns false when the file could not be completed.
    bool finish();

    uint64_t bytesWritten() const { return bytes_; }
    uint64_t videoBytes() const { return videoBytes_; }
    size_t queuedBytes() const { return queued_; }
    bool failed() const { return failed_; }
    const std::filesystem::path& path() const { return path_; }

    static constexpr size_t kMaxQueuedBytes = 48u << 20;

private:
    void run();
    void fail(const std::string& message);

    std::filesystem::path path_;
    ErrorHandler onError_;
    AVFormatContext* format_ = nullptr;
    std::mutex mutex_;
    std::condition_variable wake_, space_;
    std::deque<AVPacket*> queue_;
    std::atomic<size_t> queued_ = 0;
    std::atomic<uint64_t> bytes_ = 0;
    std::atomic<uint64_t> videoBytes_ = 0;
    std::atomic<bool> failed_ = false;
    bool finishing_ = false;
    bool started_ = false;
    std::thread thread_;
};

}  // namespace pc

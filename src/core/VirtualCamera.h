#pragma once

#include "Common.h"
#include "Types.h"

#include <atomic>
#include <filesystem>
#include <string>

struct AVFrame;

namespace pc {

namespace camera { struct Header; }

// Hands pictures to the camera component that browsers and other programs load. While one of these
// exists, "PixelCapture Virtual Camera" shows what the capture pipeline draws.
class CameraFeed {
public:
    CameraFeed();
    ~CameraFeed();
    CameraFeed(const CameraFeed&) = delete;
    CameraFeed& operator=(const CameraFeed&) = delete;

    static Size size();
    // Whether a program is taking pictures right now.
    bool inUse() const;
    // Pictures per second worth delivering: what the program asked for, or just a few without one.
    int wantedFps() const;

    // The rest is for the capture thread.
    // Tells the readers that the feed is alive although the picture may not change.
    void beat();
    // Lets `frame` (NV12) point into shared memory; publish() makes the picture visible.
    void prepare(AVFrame& frame);
    void publish();
    uint64_t published() const { return published_; }

private:
    HANDLE mapping_ = nullptr;
    camera::Header* header_ = nullptr;
    unsigned slot_ = 0;
    std::atomic<uint64_t> published_ = 0;
};

// Registers the camera with Windows, for the current user or, with administrator rights, for
// everybody. `directory` holds the 64-bit and the 32-bit component.
void installCamera(const std::filesystem::path& directory);
void removeCamera();
// Whether both components in `directory` are the registered ones.
bool cameraInstalled(const std::filesystem::path& directory);
std::filesystem::path cameraDirectory();  // next to the running program

}  // namespace pc

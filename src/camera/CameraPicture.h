#pragma once

// Turns the shared picture into the size and pixel layout a program asked for.

#include "CameraShare.h"

#include <windows.h>

#include <vector>

namespace pc::camera {

enum class Layout { Nv12, Yuy2, I420, Rgb24 };

struct Format {
    Layout layout = Layout::Nv12;
    int width = kWidth;
    int height = kHeight;
    bool topDown = false;  // RGB only
    bool operator==(const Format&) const = default;
};

size_t imageBytes(const Format& f);

// Reduces or enlarges `channels` interleaved 8-bit channels by averaging the covered area.
void resample(const uint8_t* source, int sourceWidth, int sourceHeight, uint8_t* target, int targetWidth, int targetHeight, int targetStride, int channels);

// Changes NV12 from the colour matrix of HD video to the one programs assume for smaller pictures.
void convertToBt601(uint8_t* luma, uint8_t* chroma, int width, int height);

class PictureReader {
public:
    ~PictureReader();
    PictureReader() = default;
    PictureReader(const PictureReader&) = delete;
    PictureReader& operator=(const PictureReader&) = delete;

    // Writes imageBytes(format) bytes. Shows a notice while PixelCapture sends nothing.
    void read(const Format& format, bool fast, uint8_t* target);

private:
    bool connect();
    void disconnect();
    bool fetch();                      // newest shared picture -> shared_
    void drawNotice(const Format& f);  // -> planes_

    HANDLE mapping_ = nullptr;
    Header* header_ = nullptr;
    uint64_t nextAttempt_ = 0;
    uint32_t pictures_ = 0;
    bool haveShared_ = false;
    std::vector<uint8_t> shared_;  // NV12 at the shared size
    std::vector<uint8_t> planes_;  // NV12 at the requested size
    Format prepared_;              // what planes_ holds
    bool preparedNotice_ = false;
    bool preparedValid_ = false;
};

}  // namespace pc::camera

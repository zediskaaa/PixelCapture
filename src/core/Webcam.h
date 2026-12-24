#pragma once

#include "GraphicsDevice.h"

#include <atomic>
#include <mutex>
#include <thread>

struct IMFSourceReader;

namespace pc {

struct WebcamInfo {
    std::wstring id;
    std::wstring name;
};

std::vector<WebcamInfo> listWebcams();

// Reads a camera on its own thread and keeps only the newest picture.
class Webcam {
public:
    Webcam(std::shared_ptr<GraphicsDevice> device, std::wstring id);
    ~Webcam();

    // Uploads the newest picture. Returns true when it changed. Capture thread only.
    bool update();
    ID3D11ShaderResourceView* texture() const { return view_.Get(); }
    Size size() const { return textureSize_; }
    // Non-empty once the camera failed.
    std::string error() const;
    uint64_t framesReceived() const { return frames_; }

private:
    void run(std::wstring id);
    void readLoop(IMFSourceReader* reader, Size size, long defaultStride);

    std::shared_ptr<GraphicsDevice> device_;
    std::atomic<bool> stop_ = false;
    std::atomic<uint64_t> frames_ = 0;
    mutable std::mutex mutex_;
    std::vector<uint8_t> pixels_;
    Size pixelsSize_;
    bool fresh_ = false;
    std::string error_;
    ComPtr<IMFSourceReader> reader_;
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11ShaderResourceView> view_;
    Size textureSize_;
    std::thread thread_;
};

}  // namespace pc

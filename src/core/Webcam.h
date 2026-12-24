#pragma once

#include "CaptureSource.h"
#include "WebcamFilter.h"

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

struct WebcamMode {
    Size size;
    double fps = 0;
    bool interframe = false;  // H.264 and the like, which cameras compress hard
};
// Index of the mode with the clearest picture: up to 1080p, fluent, little compressed. -1 if empty.
int bestWebcamMode(const std::vector<WebcamMode>& modes);

// Reads a camera on its own thread and keeps only the newest picture.
class Webcam {
public:
    Webcam(std::shared_ptr<GraphicsDevice> device, std::wstring id);
    ~Webcam();

    // See WebcamFilter. Capture thread only.
    void setLook(float clarity, float brightness) { clarity_ = clarity; brightness_ = brightness; }
    // Uploads the newest picture. Returns true when it changed. Capture thread only.
    bool update();
    ID3D11ShaderResourceView* texture() const { return shown_; }
    Size size() const { return textureSize_; }
    // Non-empty while the camera does not work. It is opened again every two seconds.
    std::string error() const;
    uint64_t framesReceived() const { return frames_; }

private:
    void run(std::wstring id);
    void readCamera(const std::wstring& id);
    void readLoop(IMFSourceReader* reader, Size size);

    std::shared_ptr<GraphicsDevice> device_;
    std::atomic<bool> stop_ = false;
    std::atomic<uint64_t> frames_ = 0;
    mutable std::mutex mutex_;
    std::vector<uint8_t> pixels_;  // NV12 without padding
    bool fullRange_ = false, bt709_ = false;
    float grain_ = 0;
    Size pixelsSize_;
    bool fresh_ = false;
    std::string error_;
    ComPtr<IMFSourceReader> reader_;
    ComPtr<ID3D11Texture2D> planes_[2];
    ComPtr<ID3D11ShaderResourceView> planeViews_[2];
    Size textureSize_;
    WebcamFilter filter_;
    ID3D11ShaderResourceView* shown_ = nullptr;  // owned by the filter
    float clarity_ = 0, brightness_ = 0;
    std::thread thread_;
};

// The camera as the whole picture. Waits for the camera to start and throws when it does not.
std::unique_ptr<CaptureSource> createWebcamSource(std::shared_ptr<GraphicsDevice> device, const WebcamConfig& config);

}  // namespace pc

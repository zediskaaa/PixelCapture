#include "Webcam.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <strmif.h>

#include <algorithm>
#include <cstring>

namespace pc {
namespace {

struct MediaFoundation {
    MediaFoundation() { checkHr(MFStartup(MF_VERSION, MFSTARTUP_LITE), "Media Foundation"); }
    ~MediaFoundation() { MFShutdown(); }
};

// Calls `visit(activate)` for every camera until it returns false.
template <class F> void enumerate(F visit) {
    ComPtr<IMFAttributes> attributes;
    checkHr(MFCreateAttributes(&attributes, 1), "MFCreateAttributes");
    attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    if (FAILED(MFEnumDeviceSources(attributes.Get(), &devices, &count))) return;
    bool go = true;
    for (UINT32 i = 0; i < count; ++i) {
        if (go) go = visit(devices[i]);
        devices[i]->Release();
    }
    CoTaskMemFree(devices);
}

std::wstring stringAttribute(IMFActivate* device, const GUID& key) {
    wchar_t* text = nullptr;
    UINT32 length = 0;
    std::wstring out;
    if (SUCCEEDED(device->GetAllocatedString(key, &text, &length))) out.assign(text, length);
    CoTaskMemFree(text);
    return out;
}

}  // namespace

std::vector<WebcamInfo> listWebcams() {
    std::vector<WebcamInfo> list;
    try {
        ComScope com;
        MediaFoundation mf;
        enumerate([&](IMFActivate* d) {
            list.push_back({stringAttribute(d, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK),
                            stringAttribute(d, MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)});
            return true;
        });
    } catch (const std::exception& e) {
        logWarn("Camera enumeration failed: {}", e.what());
    }
    return list;
}

int bestWebcamMode(const std::vector<WebcamMode>& modes) {
    int best = -1;
    double bestCost = 0;
    for (int i = 0; i < int(modes.size()); ++i) {
        const auto& m = modes[size_t(i)];
        constexpr double full = 1920.0 * 1080;
        const double area = double(m.size.width) * m.size.height;
        double cost = area <= full ? full - area : (area - full) / 4;
        if (m.fps < 24) cost += 1e9;
        cost += std::abs(m.fps - 30) * 1000;
        if (m.interframe) cost += 500;  // only decides between equal modes
        if (best < 0 || cost < bestCost) {
            best = i;
            bestCost = cost;
        }
    }
    return best;
}

ExposureWaker::ExposureWaker(ComPtr<IAMCameraControl> control) : control_(std::move(control)) {}

ExposureWaker::~ExposureWaker() { restore(); }

bool ExposureWaker::ready(int64_t nowMs) {
    switch (step_) {
    case Step::Start: {
        long flags = 0, low = 0, high = 0, stepSize = 0, usual = 0, caps = 0;
        step_ = Step::Done;
        if (!control_ || FAILED(control_->Get(CameraControl_Exposure, &value_, &flags)) || !(flags & CameraControl_Flags_Auto)) return true;
        if (FAILED(control_->GetRange(CameraControl_Exposure, &low, &high, &stepSize, &usual, &caps)) || !(caps & CameraControl_Flags_Manual)) return true;
        // 2^-6 s, about 1/60 s, is ordinary indoor light.
        if (FAILED(control_->Set(CameraControl_Exposure, std::clamp(-6L, low, high), CameraControl_Flags_Manual))) return true;
        step_ = Step::Manual;
        since_ = nowMs;
        return false;
    }
    case Step::Manual:
        if (nowMs - since_ < kManualMs) return false;
        restore();
        step_ = Step::Settling;
        since_ = nowMs;
        return false;
    case Step::Settling:
        if (nowMs - since_ < kSettleMs) return false;
        step_ = Step::Done;
        return true;
    case Step::Done: break;
    }
    return true;
}

void ExposureWaker::restore() {
    if (step_ != Step::Manual) return;
    step_ = Step::Done;
    if (FAILED(control_->Set(CameraControl_Exposure, value_, CameraControl_Flags_Auto))) logWarn("The camera did not return to automatic exposure");
}

Webcam::Webcam(std::shared_ptr<GraphicsDevice> device, std::wstring id) : device_(std::move(device)), filter_(device_) {
    thread_ = std::thread([this, id = std::move(id)] { run(id); });
}

Webcam::~Webcam() {
    stop_ = true;
    {
        std::lock_guard lock(mutex_);
        if (reader_) reader_->Flush(DWORD(MF_SOURCE_READER_ALL_STREAMS));
    }
    thread_.join();
}

std::string Webcam::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}

void Webcam::run(std::wstring id) {
    nameThread(L"PixelCapture webcam");
    ComScope com;
    // A camera that was unplugged, or is used by another program, may come back.
    while (!stop_) {
        try {
            readCamera(id);
        } catch (const std::exception& e) {
            std::lock_guard lock(mutex_);
            if (error_ != e.what()) logError("Webcam: {}", e.what());
            error_ = e.what();
        }
        for (int i = 0; i < 40 && !stop_; ++i) Sleep(50);
    }
}

void Webcam::readCamera(const std::wstring& id) {
    MediaFoundation mf;  // has to outlive the camera
    ComPtr<IMFMediaSource> source;
    struct Close {
        Webcam& self;
        ComPtr<IMFMediaSource>& source;
        ~Close() {
            {
                std::lock_guard lock(self.mutex_);
                self.reader_.Reset();
            }
            if (source) source->Shutdown();
        }
    } close{*this, source};
    {
        enumerate([&](IMFActivate* d) {
            if (!id.empty() && stringAttribute(d, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK) != id) return true;
            checkHr(d->ActivateObject(IID_PPV_ARGS(&source)), "The camera could not be opened");
            return false;
        });
        if (!source) throw Error("The selected camera is not connected");

        ComPtr<IMFAttributes> attributes;
        MFCreateAttributes(&attributes, 1);
        attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        ComPtr<IMFSourceReader> reader;
        checkHr(MFCreateSourceReaderFromMediaSource(source.Get(), attributes.Get(), &reader), "The camera could not be read");
        const DWORD stream = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

        std::vector<WebcamMode> modes;
        std::vector<ComPtr<IMFMediaType>> types;
        ComPtr<IMFMediaType> type;
        for (DWORD i = 0; SUCCEEDED(reader->GetNativeMediaType(stream, i, type.ReleaseAndGetAddressOf())); ++i) {
            UINT32 w = 0, h = 0, num = 0, den = 1;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
            GUID subtype{};
            type->GetGUID(MF_MT_SUBTYPE, &subtype);
            modes.push_back({{int(w), int(h)}, den ? double(num) / den : 0,
                             subtype == MFVideoFormat_H264 || subtype == MFVideoFormat_H264_ES || subtype == MFVideoFormat_HEVC || subtype == MFVideoFormat_HEVC_ES});
            types.push_back(type);
        }
        const int best = bestWebcamMode(modes);
        if (best >= 0) reader->SetCurrentMediaType(stream, nullptr, types[size_t(best)].Get());

        // Windows' own conversion to RGB treats every camera as limited range (16..235). Most cameras
        // use 0..255, and it would turn their dark areas black, so the colours are converted here.
        ComPtr<IMFMediaType> nv12;
        checkHr(MFCreateMediaType(&nv12), "MFCreateMediaType");
        nv12->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        nv12->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        checkHr(reader->SetCurrentMediaType(stream, nullptr, nv12.Get()), "The camera format is not supported");
        checkHr(reader->GetCurrentMediaType(stream, type.ReleaseAndGetAddressOf()), "Camera format");
        UINT32 w = 0, h = 0, range = 0, matrix = 0;
        checkHr(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h), "Camera size");
        if (best >= 0) {
            types[size_t(best)]->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
            types[size_t(best)]->GetUINT32(MF_MT_YUV_MATRIX, &matrix);
        }
        {
            std::lock_guard lock(mutex_);
            reader_ = reader;
            fullRange_ = range == MFNominalRange_0_255;
            bt709_ = matrix == MFVideoTransferMatrix_BT709;
        }
        logInfo("Webcam opened: {}x{}, {:.0f} pictures per second", w, h, best >= 0 ? modes[size_t(best)].fps : 0.0);
        ComPtr<IAMCameraControl> control;
        source.As(&control);
        // Reopened after a change of settings, the camera still has its good exposure: no need to wait.
        static std::mutex lastMutex;
        static std::wstring lastId;
        static ULONGLONG lastClosed = 0;
        {
            std::lock_guard lock(lastMutex);
            if (lastClosed && lastId == id && GetTickCount64() - lastClosed < 3000) control.Reset();
        }
        ExposureWaker waker(control);  // restores the camera before it is closed
        readLoop(reader.Get(), {int(w), int(h)}, waker);
        if (waker.done()) {
            std::lock_guard lock(lastMutex);
            lastId = id;
            lastClosed = GetTickCount64();
        }
    }
}

void Webcam::readLoop(IMFSourceReader* reader, Size size, ExposureWaker& waker) {
    const size_t row = size_t(size.width), luma = row * size.height, all = luma + row * (size.height / 2);
    std::vector<uint8_t> work(all);
    bool full = false;
    GrainMeter meter;
    while (!stop_) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        checkHr(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &flags, nullptr, &sample), "The camera stopped");
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) throw Error("The camera stopped");
        if (!sample || !waker.ready(int64_t(GetTickCount64()))) continue;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        DWORD length = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &length))) continue;
        const bool complete = length >= all;
        if (complete) {
            // Decoders may add rows below the picture; the colours start after them.
            const size_t rows = length * 2 / 3 / row;
            std::memcpy(work.data(), data, luma);
            std::memcpy(work.data() + luma, data + std::max(rows, size_t(size.height)) * row, std::min(all - luma, length - std::max(rows, size_t(size.height)) * row));
        }
        buffer->Unlock();
        if (!complete) continue;
        if (!full) {
            // Cameras often announce the wrong range. Limited range has practically nothing below 16.
            size_t dark = 0, seen = 0;
            for (size_t i = 0; i < luma; i += 37, ++seen) dark += work[i] < 10;
            full = dark * 1000 > seen;
        }
        const float grain = meter.add(work.data(), size);
        std::lock_guard lock(mutex_);
        grain_ = grain;
        fullRange_ |= full;
        pixels_.swap(work);
        work.resize(all);
        pixelsSize_ = size;
        fresh_ = true;
        error_.clear();
        ++frames_;
    }
}

bool Webcam::update() {
    std::lock_guard lock(mutex_);
    if (!fresh_) return false;
    fresh_ = false;
    const Size sizes[] = {pixelsSize_, {pixelsSize_.width / 2, pixelsSize_.height / 2}};
    if (!planes_[1] || !(textureSize_ == pixelsSize_)) {
        for (int i = 0; i < 2; ++i) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = UINT(sizes[i].width);
            desc.Height = UINT(sizes[i].height);
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = i ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            checkHr(device_->device()->CreateTexture2D(&desc, nullptr, planes_[i].ReleaseAndGetAddressOf()), "Camera texture");
            checkHr(device_->device()->CreateShaderResourceView(planes_[i].Get(), nullptr, planeViews_[i].ReleaseAndGetAddressOf()), "Camera view");
        }
        textureSize_ = pixelsSize_;
    }
    DeviceLock deviceLock(*device_);
    const UINT pitch = UINT(pixelsSize_.width);
    device_->context()->UpdateSubresource(planes_[0].Get(), 0, nullptr, pixels_.data(), pitch, 0);
    device_->context()->UpdateSubresource(planes_[1].Get(), 0, nullptr, pixels_.data() + size_t(pitch) * pixelsSize_.height, pitch, 0);
    auto* rgb = filter_.convert(planeViews_[0].Get(), planeViews_[1].Get(), pixelsSize_, fullRange_, bt709_);
    shown_ = filter_.apply(rgb, pixelsSize_, clarity_, brightness_, grain_);
    return true;
}

namespace {

class WebcamSource final : public CaptureSource {
public:
    WebcamSource(std::shared_ptr<GraphicsDevice> device, const WebcamConfig& config) : webcam_(std::move(device), config.deviceId) {
        webcam_.setLook(config.clarity, config.brightness);
        for (int i = 0; i < 400; ++i, Sleep(20)) {
            if (webcam_.update()) return;
            if (const auto error = webcam_.error(); !error.empty()) throw Error(error);
        }
        throw Error("The camera delivers no picture. Another program may be using it.");
    }
    Poll poll() override {
        if (std::exchange(first_, false)) return Poll::NewFrame;  // the one the constructor waited for
        return webcam_.update() ? Poll::NewFrame : Poll::NoChange;
    }
    ID3D11ShaderResourceView* texture() const override { return webcam_.texture(); }
    Size size() const override { return webcam_.size(); }
    POINT origin() const override { return {}; }
    const char* methodName() const override { return "Webcam"; }
    Webcam* webcam() override { return &webcam_; }

private:
    Webcam webcam_;
    bool first_ = true;
};

}  // namespace

std::unique_ptr<CaptureSource> createWebcamSource(std::shared_ptr<GraphicsDevice> device, const WebcamConfig& config) {
    return std::make_unique<WebcamSource>(std::move(device), config);
}

}  // namespace pc

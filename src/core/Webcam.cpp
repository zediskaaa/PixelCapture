#include "Webcam.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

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

Webcam::Webcam(std::shared_ptr<GraphicsDevice> device, std::wstring id) : device_(std::move(device)) {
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
    std::unique_ptr<MediaFoundation> mf;  // has to outlive the camera
    ComPtr<IMFMediaSource> source;
    try {
        mf = std::make_unique<MediaFoundation>();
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

        // An overlay does not need more than 720p; prefer the closest mode that reaches 24 fps.
        ComPtr<IMFMediaType> best, type;
        double bestCost = 1e18;
        for (DWORD i = 0; SUCCEEDED(reader->GetNativeMediaType(stream, i, type.ReleaseAndGetAddressOf())); ++i) {
            UINT32 w = 0, h = 0, num = 0, den = 1;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
            const double fps = den ? double(num) / den : 0;
            const double cost = std::abs(double(w) * h - 1280.0 * 720) + (fps < 24 ? 1e9 : 0) + std::abs(fps - 30) * 1000;
            if (cost < bestCost) {
                bestCost = cost;
                best = type;
            }
        }
        if (best) reader->SetCurrentMediaType(stream, nullptr, best.Get());

        ComPtr<IMFMediaType> rgb;
        checkHr(MFCreateMediaType(&rgb), "MFCreateMediaType");
        rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        checkHr(reader->SetCurrentMediaType(stream, nullptr, rgb.Get()), "The camera format is not supported");
        checkHr(reader->GetCurrentMediaType(stream, type.ReleaseAndGetAddressOf()), "Camera format");
        UINT32 w = 0, h = 0, stride = 0;
        checkHr(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h), "Camera size");
        LONG defaultStride = LONG(w * 4);
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) defaultStride = LONG(stride);
        {
            std::lock_guard lock(mutex_);
            reader_ = reader;
        }
        readLoop(reader.Get(), {int(w), int(h)}, defaultStride);
        std::lock_guard lock(mutex_);
        reader_.Reset();
    } catch (const std::exception& e) {
        logError("Webcam: {}", e.what());
        std::lock_guard lock(mutex_);
        error_ = e.what();
        reader_.Reset();
    }
    if (source) source->Shutdown();
}

void Webcam::readLoop(IMFSourceReader* reader, Size size, long defaultStride) {
    const size_t row = size_t(size.width) * 4;
    std::vector<uint8_t> work(row * size.height);
    while (!stop_) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        checkHr(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &flags, nullptr, &sample), "The camera stopped");
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) throw Error("The camera stopped");
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->GetBufferByIndex(0, &buffer))) continue;
        const auto copyRows = [&](const uint8_t* top, long pitch) {
            for (int y = 0; y < size.height; ++y) std::memcpy(work.data() + row * y, top + ptrdiff_t(pitch) * y, row);
        };
        ComPtr<IMF2DBuffer> buffer2d;
        BYTE* data = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&data, &pitch))) {
            copyRows(data, pitch);
            buffer2d->Unlock2D();
        } else {
            DWORD length = 0;
            if (FAILED(buffer->Lock(&data, nullptr, &length))) continue;
            if (length >= size_t(std::abs(defaultStride)) * size.height)
                copyRows(defaultStride < 0 ? data + size_t(-defaultStride) * (size.height - 1) : data, defaultStride);
            buffer->Unlock();
        }
        std::lock_guard lock(mutex_);
        pixels_.swap(work);
        work.resize(row * size.height);
        pixelsSize_ = size;
        fresh_ = true;
        ++frames_;
    }
}

bool Webcam::update() {
    std::lock_guard lock(mutex_);
    if (!fresh_) return false;
    fresh_ = false;
    if (!texture_ || !(textureSize_ == pixelsSize_)) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(pixelsSize_.width);
        desc.Height = UINT(pixelsSize_.height);
        desc.MipLevels = 0;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (FAILED(device_->device()->CreateTexture2D(&desc, nullptr, texture_.ReleaseAndGetAddressOf())) ||
            FAILED(device_->device()->CreateShaderResourceView(texture_.Get(), nullptr, view_.ReleaseAndGetAddressOf())))
            return false;
        textureSize_ = pixelsSize_;
    }
    DeviceLock deviceLock(*device_);
    device_->context()->UpdateSubresource(texture_.Get(), 0, nullptr, pixels_.data(), UINT(pixelsSize_.width * 4), 0);
    device_->context()->GenerateMips(view_.Get());
    return true;
}

}  // namespace pc

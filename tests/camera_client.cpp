// Opens "PixelCapture Virtual Camera" through DirectShow like any other program would, takes pictures
// and prints what arrived. Usage: camera_client [nv12|yuy2|i420|rgb24] [WxH] [fps] [seconds] [file]

#include <windows.h>
#include <dshow.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

// Part of Windows, but no longer in the SDK.
MIDL_INTERFACE("0579154A-2B53-4994-B0D0-E773148EFF85") ISampleGrabberCB : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double time, IMediaSample* sample) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double time, BYTE* data, long bytes) = 0;
};
MIDL_INTERFACE("6B652FFF-11FE-4fce-92AD-0266B5D7C78F") ISampleGrabber : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long*, long*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample**) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB*, long) = 0;
};
constexpr CLSID kSampleGrabber = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
constexpr CLSID kNullRenderer = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};

struct Receiver : ISampleGrabberCB {
    std::mutex mutex;
    std::vector<BYTE> last;
    std::vector<double> times;
    int changed = 0;
    double changedAt = 0, still = 0;
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        *out = id == __uuidof(IUnknown) || id == __uuidof(ISampleGrabberCB) ? this : nullptr;
        return *out ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP SampleCB(double, IMediaSample*) override { return S_OK; }
    STDMETHODIMP BufferCB(double time, BYTE* data, long bytes) override {
        std::lock_guard lock(mutex);
        if (last.size() != size_t(bytes) || memcmp(last.data(), data, size_t(bytes)) != 0) {
            if (changed++) still = std::max(still, time - changedAt);
            changedAt = time;
        }
        last.assign(data, data + bytes);
        times.push_back(time);
        return S_OK;
    }
};

#define TRY(call) if (const HRESULT hr = (call); FAILED(hr)) { printf("FAILED %s: 0x%08lX\n", #call, hr); return 1; }

int main(int argc, char** argv) {
    const std::string layout = argc > 1 ? argv[1] : "nv12";
    int w = 1920, h = 1080;
    if (argc > 2) sscanf_s(argv[2], "%dx%d", &w, &h);
    const int fps = argc > 3 ? atoi(argv[3]) : 30;
    const double seconds = argc > 4 ? atof(argv[4]) : 3;
    TRY(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    ComPtr<ICreateDevEnum> devices;
    TRY(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devices)));
    ComPtr<IEnumMoniker> list;
    if (devices->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &list, 0) != S_OK) {
        printf("FAILED no cameras\n");
        return 1;
    }
    ComPtr<IBaseFilter> camera;
    ComPtr<IMoniker> moniker;
    while (list->Next(1, moniker.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
        ComPtr<IPropertyBag> bag;
        if (FAILED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) continue;
        VARIANT name;
        VariantInit(&name);
        if (FAILED(bag->Read(L"FriendlyName", &name, nullptr))) continue;
        printf("camera  %ls\n", name.bstrVal);
        if (wcscmp(name.bstrVal, L"PixelCapture Virtual Camera") == 0) TRY(moniker->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&camera)));
        VariantClear(&name);
    }
    if (!camera) {
        printf("FAILED not listed\n");
        return 1;
    }

    ComPtr<IGraphBuilder> graph;
    ComPtr<ICaptureGraphBuilder2> builder;
    ComPtr<IBaseFilter> grabberFilter, renderer;
    TRY(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)));
    TRY(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&builder)));
    TRY(CoCreateInstance(kSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grabberFilter)));
    TRY(CoCreateInstance(kNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&renderer)));
    TRY(builder->SetFiltergraph(graph.Get()));
    TRY(graph->AddFilter(camera.Get(), L"Camera"));
    TRY(graph->AddFilter(grabberFilter.Get(), L"Grabber"));
    TRY(graph->AddFilter(renderer.Get(), L"Renderer"));

    ComPtr<IAMStreamConfig> config;
    TRY(builder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, camera.Get(), IID_PPV_ARGS(&config)));
    int count = 0, size = 0;
    TRY(config->GetNumberOfCapabilities(&count, &size));
    const GUID subtype = layout == "rgb24" ? MEDIASUBTYPE_RGB24
                                           : GUID{MAKEFOURCC(toupper(layout[0]), toupper(layout[1]), toupper(layout[2]), toupper(layout[3])), 0, 0x10, {0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71}};
    AM_MEDIA_TYPE* type = nullptr;
    bool found = false;
    for (int i = 0; i < count && !found; ++i) {
        VIDEO_STREAM_CONFIG_CAPS caps;
        TRY(config->GetStreamCaps(i, &type, reinterpret_cast<BYTE*>(&caps)));
        const auto& v = *reinterpret_cast<VIDEOINFOHEADER*>(type->pbFormat);
        found = type->subtype == subtype && v.bmiHeader.biWidth == w && v.bmiHeader.biHeight == h && std::abs(double(v.AvgTimePerFrame) * fps / 1e7 - 1) < 0.01;
        if (found) break;
        CoTaskMemFree(type->pbFormat);
        CoTaskMemFree(type);
    }
    printf("formats %d\n", count);
    if (!found) {
        printf("FAILED format not offered\n");
        return 1;
    }
    TRY(config->SetFormat(type));

    ComPtr<ISampleGrabber> grabber;
    TRY(grabberFilter.As(&grabber));
    TRY(grabber->SetMediaType(type));
    Receiver receiver;
    TRY(grabber->SetCallback(&receiver, 1));
    TRY(builder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, camera.Get(), grabberFilter.Get(), renderer.Get()));
    ComPtr<IMediaControl> control;
    TRY(graph.As(&control));
    // Twice, because programs stop and start cameras all the time.
    for (int round = 0; round < 2; ++round) {
        {
            std::lock_guard lock(receiver.mutex);
            receiver.times.clear();
            receiver.changed = 0;
            receiver.still = 0;
        }
        TRY(control->Run());
        Sleep(DWORD(seconds * (round ? 1000 : 300)));
        TRY(control->Stop());
    }
    std::lock_guard lock(receiver.mutex);
    const auto& t = receiver.times;
    if (t.size() < 2) {
        printf("FAILED only %zu pictures\n", t.size());
        return 1;
    }
    double worst = 0;
    for (size_t i = 1; i < t.size(); ++i) worst = std::max(worst, t[i] - t[i - 1]);
    printf("pictures %zu of %zu bytes, %.2f per second, longest gap %.1f ms, %d different ones, longest still picture %.0f ms\n", t.size(), receiver.last.size(),
           double(t.size() - 1) / (t.back() - t.front()), worst * 1000, receiver.changed, receiver.still * 1000);
    if (argc > 5) {
        FILE* f = nullptr;
        if (fopen_s(&f, argv[5], "wb") == 0) {
            fwrite(receiver.last.data(), 1, receiver.last.size(), f);
            fclose(f);
        }
    }
    printf("ok\n");
    fflush(stdout);
    return 0;
}

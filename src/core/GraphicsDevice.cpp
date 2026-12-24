#include "GraphicsDevice.h"

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

namespace pc {

std::shared_ptr<GraphicsDevice> GraphicsDevice::createOn(IDXGIAdapter1* adapter, bool warp) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    auto self = std::shared_ptr<GraphicsDevice>(new GraphicsDevice);
    const auto type = warp ? D3D_DRIVER_TYPE_WARP : adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    HRESULT hr = E_FAIL;
    for (UINT flags : {UINT(D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT),
                       UINT(D3D11_CREATE_DEVICE_BGRA_SUPPORT)}) {
        hr = D3D11CreateDevice(warp ? nullptr : adapter, type, nullptr, flags, levels, UINT(std::size(levels)),
                               D3D11_SDK_VERSION, &self->device_, nullptr, &self->context_);
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr)) return nullptr;
    checkHr(self->context_.As(&self->multithread_), "ID3D11Multithread");
    self->multithread_->SetMultithreadProtected(TRUE);

    ComPtr<IDXGIDevice1> dxgi;
    checkHr(self->device_.As(&dxgi), "IDXGIDevice1");
    dxgi->SetMaximumFrameLatency(1);
    ComPtr<IDXGIAdapter> base;
    checkHr(dxgi->GetAdapter(&base), "GetAdapter");
    checkHr(base.As(&self->adapter_), "IDXGIAdapter1");
    DXGI_ADAPTER_DESC1 desc{};
    self->adapter_->GetDesc1(&desc);
    self->name_ = toUtf8(desc.Description);
    self->vendor_ = desc.VendorId;
    self->luid_ = desc.AdapterLuid;
    self->software_ = warp || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
    return self;
}

std::shared_ptr<GraphicsDevice> GraphicsDevice::create(std::optional<LUID> luid) {
    if (luid) {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->EnumAdapterByLuid(*luid, IID_PPV_ARGS(&adapter))))
            if (auto d = createOn(adapter.Get(), false)) return d;
    }
    if (auto d = createOn(nullptr, false)) return d;
    logWarn("No Direct3D 11 hardware device; using the WARP software renderer");
    if (auto d = createOn(nullptr, true)) return d;
    throw Error("Direct3D 11 is not available on this computer");
}

std::shared_ptr<GraphicsDevice> GraphicsDevice::createForVendor(UINT vendorId) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.VendorId == vendorId && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return createOn(adapter.Get(), false);
    }
    return nullptr;
}

GraphicsDevice::~GraphicsDevice() {
    av_buffer_unref(&ffmpeg_);
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
}

AVBufferRef* GraphicsDevice::ffmpegDevice() {
    if (ffmpeg_) return ffmpeg_;
    AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!ref) throw Error("Out of memory");
    auto* ctx = reinterpret_cast<AVHWDeviceContext*>(ref->data);
    auto* d3d = static_cast<AVD3D11VADeviceContext*>(ctx->hwctx);
    d3d->device = device_.Get();
    device_->AddRef();
    // Encoder threads take the same lock as our own rendering.
    d3d->lock_ctx = multithread_.Get();
    d3d->lock = [](void* p) { static_cast<ID3D11Multithread*>(p)->Enter(); };
    d3d->unlock = [](void* p) { static_cast<ID3D11Multithread*>(p)->Leave(); };
    const int err = av_hwdevice_ctx_init(ref);
    if (err < 0) {
        av_buffer_unref(&ref);
        checkAv(err, "Direct3D 11 video device");
    }
    return ffmpeg_ = ref;
}

uint64_t GraphicsDevice::videoMemoryUsage() const {
    ComPtr<IDXGIAdapter3> a;
    uint64_t total = 0;
    if (SUCCEEDED(adapter_.As(&a))) {
        for (auto group : {DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL}) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(a->QueryVideoMemoryInfo(0, group, &info))) total += info.CurrentUsage;
        }
    }
    return total;
}

}  // namespace pc

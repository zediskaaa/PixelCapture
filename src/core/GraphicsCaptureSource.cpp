#include "CaptureSource.h"

#include <unknwn.h>
#include <inspectable.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <atomic>
#include <mutex>

namespace wf = winrt::Windows::Foundation;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;

// Windows 11 24H2 interface, newer than the SDK this project targets. Without it Windows limits
// capture to 60 frames per second.
struct __declspec(uuid("67C0EA62-1F85-5061-925A-239BE0AC09CB")) IGraphicsCaptureSession5Abi : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_MinUpdateInterval(int64_t* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_MinUpdateInterval(int64_t value) = 0;
};

namespace pc {
namespace {

bool hasSessionProperty(const wchar_t* name) {
    try {
        return wf::Metadata::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", name);
    } catch (...) {
        return false;
    }
}

class GraphicsCaptureSource final : public CaptureSource {
public:
    GraphicsCaptureSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo* display, HWND window, bool cursor)
        : device_(std::move(device)), window_(window), cursor_(cursor) {
        ComPtr<IDXGIDevice> dxgi;
        checkHr(device_->device()->QueryInterface(IID_PPV_ARGS(&dxgi)), "IDXGIDevice");
        winrt::com_ptr<::IInspectable> inspectable;
        checkHr(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()), "WinRT Direct3D device");
        winrtDevice_ = inspectable.as<wgdx::Direct3D11::IDirect3DDevice>();

        if (window) {
            if (auto d = displayOf(window)) applyDisplay(*d);
            const Rect frame = windowFrame(window);
            size_ = {std::max(frame.width, 1), std::max(frame.height, 1)};
            if (IsIconic(window)) return;  // poll() begins when it opens
        } else {
            origin_ = {display->rect.x, display->rect.y};
            size_ = {display->rect.width, display->rect.height};
            applyDisplay(*display);
        }
        begin(display ? display->monitor : nullptr);
    }

    void begin(HMONITOR monitor) {
        const auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        if (window_) {
            checkHr(interop->CreateForWindow(window_, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item_)),
                    "This window cannot be captured");
        } else {
            checkHr(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item_)),
                    "This display cannot be captured");
        }
        // For a window this includes the invisible resize border; its pictures do not.
        const auto size = item_.Size();
        poolSize_ = size;
        if (!window_) size_ = {size.Width, size.Height};
        format_ = hdr_ ? wgdx::DirectXPixelFormat::R16G16B16A16Float : wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
        pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(winrtDevice_, format_, kBuffers, size);
        arrived_ = pool_.FrameArrived(winrt::auto_revoke, [this](auto& pool, auto&) { onFrame(pool); });
        closed_ = item_.Closed(winrt::auto_revoke, [this](auto&, auto&) { isClosed_ = true; });
        session_ = pool_.CreateCaptureSession(item_);
        if (hasSessionProperty(L"IsCursorCaptureEnabled")) session_.IsCursorCaptureEnabled(cursor_);
        if (hasSessionProperty(L"IsBorderRequired")) {
            try {
                wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
                session_.IsBorderRequired(false);
            } catch (const winrt::hresult_error&) {
                logInfo("Windows keeps the capture border visible");
            }
        }
        ComPtr<IGraphicsCaptureSession5Abi> session5;
        if (SUCCEEDED(reinterpret_cast<::IUnknown*>(winrt::get_abi(session_))->QueryInterface(IID_PPV_ARGS(&session5))))
            session5->put_MinUpdateInterval(kTicksPerMs);
        session_.StartCapture();
    }

    ~GraphicsCaptureSource() override { end(); }

    void end() {
        arrived_.revoke();
        closed_.revoke();
        try {
            if (session_) session_.Close();
            if (pool_) pool_.Close();
        } catch (...) {
        }
        session_ = nullptr;
        pool_ = nullptr;
        std::lock_guard lock(mutex_);
        latest_ = nullptr;
    }

    Poll poll() override {
        if (isClosed_ || (window_ && !IsWindow(window_))) return Poll::Closed;
        if (window_ && IsIconic(window_)) {
            // Windows draws nothing now, so the last real picture stays. A capture that lives through
            // this keeps wrong edges after the window opens; it is begun anew then.
            if (session_) end();
            openSince_ = 0;
            return Poll::NoChange;
        }
        if (!session_) {
            const Ticks now = nowTicks();
            if (!openSince_) openSince_ = now;
            if (now - openSince_ < kOpening) return Poll::NoChange;
            try {
                begin(nullptr);
            } catch (const winrt::hresult_error& e) {
                throw Error("Windows Graphics Capture: " + winrt::to_string(e.message()));
            }
        }
        wgc::Direct3D11CaptureFrame frame{nullptr};
        {
            std::lock_guard lock(mutex_);
            std::swap(frame, latest_);
            arrivedAt_ = latestAt_;
        }
        if (!frame) return Poll::NoChange;
        const auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(access->GetInterface(IID_PPV_ARGS(&texture)))) return Poll::NoChange;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const auto content = frame.ContentSize();
        // The window may have grown past the pool's textures; only the common part is valid.
        const Size valid{std::min(content.Width, int(desc.Width)), std::min(content.Height, int(desc.Height))};
        if (valid.empty()) return Poll::NoChange;
        const Rect part = visiblePart(valid);
        ensureTexture({part.width, part.height}, desc.Format);
        {
            DeviceLock lock(*device_);
            const D3D11_BOX box{UINT(part.x), UINT(part.y), 0, UINT(part.x + part.width), UINT(part.y + part.height), 1};
            device_->context()->CopySubresourceRegion(texture_.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
        }
        frame.Close();
        size_ = {part.width, part.height};
        if (content.Width != poolSize_.Width || content.Height != poolSize_.Height) {
            poolSize_ = content;
            pool_.Recreate(winrtDevice_, format_, kBuffers, content);
        }
        return Poll::NewFrame;
    }

    ID3D11ShaderResourceView* texture() const override { return view_.Get(); }
    Size size() const override { return size_; }
    POINT origin() const override {
        if (!window_) return origin_;
        const Rect r = windowFrame(window_);
        return {r.x, r.y};
    }
    const char* methodName() const override { return "Windows Graphics Capture"; }

private:
    static constexpr int kBuffers = 3;
    static constexpr Ticks kOpening = 200 * kTicksPerMs;  // a window that just opened is still growing

    // Windows pushes the resize border of a maximised window past the edges of the screen and still
    // captures it. Only the part the user can see belongs in the recording.
    Rect visiblePart(Size content) const {
        const Rect all{0, 0, content.width, content.height};
        RECT outer{};
        if (!window_ || !IsZoomed(window_) || !GetWindowRect(window_, &outer)) return all;
        const Rect frame = windowFrame(window_);
        const int x = frame.x - outer.left, y = frame.y - outer.top;
        if (outer.right - outer.left != content.width || outer.bottom - outer.top != content.height) return all;
        if (frame.empty() || x < 0 || y < 0 || x + frame.width > content.width || y + frame.height > content.height) return all;
        return {x, y, frame.width, frame.height};
    }

    static std::optional<DisplayInfo> displayOf(HWND window) {
        const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        for (auto& d : listDisplays())
            if (d.monitor == monitor) return d;
        return std::nullopt;
    }
    void applyDisplay(const DisplayInfo& d) {
        hdr_ = d.hdr;
        sdrWhite_ = d.sdrWhiteNits;
    }

    // Runs on a system thread. Keeps only the newest frame so stale ones never reach the recording.
    void onFrame(const wgc::Direct3D11CaptureFramePool& pool) {
        wgc::Direct3D11CaptureFrame newest{nullptr};
        while (auto next = pool.TryGetNextFrame()) {
            if (newest) newest.Close();
            newest = std::move(next);
        }
        if (!newest) return;
        std::lock_guard lock(mutex_);
        if (latest_) latest_.Close();
        latest_ = std::move(newest);
        latestAt_ = nowTicks();
    }

    void ensureTexture(Size size, DXGI_FORMAT format) {
        if (texture_ && size == textureSize_) return;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(size.width);
        desc.Height = UINT(size.height);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        checkHr(device_->device()->CreateTexture2D(&desc, nullptr, texture_.ReleaseAndGetAddressOf()), "Capture texture");
        checkHr(device_->device()->CreateShaderResourceView(texture_.Get(), nullptr, view_.ReleaseAndGetAddressOf()), "Capture view");
        textureSize_ = size;
    }

    std::shared_ptr<GraphicsDevice> device_;
    HWND window_;
    bool cursor_;
    Ticks openSince_ = 0;
    POINT origin_{};
    wgdx::Direct3D11::IDirect3DDevice winrtDevice_{nullptr};
    wgdx::DirectXPixelFormat format_{};
    wgc::GraphicsCaptureItem item_{nullptr};
    wgc::Direct3D11CaptureFramePool pool_{nullptr};
    wgc::GraphicsCaptureSession session_{nullptr};
    wgc::Direct3D11CaptureFramePool::FrameArrived_revoker arrived_;
    wgc::GraphicsCaptureItem::Closed_revoker closed_;
    winrt::Windows::Graphics::SizeInt32 poolSize_{};
    std::mutex mutex_;
    wgc::Direct3D11CaptureFrame latest_{nullptr};
    Ticks latestAt_ = 0;
    std::atomic<bool> isClosed_ = false;
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11ShaderResourceView> view_;
    Size size_;
    Size textureSize_;
};

}  // namespace

bool graphicsCaptureSupported() {
    try {
        return windowsBuild() >= 18362 && wgc::GraphicsCaptureSession::IsSupported();
    } catch (...) {
        return false;
    }
}

bool graphicsCaptureBorderOptional() { return hasSessionProperty(L"IsBorderRequired"); }

std::unique_ptr<CaptureSource> createGraphicsCaptureSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo* display,
                                                           HWND window, bool captureCursor) {
    try {
        return std::make_unique<GraphicsCaptureSource>(std::move(device), display, window, captureCursor);
    } catch (const winrt::hresult_error& e) {
        throw Error("Windows Graphics Capture: " + winrt::to_string(e.message()));
    }
}

}  // namespace pc

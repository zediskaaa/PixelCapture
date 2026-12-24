#include "CaptureSource.h"

namespace pc {

void convertPointerShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info, const uint8_t* data, CursorImage& out) {
    out.width = int(info.Width);
    out.usesXor = false;
    ++out.version;
    if (info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        out.height = int(info.Height / 2);
        out.pixels.assign(size_t(out.width) * out.height, 0);
        bool inverts = false;
        for (int y = 0; y < out.height; ++y) {
            const uint8_t* andRow = data + size_t(y) * info.Pitch;
            const uint8_t* xorRow = data + size_t(y + out.height) * info.Pitch;
            for (int x = 0; x < out.width; ++x) {
                const uint8_t bit = uint8_t(0x80 >> (x & 7));
                const bool andBit = andRow[x / 8] & bit, xorBit = xorRow[x / 8] & bit;
                // Alpha 0 with colour 0 leaves the screen unchanged in both drawing modes.
                out.pixels[size_t(y) * out.width + x] = (andBit ? 0u : 0xFF000000u) | (xorBit ? 0x00FFFFFFu : 0u);
                inverts |= andBit && xorBit;
            }
        }
        out.usesXor = inverts;
        return;
    }
    out.height = int(info.Height);
    out.pixels.resize(size_t(out.width) * out.height);
    const bool masked = info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
    out.usesXor = masked;
    for (int y = 0; y < out.height; ++y) {
        const auto* row = reinterpret_cast<const uint32_t*>(data + size_t(y) * info.Pitch);
        for (int x = 0; x < out.width; ++x) {
            const uint32_t p = row[x];
            uint32_t& dst = out.pixels[size_t(y) * out.width + x];
            if (masked) {
                dst = (p & 0x00FFFFFFu) | ((p >> 24) ? 0u : 0xFF000000u);
            } else {
                const uint32_t a = p >> 24;
                const auto mul = [a](uint32_t c) { return ((c & 0xFF) * a + 127) / 255; };
                dst = (a << 24) | (mul(p >> 16) << 16) | (mul(p >> 8) << 8) | mul(p);
            }
        }
    }
}

namespace {

class DuplicationSource final : public CaptureSource {
public:
    DuplicationSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo& display)
        : device_(std::move(device)), display_(display) {
        size_ = {display_.rect.width, display_.rect.height};
        open();
    }
    ~DuplicationSource() override { release(); }

    Poll poll() override {
        if (!duplication_ && !reopen()) return Poll::NoChange;
        release();
        ComPtr<IDXGIResource> resource;
        DXGI_OUTDUPL_FRAME_INFO info{};
        const HRESULT hr = duplication_->AcquireNextFrame(0, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Poll::NoChange;
        if (FAILED(hr)) {
            // Resolution change, secure desktop, exclusive full screen or GPU switch.
            logInfo("Desktop duplication interrupted: {}", hresultText(hr));
            duplication_.Reset();
            retryAt_ = nowTicks() + 100 * kTicksPerMs;
            return Poll::NoChange;
        }
        held_ = true;
        Poll result = Poll::NoChange;
        if (info.LastMouseUpdateTime.QuadPart != 0 && updateCursor(info)) result = Poll::CursorChanged;
        if (info.LastPresentTime.QuadPart != 0 || !view_) {
            ComPtr<ID3D11Texture2D> frame;
            if (SUCCEEDED(resource.As(&frame))) {
                ensureTexture(frame.Get());
                DeviceLock lock(*device_);
                device_->context()->CopyResource(texture_.Get(), frame.Get());
                arrivedAt_ = info.LastPresentTime.QuadPart ? qpcToTicks(info.LastPresentTime.QuadPart) : nowTicks();
                result = Poll::NewFrame;
            }
        }
        // Holding the frame would stall the compositor's next update, so give it back immediately.
        release();
        return result;
    }

    ID3D11ShaderResourceView* texture() const override { return view_.Get(); }
    Size size() const override { return size_; }
    int rotation() const override { return rotation_; }
    const CursorState* cursor() const override { return &cursor_; }
    POINT origin() const override { return {display_.rect.x, display_.rect.y}; }
    const char* methodName() const override { return "DXGI Desktop Duplication"; }

private:
    void open() {
        ComPtr<IDXGIOutput> output;
        ComPtr<IDXGIOutput1> output1;
        bool found = false;
        for (UINT i = 0; device_->adapter()->EnumOutputs(i, output.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            DXGI_OUTPUT_DESC desc{};
            output->GetDesc(&desc);
            if (display_.name == desc.DeviceName) {
                found = true;
                break;
            }
        }
        if (!found) throw Error("The display is not connected to the selected graphics adapter");

        HRESULT hr = E_NOINTERFACE;
        ComPtr<IDXGIOutput5> output5;
        if (display_.hdr && SUCCEEDED(output.As(&output5))) {
            const DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM};
            hr = output5->DuplicateOutput1(device_->device(), 0, UINT(std::size(formats)), formats, &duplication_);
        }
        if (FAILED(hr)) {
            checkHr(output.As(&output1), "IDXGIOutput1");
            hr = output1->DuplicateOutput(device_->device(), &duplication_);
        }
        checkHr(hr, "Desktop duplication");
        DXGI_OUTDUPL_DESC desc{};
        duplication_->GetDesc(&desc);
        rotation_ = desc.Rotation >= DXGI_MODE_ROTATION_ROTATE90 ? int(desc.Rotation) - 1 : 0;
        size_ = {int(desc.ModeDesc.Width), int(desc.ModeDesc.Height)};
        sdrWhite_ = display_.sdrWhiteNits;
    }

    bool reopen() {
        if (nowTicks() < retryAt_) return false;
        retryAt_ = nowTicks() + 250 * kTicksPerMs;
        try {
            if (auto d = findDisplay(display_.name)) display_ = *d;
            open();
            logInfo("Desktop duplication resumed at {}x{}", size_.width, size_.height);
            return true;
        } catch (const std::exception&) {
            duplication_.Reset();
            return false;
        }
    }

    void release() {
        if (held_ && duplication_) duplication_->ReleaseFrame();
        held_ = false;
    }

    void ensureTexture(ID3D11Texture2D* frame) {
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if (texture_) {
            D3D11_TEXTURE2D_DESC current{};
            texture_->GetDesc(&current);
            if (current.Width == desc.Width && current.Height == desc.Height && current.Format == desc.Format) return;
        }
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = 0;
        desc.MiscFlags = 0;
        desc.MipLevels = desc.ArraySize = 1;
        checkHr(device_->device()->CreateTexture2D(&desc, nullptr, texture_.ReleaseAndGetAddressOf()), "Capture texture");
        checkHr(device_->device()->CreateShaderResourceView(texture_.Get(), nullptr, view_.ReleaseAndGetAddressOf()), "Capture view");
        hdr_ = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    }

    bool updateCursor(const DXGI_OUTDUPL_FRAME_INFO& info) {
        const bool visible = info.PointerPosition.Visible != 0;
        bool changed = visible != cursor_.visible;
        cursor_.visible = visible;
        if (visible) {
            changed |= cursor_.x != info.PointerPosition.Position.x || cursor_.y != info.PointerPosition.Position.y;
            cursor_.x = info.PointerPosition.Position.x;
            cursor_.y = info.PointerPosition.Position.y;
        }
        if (info.PointerShapeBufferSize) {
            shape_.resize(info.PointerShapeBufferSize);
            UINT required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            if (SUCCEEDED(duplication_->GetFramePointerShape(UINT(shape_.size()), shape_.data(), &required, &shape))) {
                convertPointerShape(shape, shape_.data(), cursor_.image);
                changed = true;
            }
        }
        return changed;
    }

    std::shared_ptr<GraphicsDevice> device_;
    DisplayInfo display_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11ShaderResourceView> view_;
    CursorState cursor_;
    std::vector<uint8_t> shape_;
    Size size_;
    int rotation_ = 0;
    bool held_ = false;
    Ticks retryAt_ = 0;
};

}  // namespace

std::unique_ptr<CaptureSource> createDuplicationSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo& display) {
    return std::make_unique<DuplicationSource>(std::move(device), display);
}

}  // namespace pc

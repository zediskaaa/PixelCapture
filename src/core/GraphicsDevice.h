#pragma once

#include "Types.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <memory>

struct AVBufferRef;

namespace pc {

// Direct3D 11 device shared by capture, compositing, preview and the hardware encoder.
class GraphicsDevice {
public:
    // Without an adapter LUID the system default adapter is used. Falls back to WARP.
    static std::shared_ptr<GraphicsDevice> create(std::optional<LUID> adapter = std::nullopt);
    // Device on the first adapter of the given PCI vendor, or null.
    static std::shared_ptr<GraphicsDevice> createForVendor(UINT vendorId);
    ~GraphicsDevice();
    GraphicsDevice(const GraphicsDevice&) = delete;
    GraphicsDevice& operator=(const GraphicsDevice&) = delete;

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    ID3D11Multithread* lock() const { return multithread_.Get(); }
    IDXGIAdapter1* adapter() const { return adapter_.Get(); }
    const std::string& adapterName() const { return name_; }
    UINT vendorId() const { return vendor_; }
    LUID luid() const { return luid_; }
    bool software() const { return software_; }

    // FFmpeg device context wrapping this device. Owned by the GraphicsDevice.
    AVBufferRef* ffmpegDevice();
    // Local video memory this process currently uses, in bytes.
    uint64_t videoMemoryUsage() const;

private:
    GraphicsDevice() = default;
    static std::shared_ptr<GraphicsDevice> createOn(IDXGIAdapter1* adapter, bool warp);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Multithread> multithread_;
    ComPtr<IDXGIAdapter1> adapter_;
    std::string name_;
    UINT vendor_ = 0;
    LUID luid_{};
    bool software_ = false;
    AVBufferRef* ffmpeg_ = nullptr;
};

class DeviceLock {
public:
    explicit DeviceLock(const GraphicsDevice& d) : lock_(d.lock()) { lock_->Enter(); }
    ~DeviceLock() { lock_->Leave(); }
    DeviceLock(const DeviceLock&) = delete;
    DeviceLock& operator=(const DeviceLock&) = delete;
private:
    ID3D11Multithread* lock_;
};

inline constexpr UINT kVendorNvidia = 0x10DE;
inline constexpr UINT kVendorAmd = 0x1002;
inline constexpr UINT kVendorIntel = 0x8086;

}  // namespace pc

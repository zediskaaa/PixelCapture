#pragma once

#include "GraphicsDevice.h"
#include "Sources.h"

#include <memory>

namespace pc {

struct CursorImage {
    int width = 0;
    int height = 0;
    bool usesXor = false;           // see PS_CursorXor for the meaning of alpha
    std::vector<uint32_t> pixels;   // BGRA; premultiplied when !usesXor
    uint64_t version = 0;
};

struct CursorState {
    bool visible = false;
    int x = 0;  // top-left corner in source pixels
    int y = 0;
    CursorImage image;
};

// Converts a DXGI pointer shape to the representation the compositor draws.
void convertPointerShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info, const uint8_t* data, CursorImage& out);


// A display or window delivering frames as Direct3D 11 textures. Used from the capture thread only.
class CaptureSource {
public:
    enum class Poll { NoChange, CursorChanged, NewFrame, Closed };
    virtual ~CaptureSource() = default;

    // Picks up the newest desktop image without blocking.
    virtual Poll poll() = 0;
    Ticks arrivedAt() const { return arrivedAt_; }  // when the newest picture became available
    virtual ID3D11ShaderResourceView* texture() const = 0;  // null until the first frame
    virtual Size size() const = 0;                          // upright size of the content
    virtual int rotation() const { return 0; }
    virtual const CursorState* cursor() const { return nullptr; }  // null: already in the picture
    // Desktop coordinates of the content's top-left corner.
    virtual POINT origin() const = 0;
    virtual const char* methodName() const = 0;
    bool hdr() const { return hdr_; }
    float sdrWhiteNits() const { return sdrWhite_; }

protected:
    Ticks arrivedAt_ = 0;
    bool hdr_ = false;
    float sdrWhite_ = 80.0f;
};

std::unique_ptr<CaptureSource> createDuplicationSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo& display);
std::unique_ptr<CaptureSource> createGraphicsCaptureSource(std::shared_ptr<GraphicsDevice> device, const DisplayInfo* display,
                                                           HWND window, bool captureCursor);
bool graphicsCaptureSupported();
// Windows 11 can hide the coloured frame Windows draws around a captured display or window.
bool graphicsCaptureBorderOptional();

}  // namespace pc

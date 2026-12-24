#pragma once

#include "CaptureSource.h"
#include "GraphicsDevice.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <array>
#include <map>

struct AVFrame;

namespace pc {

struct SourceView {
    ID3D11ShaderResourceView* texture = nullptr;
    Size size;               // upright size of the whole source
    int rotation = 0;
    bool hdr = false;
    float sdrWhiteNits = 80.0f;
    Rect crop;               // part of the source to show, upright pixels
};

struct ClickMark {
    float x, y;              // source pixels, relative to the crop
    float age;               // 0..1
    bool right;
};

// Draws the output picture on the GPU and converts it to the encoder's pixel layout.
class Compositor {
public:
    Compositor(std::shared_ptr<GraphicsDevice> device, Size output);

    Size outputSize() const { return output_; }

    // Clears the canvas and draws the source. Pixels are copied one to one whenever the sizes match.
    void drawSource(const SourceView& source);
    // Area of the canvas covered by the source, set by drawSource().
    Rect contentRect() const { return content_; }
    void drawCursorHighlight(float x, float y);
    void drawClick(const ClickMark& mark);
    void drawCursor(const CursorState& cursor, const Rect& crop);
    void drawWebcam(ID3D11ShaderResourceView* picture, Size pictureSize, const WebcamConfig& config);

    // GPU conversion into an NV12 encoder texture.
    void convertToNv12(ID3D11Texture2D* target, unsigned slice);

    // CPU readback, a few pictures deep so the GPU never has to wait. `format` is one of the software
    // layouts an EncoderPlan can ask for.
    void beginReadback(AVPixelFormat format, int64_t pts);
    bool readbackPending() const { return stagingUsed_ > 0; }
    bool readbackFull() const { return stagingUsed_ == int(staging_.size()); }
    // Copies the oldest pending picture into `frame` (already allocated) and returns its pts.
    int64_t finishReadback(AVFrame* frame);

    void drawPreview(ID3D11RenderTargetView* target, Size targetSize);
    // Tightly packed BGRA copy of the canvas.
    std::vector<uint8_t> snapshot();
    ID3D11Texture2D* canvas() const { return canvas_.Get(); }
    ID3D11ShaderResourceView* canvasView() const { return canvasSrv_.Get(); }

private:
    struct Constants {
        float rect[4];
        float params[4];
        float color[4];
        int crop[4];
        int info[4];
    };
    struct Target {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        Size size;
    };
    struct Staging {
        std::array<ComPtr<ID3D11Texture2D>, 3> planes;
        int64_t pts = 0;
    };

    Target makeTarget(Size size, DXGI_FORMAT format, bool sampled) const;
    void draw(ID3D11PixelShader* shader, std::initializer_list<ID3D11RenderTargetView*> targets, const Rect& viewport,
              std::initializer_list<ID3D11ShaderResourceView*> inputs, const Constants& constants, bool quad = false, bool blend = false);
    // Constants with `rect` set to the given canvas pixels.
    Constants quadConstants(float x, float y, float w, float h) const;
    void prepareReadback(AVPixelFormat format);

    std::shared_ptr<GraphicsDevice> device_;
    Size output_;
    Rect content_;
    float scaleX_ = 1, scaleY_ = 1;
    Rect crop_;

    ComPtr<ID3D11VertexShader> vsFull_, vsQuad_;
    ComPtr<ID3D11PixelShader> psCopy_, psScaleH_, psScaleV_, psCursorAlpha_, psCursorXor_, psCircle_, psWebcam_, psY_, psUv420_,
        psUV420Planar_, psYuv444_, psGbr_, psPreview_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11RasterizerState> raster_;

    ComPtr<ID3D11Texture2D> canvas_;
    ComPtr<ID3D11RenderTargetView> canvasRtv_;
    ComPtr<ID3D11ShaderResourceView> canvasSrv_;
    Target scaled_;
    Target webcamRows_, webcamScaled_;
    Target underCursor_;

    ComPtr<ID3D11Texture2D> cursorTexture_;
    ComPtr<ID3D11ShaderResourceView> cursorSrv_;
    uint64_t cursorVersion_ = 0;

    struct Nv12Views { ComPtr<ID3D11RenderTargetView> y, uv; };
    std::map<std::pair<ID3D11Texture2D*, unsigned>, Nv12Views> nv12Views_;

    AVPixelFormat readbackFormat_ = AV_PIX_FMT_NONE;
    int planeCount_ = 0;
    std::array<Target, 3> planes_;
    std::array<Staging, 3> staging_;
    int stagingHead_ = 0;
    int stagingUsed_ = 0;
};

}  // namespace pc

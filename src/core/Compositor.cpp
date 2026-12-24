#include "Compositor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
}

// Bytecode generated from src/shaders/pixelcapture.hlsl at build time.
#include "shaders/PS_Circle.h"
#include "shaders/PS_Copy.h"
#include "shaders/PS_CursorAlpha.h"
#include "shaders/PS_CursorXor.h"
#include "shaders/PS_Gbr.h"
#include "shaders/PS_Preview.h"
#include "shaders/PS_ScaleH.h"
#include "shaders/PS_ScaleV.h"
#include "shaders/PS_UV420.h"
#include "shaders/PS_U_V420.h"
#include "shaders/PS_Webcam.h"
#include "shaders/PS_Y.h"
#include "shaders/PS_Yuv444.h"
#include "shaders/VS_Fullscreen.h"
#include "shaders/VS_Quad.h"

namespace pc {
namespace {

template <size_t N>
ComPtr<ID3D11PixelShader> pixelShader(ID3D11Device* device, const BYTE (&code)[N]) {
    ComPtr<ID3D11PixelShader> shader;
    checkHr(device->CreatePixelShader(code, N, nullptr, &shader), "Pixel shader");
    return shader;
}

template <size_t N>
ComPtr<ID3D11VertexShader> vertexShader(ID3D11Device* device, const BYTE (&code)[N]) {
    ComPtr<ID3D11VertexShader> shader;
    checkHr(device->CreateVertexShader(code, N, nullptr, &shader), "Vertex shader");
    return shader;
}

}  // namespace

Compositor::Compositor(std::shared_ptr<GraphicsDevice> device, Size output) : device_(std::move(device)), output_(output) {
    auto* d = device_->device();
    vsFull_ = vertexShader(d, g_VS_Fullscreen);
    vsQuad_ = vertexShader(d, g_VS_Quad);
    psCopy_ = pixelShader(d, g_PS_Copy);
    psScaleH_ = pixelShader(d, g_PS_ScaleH);
    psScaleV_ = pixelShader(d, g_PS_ScaleV);
    psCursorAlpha_ = pixelShader(d, g_PS_CursorAlpha);
    psCursorXor_ = pixelShader(d, g_PS_CursorXor);
    psCircle_ = pixelShader(d, g_PS_Circle);
    psWebcam_ = pixelShader(d, g_PS_Webcam);
    psY_ = pixelShader(d, g_PS_Y);
    psUv420_ = pixelShader(d, g_PS_UV420);
    psUV420Planar_ = pixelShader(d, g_PS_U_V420);
    psYuv444_ = pixelShader(d, g_PS_Yuv444);
    psGbr_ = pixelShader(d, g_PS_Gbr);
    psPreview_ = pixelShader(d, g_PS_Preview);

    D3D11_BUFFER_DESC cb{sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
    checkHr(d->CreateBuffer(&cb, nullptr, &constants_), "Constant buffer");

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    checkHr(d->CreateSamplerState(&sampler, &sampler_), "Sampler");

    D3D11_BLEND_DESC blend{};
    auto& rt = blend.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    checkHr(d->CreateBlendState(&blend, &blend_), "Blend state");

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    checkHr(d->CreateRasterizerState(&raster, &raster_), "Rasterizer state");

    const auto target = makeTarget(output_, DXGI_FORMAT_B8G8R8A8_UNORM, true);
    canvas_ = target.texture;
    canvasRtv_ = target.rtv;
    canvasSrv_ = target.srv;
}

Compositor::Target Compositor::makeTarget(Size size, DXGI_FORMAT format, bool sampled) const {
    Target t;
    t.size = size;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(size.width);
    desc.Height = UINT(size.height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | (sampled ? D3D11_BIND_SHADER_RESOURCE : 0);
    checkHr(device_->device()->CreateTexture2D(&desc, nullptr, &t.texture), "Render texture");
    checkHr(device_->device()->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv), "Render target");
    if (sampled) checkHr(device_->device()->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv), "Shader view");
    return t;
}

Compositor::Constants Compositor::quadConstants(float x, float y, float w, float h) const {
    Constants c{};
    c.rect[0] = x / output_.width * 2 - 1;
    c.rect[1] = 1 - y / output_.height * 2;
    c.rect[2] = (x + w) / output_.width * 2 - 1;
    c.rect[3] = 1 - (y + h) / output_.height * 2;
    return c;
}

void Compositor::draw(ID3D11PixelShader* shader, std::initializer_list<ID3D11RenderTargetView*> targets, const Rect& viewport,
                      std::initializer_list<ID3D11ShaderResourceView*> inputs, const Constants& constants, bool quad, bool blend) {
    auto* ctx = device_->context();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    std::memcpy(mapped.pData, &constants, sizeof constants);
    ctx->Unmap(constants_.Get(), 0);

    const D3D11_VIEWPORT vp{float(viewport.x), float(viewport.y), float(viewport.width), float(viewport.height), 0, 1};
    ID3D11Buffer* cb = constants_.Get();
    ID3D11SamplerState* sampler = sampler_.Get();
    ctx->OMSetRenderTargets(UINT(targets.size()), targets.begin(), nullptr);
    ctx->OMSetBlendState(blend ? blend_.Get() : nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(quad ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(quad ? vsQuad_.Get() : vsFull_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetShader(shader, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &sampler);
    ctx->PSSetShaderResources(0, UINT(inputs.size()), inputs.begin());
    ctx->Draw(quad ? 4 : 3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

void Compositor::drawSource(const SourceView& s) {
    DeviceLock lock(*device_);
    const float black[] = {0, 0, 0, 1};
    device_->context()->ClearRenderTargetView(canvasRtv_.Get(), black);
    if (!s.texture || s.crop.empty()) return;

    crop_ = s.crop;
    // One pixel of difference comes from the even size 4:2:0 needs: cut it off instead of resampling.
    const int dx = s.crop.width - output_.width, dy = s.crop.height - output_.height;
    if (dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1)
        content_ = {0, 0, s.crop.width, s.crop.height};
    else
        content_ = fitRect({s.crop.width, s.crop.height}, output_, true);
    scaleX_ = float(content_.width) / float(s.crop.width);
    scaleY_ = float(content_.height) / float(s.crop.height);

    Constants c{};
    c.crop[0] = s.crop.x;
    c.crop[1] = s.crop.y;
    c.crop[2] = s.crop.width;
    c.crop[3] = s.crop.height;
    c.info[0] = s.rotation;
    c.info[1] = s.hdr ? 1 : 0;
    c.info[2] = s.size.width;
    c.info[3] = s.size.height;
    c.params[3] = 80.0f / std::max(s.sdrWhiteNits, 1.0f);

    if (content_.width == s.crop.width && content_.height == s.crop.height) {
        c.params[0] = float(content_.x);
        c.params[1] = float(content_.y);
        draw(psCopy_.Get(), {canvasRtv_.Get()}, content_, {s.texture}, c);
        return;
    }
    // Twice or three times the size: no filter can add detail, it would only soften the text.
    const bool whole = content_.width % s.crop.width == 0 && content_.height % s.crop.height == 0 &&
                       content_.width / s.crop.width == content_.height / s.crop.height;
    c.color[0] = whole ? 1.0f : 0.0f;
    const Size middle{content_.width, s.crop.height};
    if (!(scaled_.size == middle)) scaled_ = makeTarget(middle, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    c.params[0] = 0;
    c.params[1] = 1.0f / scaleX_;
    draw(psScaleH_.Get(), {scaled_.rtv.Get()}, {0, 0, middle.width, middle.height}, {s.texture}, c);
    c.params[0] = float(content_.y);
    c.params[1] = 1.0f / scaleY_;
    c.params[2] = float(content_.x);
    draw(psScaleV_.Get(), {canvasRtv_.Get()}, content_, {scaled_.srv.Get()}, c);
}

void Compositor::drawCursorHighlight(float x, float y) {
    DeviceLock lock(*device_);
    const float unit = std::max(1.0f, output_.height / 1080.0f);
    const float radius = 26 * unit, half = radius + 2;
    auto c = quadConstants(content_.x + x * scaleX_ - half, content_.y + y * scaleY_ - half, half * 2, half * 2);
    c.params[0] = radius;
    c.params[2] = half;
    const float yellow[] = {1.0f, 0.82f, 0.2f, 0.38f};
    std::copy_n(yellow, 4, c.color);
    draw(psCircle_.Get(), {canvasRtv_.Get()}, {0, 0, output_.width, output_.height}, {}, c, true, true);
}

void Compositor::drawClick(const ClickMark& m) {
    DeviceLock lock(*device_);
    const float unit = std::max(1.0f, output_.height / 1080.0f);
    const float radius = (10 + 24 * m.age) * unit, half = radius + 2;
    auto c = quadConstants(content_.x + m.x * scaleX_ - half, content_.y + m.y * scaleY_ - half, half * 2, half * 2);
    c.params[0] = radius;
    c.params[1] = radius - 3.5f * unit;
    c.params[2] = half;
    const float left[] = {0.55f, 0.42f, 0.96f}, right[] = {0.98f, 0.45f, 0.35f};
    std::copy_n(m.right ? right : left, 3, c.color);
    c.color[3] = 1 - m.age;
    draw(psCircle_.Get(), {canvasRtv_.Get()}, {0, 0, output_.width, output_.height}, {}, c, true, true);
}

void Compositor::drawCursor(const CursorState& cursor, const Rect& crop) {
    const auto& image = cursor.image;
    if (!cursor.visible || image.pixels.empty()) return;
    DeviceLock lock(*device_);
    if (image.version != cursorVersion_ || !cursorSrv_) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(image.width);
        desc.Height = UINT(image.height);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{image.pixels.data(), UINT(image.width * 4), 0};
        if (FAILED(device_->device()->CreateTexture2D(&desc, &data, cursorTexture_.ReleaseAndGetAddressOf())) ||
            FAILED(device_->device()->CreateShaderResourceView(cursorTexture_.Get(), nullptr, cursorSrv_.ReleaseAndGetAddressOf())))
            return;
        cursorVersion_ = image.version;
    }
    const float x = content_.x + (cursor.x - crop.x) * scaleX_, y = content_.y + (cursor.y - crop.y) * scaleY_;
    const auto c = quadConstants(x, y, image.width * scaleX_, image.height * scaleY_);
    const Rect full{0, 0, output_.width, output_.height};
    if (!image.usesXor) {
        draw(psCursorAlpha_.Get(), {canvasRtv_.Get()}, full, {cursorSrv_.Get()}, c, true, true);
        return;
    }
    if (!(underCursor_.size == output_)) underCursor_ = makeTarget(output_, DXGI_FORMAT_B8G8R8A8_UNORM, true);
    const int left = std::clamp(int(x) - 1, 0, output_.width), top = std::clamp(int(y) - 1, 0, output_.height);
    const int right = std::clamp(int(std::ceil(x + image.width * scaleX_)) + 1, 0, output_.width);
    const int bottom = std::clamp(int(std::ceil(y + image.height * scaleY_)) + 1, 0, output_.height);
    if (right <= left || bottom <= top) return;
    const D3D11_BOX box{UINT(left), UINT(top), 0, UINT(right), UINT(bottom), 1};
    device_->context()->CopySubresourceRegion(underCursor_.texture.Get(), 0, box.left, box.top, 0, canvas_.Get(), 0, &box);
    draw(psCursorXor_.Get(), {canvasRtv_.Get()}, full, {cursorSrv_.Get(), underCursor_.srv.Get()}, c, true, false);
}

void Compositor::drawWebcam(ID3D11ShaderResourceView* picture, Size size, const WebcamConfig& config) {
    if (!picture || size.empty()) return;
    DeviceLock lock(*device_);
    const float w = std::round(output_.width * std::clamp(config.size, 0.05f, 1.0f));
    const float h = std::min(std::round(w * size.height / size.width), float(output_.height));
    const float x = std::round((output_.width - w) * std::clamp(config.x, 0.0f, 1.0f));
    const float y = std::round((output_.height - h) * std::clamp(config.y, 0.0f, 1.0f));
    // The same filter as for the recording itself. Plain texture sampling would soften the face.
    const Size shown{std::max(int(w), 1), std::max(int(h), 1)};
    if (!(shown == size)) {
        const Size middle{shown.width, size.height};
        if (!(webcamRows_.size == middle)) webcamRows_ = makeTarget(middle, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        if (!(webcamScaled_.size == shown)) webcamScaled_ = makeTarget(shown, DXGI_FORMAT_B8G8R8A8_UNORM, true);
        Constants s{};
        s.crop[2] = s.info[2] = size.width;
        s.crop[3] = s.info[3] = size.height;
        s.params[1] = float(size.width) / float(shown.width);
        draw(psScaleH_.Get(), {webcamRows_.rtv.Get()}, {0, 0, middle.width, middle.height}, {picture}, s);
        s.params[1] = float(size.height) / float(shown.height);
        draw(psScaleV_.Get(), {webcamScaled_.rtv.Get()}, {0, 0, shown.width, shown.height}, {webcamRows_.srv.Get()}, s);
        picture = webcamScaled_.srv.Get();
    }
    auto c = quadConstants(x, y, w, h);
    c.params[0] = w;
    c.params[1] = h;
    c.params[2] = std::min(w, h) * 0.06f;
    c.color[2] = c.color[3] = 1;
    draw(psWebcam_.Get(), {canvasRtv_.Get()}, {0, 0, output_.width, output_.height}, {picture}, c, true, true);
}

void Compositor::convertToNv12(ID3D11Texture2D* target, unsigned slice) {
    DeviceLock lock(*device_);
    auto& views = nv12Views_[{target, slice}];
    if (!views.y) {
        D3D11_TEXTURE2D_DESC desc{};
        target->GetDesc(&desc);
        D3D11_RENDER_TARGET_VIEW_DESC rtv{};
        rtv.ViewDimension = desc.ArraySize > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DARRAY : D3D11_RTV_DIMENSION_TEXTURE2D;
        if (desc.ArraySize > 1) {
            rtv.Texture2DArray.FirstArraySlice = slice;
            rtv.Texture2DArray.ArraySize = 1;
        }
        rtv.Format = DXGI_FORMAT_R8_UNORM;
        checkHr(device_->device()->CreateRenderTargetView(target, &rtv, &views.y), "NV12 luma target");
        rtv.Format = DXGI_FORMAT_R8G8_UNORM;
        checkHr(device_->device()->CreateRenderTargetView(target, &rtv, &views.uv), "NV12 chroma target");
    }
    const Constants c{};
    draw(psY_.Get(), {views.y.Get()}, {0, 0, output_.width, output_.height}, {canvasSrv_.Get()}, c);
    draw(psUv420_.Get(), {views.uv.Get()}, {0, 0, output_.width / 2, output_.height / 2}, {canvasSrv_.Get()}, c);
}

void Compositor::prepareReadback(AVPixelFormat format) {
    if (readbackFormat_ == format) return;
    readbackFormat_ = format;
    const Size half{output_.width / 2, output_.height / 2};
    std::array<Size, 3> sizes{output_, output_, output_};
    DXGI_FORMAT formats[3] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM};
    planeCount_ = 3;
    if (format == AV_PIX_FMT_BGR0) {
        planeCount_ = 1;
        formats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (format == AV_PIX_FMT_NV12) {
        planeCount_ = 2;
        sizes[1] = half;
        formats[1] = DXGI_FORMAT_R8G8_UNORM;
    } else if (format == AV_PIX_FMT_YUV420P) {
        sizes[1] = sizes[2] = half;
    }
    for (int i = 0; i < planeCount_; ++i) {
        if (format != AV_PIX_FMT_BGR0) planes_[i] = makeTarget(sizes[i], formats[i], false);
        planes_[i].size = sizes[i];
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(sizes[i].width);
        desc.Height = UINT(sizes[i].height);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = formats[i];
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& s : staging_)
            checkHr(device_->device()->CreateTexture2D(&desc, nullptr, s.planes[i].ReleaseAndGetAddressOf()), "Staging texture");
    }
    stagingHead_ = stagingUsed_ = 0;
}

void Compositor::beginReadback(AVPixelFormat format, int64_t pts) {
    DeviceLock lock(*device_);
    prepareReadback(format);
    const Constants c{};
    const Rect full{0, 0, output_.width, output_.height}, half{0, 0, output_.width / 2, output_.height / 2};
    auto& [y, u, v] = planes_;
    auto* canvas = canvasSrv_.Get();
    switch (format) {
        case AV_PIX_FMT_BGR0: break;
        case AV_PIX_FMT_NV12:
            draw(psY_.Get(), {y.rtv.Get()}, full, {canvas}, c);
            draw(psUv420_.Get(), {u.rtv.Get()}, half, {canvas}, c);
            break;
        case AV_PIX_FMT_YUV420P:
            draw(psY_.Get(), {y.rtv.Get()}, full, {canvas}, c);
            draw(psUV420Planar_.Get(), {u.rtv.Get(), v.rtv.Get()}, half, {canvas}, c);
            break;
        case AV_PIX_FMT_YUV444P: draw(psYuv444_.Get(), {y.rtv.Get(), u.rtv.Get(), v.rtv.Get()}, full, {canvas}, c); break;
        case AV_PIX_FMT_GBRP: draw(psGbr_.Get(), {y.rtv.Get(), u.rtv.Get(), v.rtv.Get()}, full, {canvas}, c); break;
        default: throw Error("Unsupported readback format");
    }
    auto& slot = staging_[size_t(stagingHead_ + stagingUsed_) % staging_.size()];
    for (int i = 0; i < planeCount_; ++i)
        device_->context()->CopyResource(slot.planes[i].Get(), format == AV_PIX_FMT_BGR0 ? canvas_.Get() : planes_[i].texture.Get());
    slot.pts = pts;
    ++stagingUsed_;
    device_->context()->Flush();
}

int64_t Compositor::finishReadback(AVFrame* frame) {
    auto& slot = staging_[size_t(stagingHead_)];
    for (int i = 0; i < planeCount_; ++i) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        {
            DeviceLock lock(*device_);
            checkHr(device_->context()->Map(slot.planes[i].Get(), 0, D3D11_MAP_READ, 0, &mapped), "Frame readback");
        }
        const int bytes = av_image_get_linesize(AVPixelFormat(frame->format), frame->width, i);
        av_image_copy_plane(frame->data[i], frame->linesize[i], static_cast<const uint8_t*>(mapped.pData), int(mapped.RowPitch), bytes,
                            planes_[i].size.height);
        DeviceLock lock(*device_);
        device_->context()->Unmap(slot.planes[i].Get(), 0);
    }
    stagingHead_ = (stagingHead_ + 1) % int(staging_.size());
    --stagingUsed_;
    return slot.pts;
}

void Compositor::drawPreview(ID3D11RenderTargetView* target, Size size) {
    DeviceLock lock(*device_);
    const float background[] = {0.043f, 0.039f, 0.059f, 1};
    device_->context()->ClearRenderTargetView(target, background);
    draw(psPreview_.Get(), {target}, fitRect(output_, size, true), {canvasSrv_.Get()}, Constants{});
}

std::vector<uint8_t> Compositor::snapshot() {
    D3D11_TEXTURE2D_DESC desc{};
    canvas_->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    checkHr(device_->device()->CreateTexture2D(&desc, nullptr, &staging), "Snapshot texture");
    DeviceLock lock(*device_);
    device_->context()->CopyResource(staging.Get(), canvas_.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    checkHr(device_->context()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Snapshot readback");
    const size_t row = size_t(output_.width) * 4;
    std::vector<uint8_t> pixels(row * output_.height);
    for (int y = 0; y < output_.height; ++y)
        std::memcpy(pixels.data() + row * y, static_cast<const uint8_t*>(mapped.pData) + size_t(mapped.RowPitch) * y, row);
    device_->context()->Unmap(staging.Get(), 0);
    return pixels;
}

}  // namespace pc

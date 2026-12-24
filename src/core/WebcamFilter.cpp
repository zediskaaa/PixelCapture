#include "WebcamFilter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "shaders/PS_CameraClean.h"
#include "shaders/PS_CameraColor.h"
#include "shaders/PS_CameraLook.h"
#include "shaders/VS_Fullscreen.h"

namespace pc {

float GrainMeter::add(const uint8_t* luma, Size size) {
    constexpr int kTiles = 8, kStep = 6;
    std::vector<uint8_t> now;
    now.reserve(size_t(size.width / kStep + 1) * (size.height / kStep + 1));
    for (int y = kStep / 2; y < size.height; y += kStep)
        for (int x = kStep / 2; x < size.width; x += kStep) now.push_back(luma[size_t(y) * size.width + x]);
    if (size == size_ && last_.size() == now.size()) {
        double sum[kTiles * kTiles] = {};
        int count[kTiles * kTiles] = {};
        size_t i = 0;
        for (int y = kStep / 2; y < size.height; y += kStep)
            for (int x = kStep / 2; x < size.width; x += kStep, ++i) {
                if (now[i] < 6 || now[i] > 249) continue;  // clipped pixels show no grain
                const int tile = y * kTiles / size.height * kTiles + x * kTiles / size.width;
                sum[tile] += std::abs(int(now[i]) - int(last_[i]));
                ++count[tile];
            }
        std::vector<double> means;
        for (int t = 0; t < kTiles * kTiles; ++t)
            if (count[t] > 50) means.push_back(sum[t] / count[t]);
        if (!means.empty()) {
            const auto quarter = means.begin() + ptrdiff_t(means.size() / 4);
            std::nth_element(means.begin(), quarter, means.end());
            // Mean absolute difference of two pictures to the standard deviation of one.
            const float found = float(*quarter * 1.2533 / 1.4142);
            grain_ = grain_ > 0 ? grain_ + (found - grain_) * 0.1f : found;
        }
    }
    last_ = std::move(now);
    size_ = size;
    return grain_;
}

WebcamFilter::WebcamFilter(std::shared_ptr<GraphicsDevice> device) : device_(std::move(device)) {
    auto* d = device_->device();
    checkHr(d->CreateVertexShader(g_VS_Fullscreen, sizeof g_VS_Fullscreen, nullptr, &vertex_), "Vertex shader");
    checkHr(d->CreatePixelShader(g_PS_CameraColor, sizeof g_PS_CameraColor, nullptr, &color_), "Pixel shader");
    checkHr(d->CreatePixelShader(g_PS_CameraClean, sizeof g_PS_CameraClean, nullptr, &clean_), "Pixel shader");
    checkHr(d->CreatePixelShader(g_PS_CameraLook, sizeof g_PS_CameraLook, nullptr, &look_), "Pixel shader");
    // The shaders share one constant buffer layout of five four-component rows; gParams is the second.
    const D3D11_BUFFER_DESC cb{80, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
    checkHr(d->CreateBuffer(&cb, nullptr, &constants_), "Constant buffer");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    checkHr(d->CreateSamplerState(&sampler, &sampler_), "Sampler");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    checkHr(d->CreateRasterizerState(&raster, &raster_), "Rasterizer state");
}

WebcamFilter::Target WebcamFilter::makeTarget(Size size, DXGI_FORMAT format) const {
    Target t;
    t.size = size;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(size.width);
    desc.Height = UINT(size.height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    checkHr(device_->device()->CreateTexture2D(&desc, nullptr, &t.texture), "Camera texture");
    checkHr(device_->device()->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv), "Camera target");
    checkHr(device_->device()->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv), "Camera view");
    return t;
}

void WebcamFilter::draw(ID3D11PixelShader* shader, const Target& target, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float x, float y, float z) {
    auto* ctx = device_->context();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    float values[20] = {};
    values[4] = x;
    values[5] = y;
    values[6] = z;
    std::memcpy(mapped.pData, values, sizeof values);
    ctx->Unmap(constants_.Get(), 0);
    const D3D11_VIEWPORT vp{0, 0, float(target.size.width), float(target.size.height), 0, 1};
    ID3D11Buffer* cb = constants_.Get();
    ID3D11RenderTargetView* rtv = target.rtv.Get();
    ID3D11ShaderResourceView* inputs[] = {a, b};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vertex_.Get(), nullptr, 0);
    ctx->PSSetShader(shader, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* sampler = sampler_.Get();
    ctx->PSSetSamplers(0, 1, &sampler);
    ctx->PSSetShaderResources(0, 2, inputs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

ID3D11ShaderResourceView* WebcamFilter::convert(ID3D11ShaderResourceView* y, ID3D11ShaderResourceView* uv, Size size, bool fullRange, bool bt709) {
    DeviceLock lock(*device_);
    if (!(rgb_.size == size)) rgb_ = makeTarget(size, DXGI_FORMAT_B8G8R8A8_UNORM);
    draw(color_.Get(), rgb_, y, uv, fullRange ? 1.0f : 0.0f, bt709 ? 1.0f : 0.0f);
    return rgb_.srv.Get();
}

ID3D11ShaderResourceView* WebcamFilter::apply(ID3D11ShaderResourceView* input, Size size, float clarity, float brightness, float grain) {
    clarity = std::clamp(clarity, 0.0f, 1.0f);
    brightness = std::clamp(brightness, -1.0f, 1.0f);
    if (clarity < 0.005f && std::abs(brightness) < 0.005f) {
        hasHistory_ = false;
        return input;
    }
    DeviceLock lock(*device_);
    if (!(size == out_.size)) {
        // Ten bits, so that averaging does not get stuck on the steps between eight-bit values.
        for (auto& h : history_) h = makeTarget(size, DXGI_FORMAT_R10G10B10A2_UNORM);
        out_ = makeTarget(size, DXGI_FORMAT_B8G8R8A8_UNORM);
        hasHistory_ = false;
    }
    const float level = std::clamp(grain, 0.5f, 8.0f) / 255;
    ID3D11ShaderResourceView* cleaned = input;
    if (clarity >= 0.005f) {
        const int next = 1 - newest_;
        draw(clean_.Get(), history_[next], input, history_[newest_].srv.Get(), hasHistory_ ? 1.0f : 0.0f, level,
             1 - 0.7f * std::min(clarity * 2, 1.0f));
        newest_ = next;
        hasHistory_ = true;
        cleaned = history_[next].srv.Get();
    } else {
        hasHistory_ = false;
    }
    draw(look_.Get(), out_, cleaned, nullptr, clarity, std::exp2(-brightness), level * 0.6f);
    return out_.srv.Get();
}

}  // namespace pc

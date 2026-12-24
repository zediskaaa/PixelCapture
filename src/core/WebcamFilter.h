#pragma once

#include "GraphicsDevice.h"

namespace pc {

// Measures the noise of a camera from the changes between pictures. Movement in up to three quarters
// of the picture does not disturb it.
class GrainMeter {
public:
    // `luma` has one byte per pixel and no padding. Returns the smoothed estimate in 8-bit levels.
    float add(const uint8_t* luma, Size size);

private:
    std::vector<uint8_t> last_;
    Size size_;
    float grain_ = 0;
};

// Converts camera pictures to RGB and cleans them up on the GPU with plain image processing: averages the grain of still
// areas over time, brings out edges and adjusts the brightness.
class WebcamFilter {
public:
    explicit WebcamFilter(std::shared_ptr<GraphicsDevice> device);

    // `y` holds the brightness of every pixel, `uv` the colour of every second one in both directions.
    ID3D11ShaderResourceView* convert(ID3D11ShaderResourceView* y, ID3D11ShaderResourceView* uv, Size size, bool fullRange, bool bt709);
    // clarity 0..1, brightness -1..1. Returns `input` itself when both are 0. `grain` is the standard
    // deviation of the camera's noise in 8-bit levels, see GrainMeter.
    ID3D11ShaderResourceView* apply(ID3D11ShaderResourceView* input, Size size, float clarity, float brightness, float grain);

private:
    struct Target {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        Size size;
    };
    Target makeTarget(Size size, DXGI_FORMAT format) const;
    void draw(ID3D11PixelShader* shader, const Target& target, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float x, float y, float z = 0);

    std::shared_ptr<GraphicsDevice> device_;
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> color_, clean_, look_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11RasterizerState> raster_;
    Target rgb_, history_[2], out_;
    int newest_ = 0;
    bool hasHistory_ = false;
};

}  // namespace pc

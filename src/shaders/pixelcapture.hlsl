// All drawing works on 8-bit sRGB-encoded values: that is what the desktop is composed in and what
// the encoder must reproduce, so nothing here linearises the picture except HDR input.

cbuffer Constants : register(b0) {
    float4 gRect;    // quad in clip space: left, top, right, bottom
    float4 gParams;  // pass specific
    float4 gColor;
    int4 gCrop;      // x, y, width, height of the used part of the source (upright pixels)
    int4 gInfo;      // rotation (0..3 quarter turns), hdr flag, upright width, upright height
};

Texture2D gTex : register(t0);
Texture2D gTex2 : register(t1);
SamplerState gLinear : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VS_Fullscreen(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

VSOut VS_Quad(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2(id & 1, id >> 1);
    o.pos = float4(lerp(gRect.x, gRect.z, o.uv.x), lerp(gRect.y, gRect.w, o.uv.y), 0, 1);
    return o;
}

float3 LinearToSrgb(float3 c) {
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055;
}

// Reads one upright source pixel, undoing display rotation and mapping HDR to SDR.
float4 Fetch(int2 p) {
    p = clamp(p, int2(0, 0), gCrop.zw - 1) + gCrop.xy;
    p = clamp(p, int2(0, 0), gInfo.zw - 1);
    int2 raw = p;
    if (gInfo.x == 1) raw = int2(p.y, gInfo.z - 1 - p.x);
    else if (gInfo.x == 2) raw = gInfo.zw - 1 - p;
    else if (gInfo.x == 3) raw = int2(gInfo.w - 1 - p.y, p.x);
    float4 c = gTex.Load(int3(raw, 0));
    // scRGB: 1.0 is 80 nits. SDR white maps to exactly 1.0, so SDR content is unchanged and
    // only highlights brighter than SDR white clip.
    if (gInfo.y != 0) c.rgb = LinearToSrgb(saturate(c.rgb * gParams.w));
    return float4(c.rgb, 1);
}

float4 PS_Copy(VSOut i) : SV_Target {
    return Fetch(int2(i.pos.xy) - int2(gParams.xy));
}

// Catmull-Rom kernel, widened when minifying so that downscaled text does not alias.
float Cubic(float x) {
    x = abs(x);
    if (x < 1) return (1.5 * x - 2.5) * x * x + 1;
    if (x < 2) return ((-0.5 * x + 2.5) * x - 4) * x + 2;
    return 0;
}

// gParams: x = destination offset, y = source pixels per destination pixel
// gColor.x > 0: whole-number enlargement. Repeating pixels keeps text edges perfectly sharp.
float4 PS_ScaleH(VSOut i) : SV_Target {
    float ratio = gParams.y;
    if (gColor.x > 0.5) return Fetch(int2(int(floor((i.pos.x - gParams.x) * ratio)), int(i.pos.y)));
    float width = max(ratio, 1);
    float center = (i.pos.x - gParams.x) * ratio - 0.5;
    int first = int(floor(center - 2 * width)) + 1;
    int last = int(floor(center + 2 * width));
    float4 sum = 0;
    float total = 0;
    [loop] for (int x = first; x <= last; ++x) {
        float w = Cubic((x - center) / width);
        sum += Fetch(int2(x, int(i.pos.y))) * w;
        total += w;
    }
    return sum / total;
}

// gCrop.w holds the height of the intermediate picture.
float4 PS_ScaleV(VSOut i) : SV_Target {
    float ratio = gParams.y;
    float width = max(ratio, 1);
    float center = (i.pos.y - gParams.x) * ratio - 0.5;
    int first = int(floor(center - 2 * width)) + 1;
    int last = int(floor(center + 2 * width));
    int column = int(i.pos.x - gParams.z);
    if (gColor.x > 0.5) return float4(gTex.Load(int3(column, int(floor((i.pos.y - gParams.x) * ratio)), 0)).rgb, 1);
    float4 sum = 0;
    float total = 0;
    [loop] for (int y = first; y <= last; ++y) {
        float w = Cubic((y - center) / width);
        sum += gTex.Load(int3(column, clamp(y, 0, gCrop.w - 1), 0)) * w;
        total += w;
    }
    return float4(saturate(sum.rgb / total), 1);
}

// Premultiplied cursor image.
float4 PS_CursorAlpha(VSOut i) : SV_Target {
    return gTex.Sample(gLinear, i.uv);
}

// Cursor with inverting pixels: alpha 1 replaces the destination, alpha 0 XORs with it.
float4 PS_CursorXor(VSOut i) : SV_Target {
    uint w, h;
    gTex.GetDimensions(w, h);
    float4 c = gTex.Load(int3(min(int2(i.uv * float2(w, h)), int2(w, h) - 1), 0));
    if (c.a > 0.5) return float4(c.rgb, 1);
    float3 d = gTex2.Load(int3(int2(i.pos.xy), 0)).rgb;
    uint3 x = uint3(d * 255 + 0.5) ^ uint3(c.rgb * 255 + 0.5);
    return float4(x / 255.0, 1);
}

// gParams: x = radius px, y = inner radius px (0 = filled disc), z = half size of the quad px
float4 PS_Circle(VSOut i) : SV_Target {
    float d = length(i.uv * 2 - 1) * gParams.z;
    float a = saturate(gParams.x - d + 0.5) * (gParams.y > 0 ? saturate(d - gParams.y + 0.5) : 1);
    return float4(gColor.rgb * gColor.a * a, gColor.a * a);
}

// gParams: x,y = quad size px, z = corner radius px, w = 1 to mirror
float4 PS_Webcam(VSOut i) : SV_Target {
    float2 half_ = gParams.xy * 0.5;
    float2 q = abs(i.uv * gParams.xy - half_) - half_ + gParams.z;
    float a = saturate(gParams.z - length(max(q, 0)) + 0.5);
    float2 uv = gColor.xy + float2(gParams.w > 0.5 ? 1 - i.uv.x : i.uv.x, i.uv.y) * gColor.zw;
    return float4(gTex.Sample(gLinear, uv).rgb * a, a);
}

// Camera picture from its brightness (gTex) and colour (gTex2) planes.
// gParams: x = 1 for full range (0..255), y = 1 for BT.709 instead of BT.601
float4 PS_CameraColor(VSOut i) : SV_Target {
    float y = gTex.Load(int3(int2(i.pos.xy), 0)).r;
    float2 uv = gTex2.SampleLevel(gLinear, i.uv, 0).rg - 128 / 255.0;
    if (gParams.x < 0.5) {
        y = (y - 16 / 255.0) * 255 / 219;
        uv *= 255 / 224.0;
    }
    float3 rgb = gParams.y > 0.5 ? float3(y + 1.5748 * uv.y, y - 0.18732 * uv.x - 0.46812 * uv.y, y + 1.8556 * uv.x)
                                 : float3(y + 1.402 * uv.y, y - 0.34414 * uv.x - 0.71414 * uv.y, y + 1.772 * uv.x);
    return float4(saturate(rgb), 1);
}

// Camera pictures. gTex = new picture, gTex2 = cleaned previous one, gParams.x = 1 when that exists,
// y = grain of this camera (standard deviation), z = share of the new picture in still areas.
// Grain changes from picture to picture around the same mean, movement changes the mean itself.
// Anything beyond what the measured grain explains counts as movement, so faint skin and hair
// detail of a moving face is not smeared.
float4 PS_CameraClean(VSOut i) : SV_Target {
    static const float3 weights = float3(0.2126, 0.7152, 0.0722);
    uint w, h;
    gTex.GetDimensions(w, h);
    int2 p = int2(i.pos.xy), last = int2(w, h) - 1;
    float3 c = gTex.Load(int3(p, 0)).rgb;
    if (gParams.x < 0.5) return float4(c, 1);
    float mean = 0, spread = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            int3 at = int3(clamp(p + int2(x, y), int2(0, 0), last), 0);
            float d = dot(gTex.Load(at).rgb - gTex2.Load(at).rgb, weights);
            mean += d / 9;
            spread += abs(d) / 9;
        }
    // For pure grain, |mean| stays near 0.35 and spread near 0.85 times its standard deviation.
    float moved = max(smoothstep(0.6, 1.3, abs(mean) / gParams.y), smoothstep(1.2, 2.0, spread / gParams.y));
    return float4(lerp(gTex2.Load(int3(p, 0)).rgb, c, lerp(gParams.z, 1, moved)), 1);
}

// gParams: x = strength, y = exponent for the brightness, z = grain that is left
float4 PS_CameraLook(VSOut i) : SV_Target {
    static const float3 weights = float3(0.2126, 0.7152, 0.0722);
    static const float kernel[5] = {1, 4, 6, 4, 1};
    uint w, h;
    gTex.GetDimensions(w, h);
    int2 p = int2(i.pos.xy), last = int2(w, h) - 1;
    float3 c = gTex.Load(int3(p, 0)).rgb;
    if (gParams.x > 0) {
        // Two sizes of detail: edges and hair, and the wider shapes that make a face look crisp.
        float own = dot(c, weights), fine = 0, wide = 0, low = own, high = own;
        [unroll] for (int y = -2; y <= 2; ++y)
            [unroll] for (int x = -2; x <= 2; ++x) {
                float k = kernel[x + 2] * kernel[y + 2] / 256;
                float l = dot(gTex.Load(int3(clamp(p + int2(x, y), int2(0, 0), last), 0)).rgb, weights);
                fine += l * k;
                low = min(low, l);
                high = max(high, l);
                wide += dot(gTex.Load(int3(clamp(p + int2(x, y) * 4, int2(0, 0), last), 0)).rgb, weights) * k;
            }
        float edge = own - fine, shape = fine - wide;
        edge = sign(edge) * max(abs(edge) - gParams.z, 0);  // leaves the last of the grain alone
        // Limited past the neighbourhood, and gently for wide shapes: more would draw halos.
        float sharp = clamp(own + edge * 3 * gParams.x, low - 0.04, high + 0.04);
        sharp += 0.7 * gParams.x * shape / (1 + abs(shape) * 14);
        c = saturate(c + sharp - own);
    }
    return float4(pow(abs(c), gParams.y), 1);
}

// BT.709 limited range
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
// Rounds explicitly: the hardware conversion to 8 bits may be off by more than half a step.
float EncodeY(float3 c) { return floor(16.5 + 219 * dot(c, kLuma)) / 255; }
float2 EncodeUV(float3 c) {
    float y = dot(c, kLuma);
    return floor(128.5 + 224 * float2((c.b - y) / 1.8556, (c.r - y) / 1.5748)) / 255;
}

float3 Canvas(int2 p) {
    uint w, h;
    gTex.GetDimensions(w, h);
    return gTex.Load(int3(clamp(p, int2(0, 0), int2(w, h) - 1), 0)).rgb;
}

float PS_Y(VSOut i) : SV_Target {
    return EncodeY(gTex.Load(int3(int2(i.pos.xy), 0)).rgb);
}

// 4:2:0 with MPEG "left" chroma siting: centred on the even luma column, between the two rows.
float2 Chroma420(float2 pos) {
    int2 p = int2(pos) * 2;
    float3 c = Canvas(p) * 2 + Canvas(p + int2(-1, 0)) + Canvas(p + int2(1, 0))
             + Canvas(p + int2(0, 1)) * 2 + Canvas(p + int2(-1, 1)) + Canvas(p + int2(1, 1));
    return EncodeUV(c / 8);
}
float2 PS_UV420(VSOut i) : SV_Target { return Chroma420(i.pos.xy); }

struct Planes2 { float a : SV_Target0; float b : SV_Target1; };
struct Planes3 { float a : SV_Target0; float b : SV_Target1; float c : SV_Target2; };

Planes2 PS_U_V420(VSOut i) {
    float2 uv = Chroma420(i.pos.xy);
    Planes2 o;
    o.a = uv.x;
    o.b = uv.y;
    return o;
}

Planes3 PS_Yuv444(VSOut i) {
    float3 c = gTex.Load(int3(int2(i.pos.xy), 0)).rgb;
    float2 uv = EncodeUV(c);
    Planes3 o;
    o.a = EncodeY(c);
    o.b = uv.x;
    o.c = uv.y;
    return o;
}

Planes3 PS_Gbr(VSOut i) {
    float3 c = gTex.Load(int3(int2(i.pos.xy), 0)).rgb;
    Planes3 o;
    o.a = c.g;
    o.b = c.b;
    o.c = c.r;
    return o;
}

// 16 bilinear taps spread over the footprint of one preview pixel.
float4 PS_Preview(VSOut i) : SV_Target {
    float2 dx = ddx(i.uv), dy = ddy(i.uv);
    float3 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            sum += gTex.SampleLevel(gLinear, i.uv + dx * ((x + 0.5) / 4 - 0.5) + dy * ((y + 0.5) / 4 - 0.5), 0).rgb;
    return float4(sum / 16, 1);
}

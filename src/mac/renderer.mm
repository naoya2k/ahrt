// SPDX-License-Identifier: Apache-2.0
// renderer.mm — macOS の描画(renderer.h)。CoreText で文字の形を作り、Metal で描いて後処理をかける。
// 描く中身と順番は win32/renderer.cpp の DrawScene / PostProcess と同じ。違いは描き方だけ
#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "renderer.h"
#include "capture.h"
#include "../emoji.h"
#include "../unicode.h"
#include <array>

// ---------------------------------------------------------------------------
// 色
// ---------------------------------------------------------------------------
static float SrgbToLinear(float v) {
    if(v <= 0.0f) return 0.0f;
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

static uint16_t FloatToHalf(float f) {
    if(!(f > 0.0f)) return 0;
    if(f >= 65504.0f) return 0x7BFF;
    int exponent;
    float mantissa = std::frexp(f, &exponent);
    int e = exponent + 14;
    if(e <= 0) return (uint16_t)std::lround(std::ldexp(f, 24));
    int m = (int)std::lround((mantissa * 2.0f - 1.0f) * 1024.0f);
    if(m == 1024) { m = 0; ++e; }
    if(e >= 31) return 0x7BFF;
    return (uint16_t)((e << 10) | m);
}

static float HalfToFloat(uint16_t h) {
    int exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    float v;
    if(exponent == 0) v = std::ldexp((float)mantissa, -24);
    else if(exponent == 31) v = mantissa ? 0.0f : 65504.0f;
    else v = std::ldexp((float)(mantissa | 0x400), exponent - 25);
    return (h & 0x8000) ? -v : v;
}

MetalRenderer::Rgb3 MetalRenderer::Col(Color c, float intensity) const {
    float r = RedOf(c) / 255.0f, g = GreenOf(c) / 255.0f, b = BlueOf(c) / 255.0f;
    if(linearLight_) return {SrgbToLinear(r) * intensity, SrgbToLinear(g) * intensity, SrgbToLinear(b) * intensity};
    return {r * intensity, g * intensity, b * intensity};
}

// 文字列(wchar_t は 32 ビット = UTF-32)と NSString
static NSString* ToNS(const std::wstring& s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding];
}

// ---------------------------------------------------------------------------
// シェーダー(MSL)。後処理は win32/renderer.cpp の HLSL を書き直したもの(式も順番も同じ)
// ---------------------------------------------------------------------------
static const char kShaderSource[] = R"(
#include <metal_stdlib>
using namespace metal;

constexpr sampler linearClamp(filter::linear, address::clamp_to_edge);

struct Params {
    float2 texel;
    float threshold, knee, intensity, flareIntensity, ghostDispersal, haloWidth;
    float chroma, aspect, exposure, lightScale;
    float bgR, bgG, bgB, backgroundLuma;
    float aroundX, aroundY, aroundRX, aroundRY;
    float linearLight, darkIntensity, hdrWhite, hdrPeak;
    float4 shockCenter;
    float4 shock;
    float4 shockMisc;
};
struct Leak {
    float4 leakShape[2];
    float4 leakMisc[2];
    float4 leakColor[2];
    float leakTime, leakActive;
    float2 leakPad;
};

float3 ToLinear(float3 c) {
    c = max(c, 0.0);
    return select(pow((c + 0.055) / 1.055, 2.4), c / 12.92, c <= 0.04045);
}
float3 ToGamma(float3 c) {
    c = max(c, 0.0);
    return select(1.055 * pow(c, 1.0 / 2.4) - 0.055, c * 12.92, c <= 0.0031308);
}
float3 Background(constant Params& p) {
    float3 bg = float3(p.bgR, p.bgG, p.bgB);
    return p.linearLight > 0 ? ToLinear(bg) : bg;
}
float LumaAboveBackground(float3 c, constant Params& p) {
    if(p.linearLight > 0) c = ToGamma(c);
    return clamp(dot(c, float3(0.2126, 0.7152, 0.0722)) - p.backgroundLuma, 0.0, 1.0);
}

struct V { float4 pos [[position]]; float2 uv; };

vertex V FullscreenVS(uint id [[vertex_id]]) {
    V o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2 - 1, 1 - uv.y * 2, 0, 1);
    return o;
}

float2 HalfUv(float2 pos, constant Params& p) { return pos * 2 * p.texel; }
float2 DoubleUv(texture2d<float> t, float2 pos) { return pos * 0.5 / float2(t.get_width(), t.get_height()); }

float4 Box4(texture2d<float> src, float2 uv, constant Params& p) {
    float2 t = p.texel;
    float4 s = src.sample(linearClamp, uv + float2(-t.x, -t.y))
             + src.sample(linearClamp, uv + float2( t.x, -t.y))
             + src.sample(linearClamp, uv + float2(-t.x,  t.y))
             + src.sample(linearClamp, uv + float2( t.x,  t.y));
    return s * 0.25;
}

float3 Lit(float3 c, constant Params& p) {
    if(p.lightScale == 1) return c;
    float3 bg = ToLinear(float3(p.bgR, p.bgG, p.bgB));
    if(p.linearLight > 0) return max(bg + (c - bg) * p.lightScale, 0.0);
    return ToGamma(bg + (ToLinear(c) - bg) * p.lightScale);
}

fragment float4 PrefilterPS(V i [[stage_in]], texture2d<float> src [[texture(0)]], constant Params& p [[buffer(0)]]) {
    float3 raw = Box4(src, HalfUv(i.pos.xy, p), p).rgb;
    float3 c = Lit(raw, p);
    float bright = max(c.r, max(c.g, c.b));
    float soft = clamp(bright - p.threshold + p.knee, 0.0, 2 * p.knee);
    soft = soft * soft / (4 * p.knee + 1e-5);
    float contribution = max(soft, bright - p.threshold) / max(bright, 1e-5);
    return float4(c * contribution, LumaAboveBackground(raw, p));
}

fragment float4 CopyPS(V i [[stage_in]], texture2d<float> src [[texture(0)]]) {
    return src.sample(linearClamp, i.uv);
}

fragment float4 DownsamplePS(V i [[stage_in]], texture2d<float> src [[texture(0)]], constant Params& p [[buffer(0)]]) {
    return Box4(src, HalfUv(i.pos.xy, p), p);
}

fragment float4 UpsamplePS(V i [[stage_in]], texture2d<float> src [[texture(0)]], constant Params& p [[buffer(0)]]) {
    float4 d = float4(p.texel.x, p.texel.y, -p.texel.x, 0);
    float2 uv = DoubleUv(src, i.pos.xy);
    float3 s = src.sample(linearClamp, uv - d.xy).rgb;
    s += src.sample(linearClamp, uv - d.wy).rgb * 2;
    s += src.sample(linearClamp, uv - d.zy).rgb;
    s += src.sample(linearClamp, uv + d.zw).rgb * 2;
    s += src.sample(linearClamp, uv).rgb * 4;
    s += src.sample(linearClamp, uv + d.xw).rgb * 2;
    s += src.sample(linearClamp, uv + d.zy).rgb;
    s += src.sample(linearClamp, uv + d.wy).rgb * 2;
    s += src.sample(linearClamp, uv + d.xy).rgb;
    return float4(s / 16, 1);
}

float3 SoftClip(float3 x) {
    const float k = 0.8;
    float3 over = max(x - k, 0.0);
    return min(x, k) + (1 - k) * (1 - exp(-over / (1 - k)));
}

fragment float4 MaxDownPS(V i [[stage_in]], texture2d<float> src [[texture(0)]], constant Params& p [[buffer(0)]]) {
    float3 m = 0;
    for(int y = 0; y < 4; ++y)
        for(int x = 0; x < 4; ++x)
            m = max(m, src.sample(linearClamp, i.uv + (float2(x, y) - 1.5) * p.texel).rgb);
    return float4(m, 1);
}

float3 ChromaSample(texture2d<float> src, float2 uv, float2 dir, constant Params& p) {
    float2 d = dir * p.texel * p.chroma;
    return float3(src.sample(linearClamp, uv + d).r, src.sample(linearClamp, uv).g, src.sample(linearClamp, uv - d).b);
}

fragment float4 FlarePS(V i [[stage_in]], texture2d<float> src [[texture(0)]], constant Params& p [[buffer(0)]]) {
    float2 uv = 1 - i.uv;
    float2 ghostVec = (0.5 - uv) * p.ghostDispersal;
    float2 dir = normalize(ghostVec + 1e-6);
    float edge = pow(saturate(1 - length(0.5 - i.uv) / 0.7071), 0.7);
    float3 result = 0;
    for(int k = 0; k < 5; ++k) {
        float2 q = fract(uv + ghostVec * k);
        float3 tint = 0.6 + 0.4 * cos(6.2831853 * (k * 0.21 + float3(0.0, 0.33, 0.67)));
        result += ChromaSample(src, q, dir, p) * edge * tint;
    }
    float2 haloVec = dir * p.haloWidth;
    haloVec.x /= p.aspect;
    float2 hp = uv + haloVec;
    float2 fromCenter = (hp - 0.5) * float2(p.aspect, 1);
    float wh = length(fromCenter) / (0.5 * p.aspect);
    wh = pow(saturate(1 - abs(wh - 0.6) * 3), 4.0);
    result += ChromaSample(src, hp, dir, p) * wh * 0.5 * edge;
    return float4(result, 1);
}

fragment float4 MeasurePS(V i [[stage_in]], texture2d<float> src [[texture(0)]], texture2d<float> extra [[texture(1)]],
                          constant Params& p [[buffer(0)]]) {
    uint w = src.get_width(), h = src.get_height();
    float sum = 0, luma = 0;
    for(uint y = 0; y < h; ++y)
        for(uint x = 0; x < w; ++x) {
            float4 c = src.read(uint2(x, y));
            sum += max(c.r, max(c.g, c.b));
            luma += c.a;
        }
    float local = -1;
    if(p.aroundRX > 0) {
        uint ew = extra.get_width(), eh = extra.get_height();
        float2 size = float2(ew, eh);
        float2 center = float2(p.aroundX, p.aroundY), radius = float2(p.aroundRX, p.aroundRY);
        int2 lo = max(int2(floor((center - radius) * size)), int2(0));
        int2 hi = min(int2(ceil((center + radius) * size)), int2(ew, eh) - 1);
        float weighted = 0, weights = 0;
        for(int y = lo.y; y <= hi.y; ++y)
            for(int x = lo.x; x <= hi.x; ++x) {
                float2 d = abs((float2(x, y) + 0.5) / size - center) / radius;
                float k = saturate(1 - d.x) * saturate(1 - d.y);
                weighted += extra.read(uint2(x, y)).a * k;
                weights += k;
            }
        if(weights > 0) local = weighted / weights;
    }
    return float4(sum / (w * h), luma / (w * h), local, 1);
}

float2 Hash2(float2 q) {
    q = float2(dot(q, float2(127.1, 311.7)), dot(q, float2(269.5, 183.3)));
    return fract(sin(q) * 43758.5453) * 2 - 1;
}
float Noise(float2 q) {
    float2 i = floor(q), f = fract(q);
    float2 u = f * f * (3 - 2 * f);
    return mix(mix(dot(Hash2(i), f), dot(Hash2(i + float2(1, 0)), f - float2(1, 0)), u.x),
               mix(dot(Hash2(i + float2(0, 1)), f - float2(0, 1)), dot(Hash2(i + 1), f - 1), u.x), u.y);
}
float Fbm(float2 q) {
    float s = 0, a = 0.5;
    for(int k = 0; k < 4; ++k) { s += a * Noise(q); q = q * 2.03 + 17.1; a *= 0.5; }
    return s;
}

fragment float4 LeakPS(V i [[stage_in]], constant Leak& l [[buffer(1)]]) {
    float3 sum = 0;
    for(int k = 0; k < 2; ++k) {
        float4 s = l.leakShape[k];
        if(s.z <= 0) continue;
        float2 d = i.pos.xy - s.xy;
        float c = l.leakMisc[k].x, sn = l.leakMisc[k].y, seed = l.leakMisc[k].z;
        float2 q0 = float2(d.x * c + d.y * sn, -d.x * sn + d.y * c) / s.zw;
        float t = l.leakTime;
        float2 w = float2(Fbm(q0 * 1.3 + seed + float2(t * 0.8, 0)), Fbm(q0 * 1.3 + seed + 5.2 + float2(0, t * 0.8)));
        float2 q = q0 + w * 0.6;
        float2 w2 = float2(Fbm(q * 2.4 + seed + 11.3 - t * 0.5), Fbm(q * 2.4 + seed + 3.7 + t * 0.5));
        q += w2 * 0.22;
        float f = saturate(1 - dot(q, q));
        float mottle = max(0.0, 0.85 + 0.6 * Fbm(q * 3.1 + seed + 23.1 + t * 0.4));
        sum += l.leakColor[k].rgb * f * mottle;
    }
    return float4(sum, 0);
}

// ベルの爆風: 画素 pos に見える絵を、どれだけずれた所から読むか。玉を中心に画面が手前へ膨らむ(中心へ寄った所を読む = 拡大)。
// 一様に拡大すると平らな板が動いただけに見えるので、光漏れと同じくノイズをノイズでゆがめて(ドメインワープ)、
// 空気の塊がぶつかったように、迫り方を場所ごとに変え、向きも崩す
float2 ShockOffset(float2 pos, constant Params& p) {
    const float4 shock = p.shock, shockCenter = p.shockCenter;
    float seed = shockCenter.w, t = shock.w * 0.3;       // ゆがみの形はゆっくり変える(速いと、ちらついて見える)
    float2 d = pos - shockCenter.xy;
    float2 q = pos / shock.z;
    // 細かい波があると水面のように見えるので、ノイズは重ね合わせずに 1 段だけ使い、大きくうねらせる。
    // 中心(玉のまわり)はむらなく膨らませ、離れるほどうねりを強くする
    float far2 = dot(d, d) / (shockCenter.z * shockCenter.z);
    float rough = 1 - exp(-far2 * 5);
    float2 w = float2(Noise(q * 0.6 + seed + t * 1.3), Noise(q * 0.6 + seed + 9.2 - t * 1.3)) * 0.5;
    float2 warp = float2(Noise(q + w + seed + 3.1 + float2(0, t * 2)), Noise(q + w + seed + 57.4 - float2(t * 2, 0)));
    float bulge = 0.35 + 0.65 * exp(-far2);
    float zoom = shock.x * bulge * max(0.15, 1 + 1.4 * rough * Noise(q * 0.7 + w + seed + 31.7 + t));
    return d * (zoom / (1 + zoom)) + warp * rough * shock.y;
}

fragment float4 CompositePS(V i [[stage_in]], texture2d<float> src [[texture(0)]], texture2d<float> extra [[texture(1)]],
                            texture2d<float> flare [[texture(2)]], texture2d<float> dark [[texture(3)]],
                            constant Params& p [[buffer(0)]]) {
    float2 at = i.pos.xy;
    float2 apart = 0;
    float3 base;
    if(p.shock.x != 0) {
        float2 o = ShockOffset(at, p);
        float2 rush = (at - p.shockCenter.xy) * p.shockMisc.x + o * 0.25;
        float turn = p.shockCenter.w + p.shock.w * 0.4;             // 二重の向き。鳴るたびに違い、ゆっくり回る(行き来はさせない)
        apart = float2(cos(turn), sin(turn)) * p.shockMisc.y;
        float jitter = fract(sin(dot(at, float2(12.9898, 78.233))) * 43758.5453);
        at -= o;
        base = 0;
        float3 weight = 0;
        for(int k = 0; k < 8; ++k) {
            float x = (k + jitter) / 8;                         // 0 = 手前、1 = 奥
            float3 c = float3(1.5 - x, 1, 0.5 + x);
            float2 from = at - rush * (x - 0.5);
            base += c * (src.sample(linearClamp, (from + apart) * p.texel).rgb + src.sample(linearClamp, (from - apart) * p.texel).rgb) * 0.5;
            weight += c;
        }
        base /= weight;
    } else base = src.sample(linearClamp, i.uv).rgb;
    float3 c = Lit(base, p) + (extra.sample(linearClamp, DoubleUv(extra, at + apart)).rgb +
                             extra.sample(linearClamp, DoubleUv(extra, at - apart)).rgb) * 0.5 * p.intensity
             + flare.sample(linearClamp, i.uv).rgb * p.flareIntensity * p.lightScale;
    if(p.darkIntensity > 0) c *= exp(-max(dark.sample(linearClamp, DoubleUv(dark, at)).rgb, 0.0) * p.darkIntensity);
    float3 bg = Background(p);
    c = bg + (c - bg) * p.exposure;
    if(p.hdrWhite > 0) {
        float3 l = p.linearLight > 0 ? max(c, 0.0) : ToLinear(c);
        float top = max(p.hdrPeak / p.hdrWhite, 1.0);
        float k = min(1.0, 0.8 * top);
        float m = max(l.r, max(l.g, l.b));
        if(m > k && top > k) l *= (k + (top - k) * (1 - exp(-(m - k) / (top - k)))) / m;
        return float4(l * p.hdrWhite, 1);
    }
    if(p.linearLight > 0) c = ToGamma(c);
    return float4(SoftClip(max(c, 0.0)), 1);
}

// ---------------------------------------------------------------------------
// 四角形(セルの背景・文字・火花など)。kind で塗り方を変える
// ---------------------------------------------------------------------------
struct QuadVertex { float2 pos; float2 uv; float4 color; float4 k; float4 e; };
struct QuadOut { float4 pos [[position]]; float2 uv; float4 color; float4 k; float4 e; };

vertex QuadOut QuadVS(uint vid [[vertex_id]], const device QuadVertex* v [[buffer(0)]],
                      constant float2& size [[buffer(1)]]) {
    QuadVertex q = v[vid];
    QuadOut o;
    o.pos = float4(q.pos.x / size.x * 2 - 1, 1 - q.pos.y / size.y * 2, 0, 1);
    o.uv = q.uv;
    o.color = q.color;
    o.k = q.k;
    o.e = q.e;
    return o;
}

fragment float4 QuadPS(QuadOut i [[stage_in]], texture2d<float> glyphs [[texture(0)]],
                       texture2d<float> emoji [[texture(1)]], texture2d<float> image [[texture(2)]]) {
    if(i.pos.y < i.k.z || i.pos.y >= i.k.w) discard_fragment();
    int kind = int(i.k.x + 0.5);
    float a = i.color.a;
    float3 c = i.color.rgb;
    if(kind == 1) {          // 文字(白黒の濃さ)
        float cov = glyphs.sample(linearClamp, i.uv).r;
        return float4(c * a * cov, a * cov);
    } else if(kind == 2) {   // カラーの絵文字(sRGB、不透明度を掛けた値)。c は明るさの倍率
        float4 s = emoji.sample(linearClamp, i.uv);
        if(i.k.y > 0.5 && s.a > 0) s.rgb = ToLinear(s.rgb / s.a) * s.a;
        return float4(s.rgb * c, s.a) * a;
    } else if(kind == 3) {   // 円
        float r = length(i.uv);
        float w = max(fwidth(r), 1e-4);
        float cov = saturate((1 - r) / w + 0.5);
        return float4(c * a * cov, a * cov);
    } else if(kind == 4) {   // 淡い光: 芯の内側は 1、芯の縁から外の縁へ (1 - t)^2 で 0 へ
        float r = length(i.uv), q = i.k.y, v = 0;
        if(r <= q) v = 1;
        else if(r < 1) { float t = 1 - (r - q) / (1 - q); v = t * t; }
        return float4(c * a * v, a * v);
    } else if(kind == 5) {   // 角の丸い四角形(uv は中心からの px、e.xy は半分の大きさ、e.z は角の半径)
        float2 d = abs(i.uv) - (i.e.xy - i.e.z);
        float dist = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - i.e.z;
        float cov = saturate(0.5 - dist);
        return float4(c * a * cov, a * cov);
    } else if(kind == 6) {   // 絵(画素のまま。uv は画素の位置)
        uint2 at = uint2(clamp(i.uv, float2(0), float2(image.get_width() - 1, image.get_height() - 1)));
        return image.read(at) * a;
    }
    return float4(c * a, a);
}
)";

// 後処理のシェーダーへ渡す値(シェーダーの Params と同じ並び)
struct PostParams {
    float texelX, texelY, threshold, knee;
    float intensity, flareIntensity, ghostDispersal, haloWidth;
    float chroma, aspect, exposure, lightScale;
    float bgR, bgG, bgB, bgLuma;
    float aroundX, aroundY, aroundRX, aroundRY;
    float linearLight, darkIntensity, hdrWhite, hdrPeak;
    float shockX, shockY, shockReach, shockSeed;
    float shockZoom, shockWarp, shockSize, shockSeconds;
    float shockRush, shockDaze, shockPad[2];
};

// ---------------------------------------------------------------------------
// 準備・後始末
// ---------------------------------------------------------------------------
MetalRenderer::~MetalRenderer() { ReleaseFonts(); }

bool MetalRenderer::Init(CAMetalLayer* layer, const CellMetrics& cell, int width, int height) {
    layer_ = layer;
    cell_ = cell;
    width_ = std::max(1, width);
    height_ = std::max(1, height);
    device_ = layer ? layer.device : nil;
    if(!device_) device_ = MTLCreateSystemDefaultDevice();
    if(!device_) return false;
    if(layer_) {
        layer_.device = device_;
        layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer_.framebufferOnly = NO;   // 書き出した絵を写し込む
        layer_.drawableSize = CGSizeMake(width_, height_);
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        layer_.colorspace = srgb;
        CGColorSpaceRelease(srgb);
        layer_.allowsNextDrawableTimeout = YES;
    }
    queue_ = [device_ newCommandQueue];
    for(auto& s : readbackState_) s = std::make_shared<std::atomic<int>>(0);
    return queue_ && CreatePipelines() && CreateAtlases() && CreateFonts() && CreateSizeDependent();
}

bool MetalRenderer::CreatePipelines() {
    NSError* error = nil;
    library_ = [device_ newLibraryWithSource:[NSString stringWithUTF8String:kShaderSource] options:nil error:&error];
    if(!library_) {
        NSLog(@"AHRT: shader compile failed: %@", error);
        return false;
    }
    id<MTLFunction> fullscreen = [library_ newFunctionWithName:@"FullscreenVS"];
    auto make = [&](NSString* vs, NSString* fs, MTLPixelFormat format, bool additive, bool over) {
        MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = vs ? [library_ newFunctionWithName:vs] : fullscreen;
        d.fragmentFunction = [library_ newFunctionWithName:fs];
        d.colorAttachments[0].pixelFormat = format;
        if(additive || over) {
            MTLRenderPipelineColorAttachmentDescriptor* c = d.colorAttachments[0];
            c.blendingEnabled = YES;
            c.rgbBlendOperation = c.alphaBlendOperation = MTLBlendOperationAdd;
            c.sourceRGBBlendFactor = c.sourceAlphaBlendFactor = MTLBlendFactorOne;
            c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor =
                additive ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
        }
        NSError* e = nil;
        id<MTLRenderPipelineState> state = [device_ newRenderPipelineStateWithDescriptor:d error:&e];
        if(!state) NSLog(@"AHRT: pipeline %@ failed: %@", fs, e);
        return state;
    };
    const MTLPixelFormat hdr = MTLPixelFormatRGBA16Float;
    quadPipelines_[kOver] = make(@"QuadVS", @"QuadPS", hdr, false, true);
    quadPipelines_[kAdd] = make(@"QuadVS", @"QuadPS", hdr, true, false);
    prefilterPs_ = make(nil, @"PrefilterPS", hdr, false, false);
    downsamplePs_ = make(nil, @"DownsamplePS", hdr, false, false);
    upsamplePs_ = make(nil, @"UpsamplePS", hdr, false, false);
    upsampleAddPs_ = make(nil, @"UpsamplePS", hdr, true, false);
    maxDownPs_ = make(nil, @"MaxDownPS", hdr, false, false);
    flarePs_ = make(nil, @"FlarePS", hdr, false, false);
    measurePs_ = make(nil, @"MeasurePS", hdr, false, false);
    leakAddPs_ = make(nil, @"LeakPS", hdr, true, false);
    copyAddPs_ = make(nil, @"CopyPS", hdr, true, false);
    compositePs_ = make(nil, @"CompositePS", MTLPixelFormatBGRA8Unorm, false, false);
    compositeHdrPs_ = make(nil, @"CompositePS", MTLPixelFormatRGBA16Float, false, false);
    overlayPipelines_[0] = make(@"QuadVS", @"QuadPS", MTLPixelFormatBGRA8Unorm, false, true);
    overlayPipelines_[1] = make(@"QuadVS", @"QuadPS", MTLPixelFormatRGBA16Float, false, true);
    MTLSamplerDescriptor* s = [MTLSamplerDescriptor new];
    s.minFilter = s.magFilter = MTLSamplerMinMagFilterLinear;
    s.sAddressMode = s.tAddressMode = MTLSamplerAddressModeClampToEdge;
    linear_ = [device_ newSamplerStateWithDescriptor:s];
    MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                 width:1 height:1 mipmapped:NO];
    dummy_ = [device_ newTextureWithDescriptor:t];
    uint16_t zero[4] = {};
    [dummy_ replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:zero bytesPerRow:8];
    for(int i = 0; i < kReadbackCount; ++i)
        readback_[i] = [device_ newBufferWithLength:256 options:MTLResourceStorageModeShared];
    return quadPipelines_[0] && quadPipelines_[1] && prefilterPs_ && downsamplePs_ && upsamplePs_ && upsampleAddPs_ &&
           maxDownPs_ && flarePs_ && measurePs_ && leakAddPs_ && copyAddPs_ && compositePs_ && compositeHdrPs_ && overlayPipelines_[0] && overlayPipelines_[1] && linear_ && dummy_;
}

bool MetalRenderer::CreateAtlases() {
    auto make = [&](Atlas& a, MTLPixelFormat format, int size) {
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                     width:size height:size mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        a.texture = [device_ newTextureWithDescriptor:d];
        a.width = a.height = size;
        a.Reset();
        return a.texture != nil;
    };
    return make(glyphAtlas_, MTLPixelFormatR8Unorm, 4096) && make(emojiAtlas_, MTLPixelFormatRGBA8Unorm, 4096);
}

bool MetalRenderer::Atlas::Alloc(int w, int h, int& ox, int& oy) {
    if(w > width || h > height) return false;
    if(x + w > width) { x = 0; y += rowHeight + 1; rowHeight = 0; }
    if(y + h > height) return false;
    ox = x;
    oy = y;
    x += w + 1;
    rowHeight = std::max(rowHeight, h);
    return true;
}

MetalRenderer::RenderTexture MetalRenderer::MakeTarget(int width, int height, MTLPixelFormat format) {
    RenderTexture rt;
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                 width:std::max(1, width)
                                                                                height:std::max(1, height)
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    rt.texture = [device_ newTextureWithDescriptor:d];
    rt.width = std::max(1, width);
    rt.height = std::max(1, height);
    return rt;
}

bool MetalRenderer::CreateSizeDependent() {
    sceneRt_ = MakeTarget(width_, height_);
    output_ = MakeTarget(width_, height_, OutputFormat());
    darkRt_ = RenderTexture{};
    boldRt_ = RenderTexture{};
    int w = width_, h = height_;
    for(int i = 0; i < kBloomLevels; ++i) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        bloom_[i] = MakeTarget(w, h);
        effect_[i] = MakeTarget(w, h);
        darkChain_[i] = RenderTexture{};
    }
    flareSource_ = MakeTarget(bloom_[2].width, bloom_[2].height);
    flare_ = MakeTarget(bloom_[1].width, bloom_[1].height);
    measure_ = MakeTarget(1, 1);
    for(auto& s : readbackState_) s->store(0);
    readbackNext_ = 0;
    return sceneRt_.texture && output_.texture && measure_.texture;
}

void MetalRenderer::Resize(int width, int height) {
    width = std::max(1, width);
    height = std::max(1, height);
    if(width == width_ && height == height_) return;
    width_ = width;
    height_ = height;
    if(layer_) layer_.drawableSize = CGSizeMake(width_, height_);
    CreateSizeDependent();
}

void MetalRenderer::SetLook(const DisplayLook& look) {
    flareIntensity_ = look.flareIntensity;
    cursorIntensity_ = look.cursorIntensity;
    exposureStrength_ = look.exposureStrength;
    brightenStrength_ = look.brightenStrength;
    toneBrightness_ = look.toneBrightness;
    linearLight_ = look.linearLight;
    boldStyle_ = look.boldStyle;
    tune_ = look.tune;
}

DisplayStats MetalRenderer::Stats() const {
    DisplayStats s;
    s.drawMs = lastDrawMs_;
    s.glyphs = lastGlyphs_;
    s.exposure = exposure_ * gain_;
    s.bright = measured_;
    s.luma = measuredLuma_;
    s.around = measuredAround_;
    return s;
}

double MetalRenderer::NowSeconds() const {
    if(virtualTime_) return virtualSeconds_;
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// フォント
// ---------------------------------------------------------------------------
const wchar_t* MetalRenderer::DefaultNarrowFont() { return L"Menlo"; }
const wchar_t* MetalRenderer::DefaultWideFont() { return L"Hiragino Sans"; }

static CTFontRef CreateFont(const std::wstring& family, float size) {
    NSString* name = ToNS(family);
    NSDictionary* attrs = @{(NSString*)kCTFontFamilyNameAttribute: name};
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)attrs);
    CTFontRef font = CTFontCreateWithFontDescriptor(desc, size, nullptr);
    CFRelease(desc);
    return font;
}

// その名前のフォント(ファミリー名)が入っているか
static bool FontFamilyExists(const std::wstring& family) {
    if(family.empty()) return false;
    CTFontRef font = CreateFont(family, 12);
    if(!font) return false;
    NSString* got = (__bridge_transfer NSString*)CTFontCopyFamilyName(font);
    NSString* localized = (__bridge_transfer NSString*)CTFontCopyLocalizedName(font, kCTFontFamilyNameKey, nullptr);
    CFRelease(font);
    NSString* want = ToNS(family);
    return [got caseInsensitiveCompare:want] == NSOrderedSame ||
           (localized && [localized caseInsensitiveCompare:want] == NSOrderedSame);
}

// 行の高さ(アセント + ディセント)が height px になる em の大きさ
static float EmSizeForHeight(const std::wstring& family, float height) {
    CTFontRef font = CreateFont(family, 100);
    if(!font) return height * 0.8f;
    float h = (float)(CTFontGetAscent(font) + CTFontGetDescent(font));
    CFRelease(font);
    return h > 0 ? height * 100.0f / h : height * 0.8f;
}

CellMetrics MetalRenderer::MeasureCell(const std::wstring& narrowFont, const std::wstring& wideFont,
                                       int fontHeight, int lineGap) {
    CellMetrics cell;
    cell.narrowFont = FontFamilyExists(narrowFont) ? narrowFont : DefaultNarrowFont();
    cell.wideFont = FontFamilyExists(wideFont) ? wideFont : DefaultWideFont();
    cell.symbolFont = L"Apple Symbols";
    cell.emojiFont = L"Apple Color Emoji";
    cell.fontHeight = std::max(1, fontHeight);
    cell.height = cell.fontHeight + std::max(0, lineGap);
    CTFontRef font = CreateFont(cell.narrowFont, EmSizeForHeight(cell.narrowFont, (float)cell.fontHeight));
    if(font) {
        UniChar m = 'M';
        CGGlyph glyph = 0;
        CGSize advance{};
        if(CTFontGetGlyphsForCharacters(font, &m, &glyph, 1))
            CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &glyph, &advance, 1);
        if(advance.width > 0) cell.width = std::max(1, (int)std::lround(advance.width));
        CFRelease(font);
    }
    cell.wideFontHeight = cell.width * 2;
    return cell;
}

void MetalRenderer::ReleaseFonts() {
    for(auto& styles : fonts_)
        for(auto& f : styles) {
            if(f) CFRelease(f);
            f = nullptr;
        }
    shapes_.clear();
}

bool MetalRenderer::SetCellMetrics(const CellMetrics& cell) {
    ReleaseFonts();
    cell_ = cell;
    glyphAtlas_.Reset();
    emojiAtlas_.Reset();
    return CreateFonts();
}

bool MetalRenderer::CreateFonts() {
    struct { FontKind kind; std::wstring family; float size; } fonts[] = {
        {Narrow, cell_.narrowFont, EmSizeForHeight(cell_.narrowFont, (float)cell_.fontHeight)},
        // 全角は em を 2 セル幅にする(win32/renderer.cpp と同じ)
        {Wide, cell_.wideFont, (float)cell_.wideFontHeight},
        {Symbol, L"Apple Symbols", EmSizeForHeight(L"Apple Symbols", (float)cell_.wideFontHeight)},
        // 絵文字は em が 2 セル幅になる大きさ(Apple Color Emoji は行の高さが em より大きく、高さで合わせると小さく見える)
        {Emoji, L"Apple Color Emoji", (float)cell_.wideFontHeight},
    };
    for(auto& f : fonts) {
        CTFontRef base = CreateFont(f.family, f.size);
        if(!base) return false;
        fonts_[0][f.kind] = base;
        CTFontRef bold = CTFontCreateCopyWithSymbolicTraits(base, 0, nullptr, kCTFontBoldTrait, kCTFontBoldTrait);
        synthBold_[f.kind] = bold == nullptr;
        fonts_[kStyleHeavy][f.kind] = bold ? bold : (CTFontRef)CFRetain(base);
        auto italicOf = [&](CTFontRef from) {
            CTFontRef it = CTFontCreateCopyWithSymbolicTraits(from, 0, nullptr, kCTFontItalicTrait, kCTFontItalicTrait);
            if(it) return it;
            // 斜体が無ければ傾ける
            CGAffineTransform skew = CGAffineTransformMake(1, 0, 0.2, 1, 0, 0);
            CTFontDescriptorRef d = CTFontCopyFontDescriptor(from);
            it = CTFontCreateWithFontDescriptor(d, f.size, &skew);
            CFRelease(d);
            return it;
        };
        fonts_[kStyleItalic][f.kind] = italicOf(base);
        fonts_[kStyleHeavy | kStyleItalic][f.kind] = italicOf(fonts_[kStyleHeavy][f.kind]);
    }
    CTFontRef narrow = fonts_[0][Narrow];
    baseline_ = std::round((float)CTFontGetAscent(narrow));
    float position = (float)CTFontGetUnderlinePosition(narrow);    // ベースラインから上へ(下は負)
    float thickness = (float)CTFontGetUnderlineThickness(narrow);
    if(thickness <= 0) { thickness = 1; position = -2; }
    underlineThickness_ = std::max(1.0f, std::round(thickness));
    underlineTop_ = std::clamp(std::round(baseline_ - position), 0.0f, (float)cell_.height - underlineThickness_);
    return true;
}

MetalRenderer::FontKind MetalRenderer::KindOf(char32_t ch, int cells) {
    if(cells != 2) return Narrow;
    if(IsColorEmoji(ch)) return Emoji;
    if(ch >= 0x1F000 || (ch >= 0x2190 && ch < 0x2C00)) return Symbol;
    return Wide;
}

// 絵文字の絵(RGBA、不透明度を掛けた値)から、主な色を最大 max 個選ぶ(win32/renderer.cpp の DominantColors と同じ)
static int DominantColors(const uint8_t* pixels, size_t pitch, int width, int height, Color* out, float* shares,
                          int max) {
    const int kBins = 12;
    double weight[kBins] = {}, sumR[kBins] = {}, sumG[kBins] = {}, sumB[kBins] = {};
    double neutral = 0, total = 0;
    for(int y = 0; y < height; ++y) {
        const uint8_t* row = pixels + (size_t)y * pitch;
        for(int x = 0; x < width; ++x) {
            const uint8_t* p = row + x * 4;
            int a = p[3];
            if(a < 128) continue;
            float r = p[0] / (float)a, g = p[1] / (float)a, b = p[2] / (float)a;
            float hi = std::max({r, g, b}), lo = std::min({r, g, b});
            float sat = hi > 0 ? (hi - lo) / hi : 0;
            if(sat < 0.25f) {
                neutral += hi;
                total += hi;
                continue;
            }
            float h;
            if(hi == r) h = std::fmod((g - b) / (hi - lo) + 6.0f, 6.0f);
            else if(hi == g) h = (b - r) / (hi - lo) + 2.0f;
            else h = (r - g) / (hi - lo) + 4.0f;
            int bin = std::clamp((int)(h / 6.0f * kBins), 0, kBins - 1);
            double w = sat * hi;
            weight[bin] += w;
            sumR[bin] += r * w;
            sumG[bin] += g * w;
            sumB[bin] += b * w;
            total += w;
        }
    }
    if(total <= 0) return 0;
    auto bright = [](double r, double g, double b) {
        double hi = std::max({r, g, b, 1e-6});
        return Rgb((int)(r / hi * 255), (int)(g / hi * 255), (int)(b / hi * 255));
    };
    int count = 0;
    bool used[kBins] = {};
    while(count < max) {
        int best = -1;
        for(int i = 0; i < kBins; ++i)
            if(!used[i] && (best < 0 || weight[i] > weight[best])) best = i;
        if(best < 0 || weight[best] < total * 0.08) break;
        used[best] = true;
        shares[count] = (float)(weight[best] / total);
        out[count++] = bright(sumR[best], sumG[best], sumB[best]);
    }
    if(count < max && (count == 0 || neutral > total * 0.3)) {
        shares[count] = (float)(neutral / total);
        out[count++] = Rgb(255, 255, 255);
    }
    return count;
}

// 1 文字ぶんの形: CoreText で絵にしてアトラスに置き、インクの範囲の中心を測る。文字と種類ごとに 1 回だけ作る
const MetalRenderer::GlyphShape& MetalRenderer::Shape(char32_t ch, int cells, int style) {
    FontKind kind = KindOf(ch, cells);
    if(kind == Emoji) style = 0;
    uint64_t key = (uint64_t)ch | ((uint64_t)kind << 32) | ((uint64_t)cells << 40) | ((uint64_t)style << 48);
    auto it = shapes_.find(key);
    if(it != shapes_.end()) return it->second;

    GlyphShape shape;
    const float boxW = (float)(cells * cell_.width), boxH = (float)cell_.height;
    shape.inkCX = boxW * 0.5f;
    shape.inkCY = boxH * 0.5f;
    if(IsDefaultIgnorable(ch) || ch == U' ' || ch == 0 || !fonts_[style][kind])
        return shapes_.emplace(key, shape).first->second;

    char32_t text[1] = {ch};
    NSString* string = [[NSString alloc] initWithBytes:text length:sizeof(text) encoding:NSUTF32LittleEndianStringEncoding];
    NSMutableDictionary* attrs = [@{(NSString*)kCTFontAttributeName: (__bridge id)fonts_[style][kind],
                                    (NSString*)kCTForegroundColorFromContextAttributeName: @YES} mutableCopy];
    const bool synthBold = (style & kStyleHeavy) && synthBold_[kind];
    if(synthBold) attrs[(NSString*)kCTStrokeWidthAttributeName] = @(-3.0);
    NSAttributedString* attributed = [[NSAttributedString alloc] initWithString:string attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)attributed);
    double ascent = 0, descent = 0;
    const float advance = (float)CTLineGetTypographicBounds(line, &ascent, &descent, nullptr);
    const float penX = (boxW - advance) * 0.5f;   // セルの横の真ん中(DirectWrite の中央寄せと同じ)
    CGRect ink = CTLineGetBoundsWithOptions(line, kCTLineBoundsUseGlyphPathBounds);
    if(kind == Emoji || CGRectIsEmpty(ink) || CGRectIsNull(ink))
        ink = CGRectMake(0, -descent, advance, ascent + descent);
    // インクの範囲(セルの左上から。y は下向き)
    const float left = penX + (float)ink.origin.x, right = left + (float)ink.size.width;
    const float top = baseline_ - (float)(ink.origin.y + ink.size.height), bottom = baseline_ - (float)ink.origin.y;
    if(right > left && bottom > top) {
        shape.inkCX = (left + right) * 0.5f;
        shape.inkCY = (top + bottom) * 0.5f;
        float inkW = right - left;
        if(inkW > boxW + 1.0f && style == 0) shape.fit = boxW / inkW;
    }

    const float pad = 2.0f + (synthBold ? 2.0f : 0.0f);
    std::vector<uint8_t> emojiPixels;
    Raster(shape, kind == Emoji, left, top, right, bottom, pad, penX, [&](CGContextRef ctx, CGPoint pen) {
        CGContextSetTextPosition(ctx, pen.x, pen.y);
        CTLineDraw(line, ctx);
        if(kind == Emoji) {   // 主な色(花火の色)を読むため、絵の写しを取っておく
            const uint8_t* data = (const uint8_t*)CGBitmapContextGetData(ctx);
            emojiPixels.assign(data, data + CGBitmapContextGetBytesPerRow(ctx) * CGBitmapContextGetHeight(ctx));
        }
    });
    CFRelease(line);
    if(kind == Emoji && !emojiPixels.empty())
        shape.colorCount = DominantColors(emojiPixels.data(), (size_t)shape.aw * 4, shape.aw, shape.ah, shape.colors,
                                          shape.shares, 4);
    return shapes_.emplace(key, shape).first->second;
}

bool MetalRenderer::Raster(GlyphShape& shape, bool emoji, float left, float top, float right, float bottom, float pad,
                           float penX, const std::function<void(CGContextRef ctx, CGPoint pen)>& draw) {
    // 絵にする範囲: インクの範囲に余白をつけて、画素にそろえる
    const float rx0 = std::floor(left - pad), ry0 = std::floor(top - pad);
    const float rx1 = std::ceil(right + pad), ry1 = std::ceil(bottom + pad);
    const float k = emoji ? kEmojiSupersample : 1.0f;
    const int w = std::max(1, (int)std::ceil((rx1 - rx0) * k)), h = std::max(1, (int)std::ceil((ry1 - ry0) * k));
    Atlas& atlas = emoji ? emojiAtlas_ : glyphAtlas_;
    int ax = 0, ay = 0;
    if(!atlas.Alloc(w, h, ax, ay)) {
        atlasFull_ = true;
        return false;
    }
    const int bpp = emoji ? 4 : 1;
    std::vector<uint8_t> pixels((size_t)w * h * bpp, 0);
    CGContextRef ctx;
    if(emoji) {
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        ctx = CGBitmapContextCreate(pixels.data(), w, h, 8, w * 4, srgb, kCGImageAlphaPremultipliedLast);
        CGColorSpaceRelease(srgb);
    } else {
        ctx = CGBitmapContextCreate(pixels.data(), w, h, 8, w, nullptr, kCGImageAlphaOnly);
    }
    if(ctx) {
        CGContextSetShouldSmoothFonts(ctx, false);   // 濃さの絵(グレースケール)。色と光の量はシェーダーで
        CGContextSetAllowsAntialiasing(ctx, true);
        CGContextSetShouldAntialias(ctx, true);
        CGContextSetGrayFillColor(ctx, 1, 1);
        CGContextSetGrayStrokeColor(ctx, 1, 1);
        CGContextScaleCTM(ctx, k, k);
        // CoreGraphics は y が上向き。ベースラインは、絵の下端から (ry1 - baseline_) の所
        draw(ctx, CGPointMake(penX - rx0, (ry1 - ry0) - (baseline_ - ry0)));
        CGContextFlush(ctx);
        CGContextRelease(ctx);
    }
    [atlas.texture replaceRegion:MTLRegionMake2D(ax, ay, w, h) mipmapLevel:0 withBytes:pixels.data()
                     bytesPerRow:(NSUInteger)w * bpp];
    shape.empty = false;
    shape.emoji = emoji;
    shape.ax = ax;
    shape.ay = ay;
    shape.aw = w;
    shape.ah = h;
    shape.ox = rx0;
    shape.oy = ry0;
    shape.scale = 1.0f / k;
    return true;
}

// ---------------------------------------------------------------------------
// 合字(リガチャ)
//
// 文字の並びを CoreText で 1 行に並べ、描く代わりに、並べた結果の字形を受け取る(Windows の DirectWrite と同じ考え方)。
// フォントの前後の文字による形の置き換え(calt・liga)は、CoreText が既定でかける。
// 文字ごとに、その文字だけのときの字形と違えば、その字形の番号を形として返す。
// 半角フォントで並べた所だけを使う(フォントに無い文字を別のフォントで代わりに描いた所は、合字にしない)
// ---------------------------------------------------------------------------
int MetalRenderer::StyleOfBits(int bits) const {
    return ((bits & 1) && boldStyle_ == BoldStyle::Heavy ? kStyleHeavy : 0) | ((bits & 2) ? kStyleItalic : 0);
}

static bool SameFont(CTFontRef a, CTFontRef b) {
    if(!a || !b) return false;
    if(CFEqual(a, b)) return true;
    NSString* na = (__bridge_transfer NSString*)CTFontCopyPostScriptName(a);
    NSString* nb = (__bridge_transfer NSString*)CTFontCopyPostScriptName(b);
    return [na isEqualToString:nb] && std::fabs(CTFontGetSize(a) - CTFontGetSize(b)) < 0.01;
}

void MetalRenderer::ShapeRun(const char32_t* text, int n, int bits, uint16_t* forms) {
    for(int i = 0; i < n; ++i) forms[i] = 0;
    const int style = StyleOfBits(bits);
    CTFontRef font = fonts_[style][Narrow];
    if(n <= 0 || !font) return;
    // UTF-16 にして、UTF-16 の位置 → 文字の番号を覚える
    std::vector<unichar> units;
    std::vector<int> charOf;
    units.reserve(n);
    for(int i = 0; i < n; ++i) {
        wchar_t w[2];
        char32_t c = text[i];
        if(c >= 0x10000) {
            c -= 0x10000;
            w[0] = (wchar_t)(0xD800 + (c >> 10));
            w[1] = (wchar_t)(0xDC00 + (c & 0x3FF));
            units.push_back((unichar)w[0]);
            units.push_back((unichar)w[1]);
            charOf.push_back(i);
            charOf.push_back(i);
        } else {
            units.push_back((unichar)c);
            charOf.push_back(i);
        }
    }
    NSString* string = [NSString stringWithCharacters:units.data() length:units.size()];
    NSDictionary* attrs = @{(NSString*)kCTFontAttributeName: (__bridge id)font};
    NSAttributedString* attributed = [[NSAttributedString alloc] initWithString:string attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)attributed);
    // 文字ごとの字形の数と、最後の字形。半角フォントで並べた文字か
    std::vector<int> glyphCount(n, 0);
    std::vector<CGGlyph> glyphOf(n, 0);
    std::vector<uint8_t> primary(n, 0);
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    for(CFIndex r = 0; r < CFArrayGetCount(runs); ++r) {
        CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, r);
        CTFontRef runFont = (CTFontRef)CFDictionaryGetValue(CTRunGetAttributes(run), kCTFontAttributeName);
        const bool mine = SameFont(runFont, font);
        CFRange range = CTRunGetStringRange(run);
        for(CFIndex u = range.location; u < range.location + range.length; ++u) primary[charOf[u]] = mine;
        const CFIndex count = CTRunGetGlyphCount(run);
        std::vector<CGGlyph> glyphs(count);
        std::vector<CFIndex> indices(count);
        CTRunGetGlyphs(run, CFRangeMake(0, count), glyphs.data());
        CTRunGetStringIndices(run, CFRangeMake(0, count), indices.data());
        for(CFIndex g = 0; g < count; ++g) {
            const int ch = charOf[indices[g]];
            ++glyphCount[ch];
            glyphOf[ch] = glyphs[g];
        }
    }
    CFRelease(line);
    for(int i = 0; i < n; ++i) {
        if(!primary[i]) continue;
        if(glyphCount[i] == 0) { forms[i] = kHiddenForm; continue; }   // 前の文字とまとめて 1 つの字形になった
        if(glyphCount[i] != 1) continue;                                // 2 つ以上の字形になった: 置き換えない
        const CGGlyph glyph = glyphOf[i];
        if(glyph == kCGFontIndexInvalid) { forms[i] = kHiddenForm; continue; }
        unichar u[2];
        int length = 1;
        char32_t c = text[i];
        if(c >= 0x10000) {
            c -= 0x10000;
            u[0] = (unichar)(0xD800 + (c >> 10));
            u[1] = (unichar)(0xDC00 + (c & 0x3FF));
            length = 2;
        } else {
            u[0] = (unichar)c;
        }
        CGGlyph alone[2] = {};
        CTFontGetGlyphsForCharacters(font, u, alone, length);
        if(glyph != alone[0]) forms[i] = glyph;
    }
}

// 合字の形(字形の番号)を描くための形。送り幅をセルの真ん中に置く(1 文字の形と同じく真ん中寄せ)
const MetalRenderer::GlyphShape& MetalRenderer::FormShape(uint16_t glyph, int style) {
    const uint64_t key = (1ull << 60) | glyph | ((uint64_t)style << 16);
    auto it = shapes_.find(key);
    if(it != shapes_.end()) return it->second;
    GlyphShape shape;
    shape.inkCX = cell_.width * 0.5f;
    shape.inkCY = cell_.height * 0.5f;
    CTFontRef font = fonts_[style][Narrow];
    if(!font || glyph == kHiddenForm) return shapes_.emplace(key, shape).first->second;
    CGGlyph g = glyph;
    CGSize advanceSize{};
    CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &g, &advanceSize, 1);
    const float advance = (float)advanceSize.width;
    const float box = cell_.width * std::max(1.0f, std::round(advance / cell_.width));
    const float penX = (box - advance) * 0.5f;
    CGRect ink = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, &g, nullptr, 1);
    if(CGRectIsEmpty(ink) || CGRectIsNull(ink)) return shapes_.emplace(key, shape).first->second;   // 空白の形
    const float left = penX + (float)ink.origin.x, right = left + (float)ink.size.width;
    const float top = baseline_ - (float)(ink.origin.y + ink.size.height), bottom = baseline_ - (float)ink.origin.y;
    shape.inkCX = (left + right) * 0.5f;
    shape.inkCY = (top + bottom) * 0.5f;
    const bool synthBold = (style & kStyleHeavy) && synthBold_[Narrow];
    Raster(shape, false, left, top, right, bottom, 2.0f + (synthBold ? 2.0f : 0.0f), penX,
           [&](CGContextRef ctx, CGPoint pen) {
               if(synthBold) {   // 太字の書体が無い: 線を太らせる(1 文字の形の kCTStrokeWidthAttributeName と同じくらい)
                   CGContextSetTextDrawingMode(ctx, kCGTextFillStroke);
                   CGContextSetLineWidth(ctx, CTFontGetSize(font) * 0.03);
               }
               CTFontDrawGlyphs(font, &g, &pen, 1, ctx);
           });
    return shapes_.emplace(key, shape).first->second;
}

const MetalRenderer::GlyphShape& MetalRenderer::ShapeOf(const GlyphDraw& d, int style) {
    if(d.form != 0 && d.cells == 1) return FormShape(d.form, style);
    return Shape(d.ch, d.cells, style);
}


void MetalRenderer::InkCenter(char32_t ch, int cells, float& cx, float& cy) {
    const GlyphShape& shape = Shape(ch, cells);
    cx = shape.inkCX;
    cy = shape.inkCY;
}

int MetalRenderer::Palette(char32_t ch, Color* colors, int max) {
    if(!IsColorEmoji(ch)) return 0;
    const GlyphShape& shape = Shape(ch, 2);
    int n = std::min(max, shape.colorCount);
    if(n <= 0) return 0;
    float total = 0;
    for(int i = 0; i < n; ++i) total += shape.shares[i];
    int filled = 0;
    for(int i = 0; i < n && filled < max; ++i) {
        int slots = std::max(1, (int)std::lround(shape.shares[i] / std::max(total, 1e-6f) * max));
        if(i == n - 1) slots = std::max(1, max - filled);
        for(int k = 0; k < slots && filled < max; ++k) colors[filled++] = shape.colors[i];
    }
    return filled;
}

// ---------------------------------------------------------------------------
// 四角形を並べる
// ---------------------------------------------------------------------------
void MetalRenderer::PushQuad(Layer& layer, const Corners& p, const float uv[4][2], Rgb3 color, float alpha, Kind kind,
                             Blend blend, Image image, float param, Clip clip, float e0, float e1, float e2, float e3) {
    if(layer.batches.empty() || layer.batches.back().blend != blend || layer.batches.back().image != image)
        layer.batches.push_back({blend, image, layer.vertices.size(), 0});
    static const int order[6] = {0, 1, 2, 2, 1, 3};
    const float clipTop = clip.top - lift_, clipBottom = clip.bottom - lift_;
    for(int i : order) {
        layer.vertices.push_back({p.x[i], p.y[i] - lift_, uv[i][0], uv[i][1], color.r, color.g, color.b, alpha,
                                  (float)kind, param, clipTop, clipBottom, e0, e1, e2, e3});
    }
    layer.batches.back().count += 6;
}

MetalRenderer::Corners MetalRenderer::Transformed(float x0, float y0, float x1, float y1, float cx, float cy,
                                                  float sx, float sy, float angleDeg) {
    Corners c;
    const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
    const float rad = angleDeg * 3.14159265f / 180.0f, cs = std::cos(rad), sn = std::sin(rad);
    for(int i = 0; i < 4; ++i) {
        float dx = (xs[i] - cx) * sx, dy = (ys[i] - cy) * sy;
        c.x[i] = cx + dx * cs - dy * sn;
        c.y[i] = cy + dx * sn + dy * cs;
    }
    return c;
}

void MetalRenderer::FillRect(Layer& layer, float x0, float y0, float x1, float y1, Rgb3 color, float alpha,
                             Blend blend) {
    if(x1 <= x0 || y1 <= y0 || alpha <= 0.0f) return;
    static const float uv[4][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
    PushQuad(layer, Corners{{x0, x1, x0, x1}, {y0, y0, y1, y1}}, uv, color, alpha, kRect, blend);
}

void MetalRenderer::FillDisc(Layer& layer, float cx, float cy, float r, Rgb3 color, float alpha, float stretch,
                             float thin, float angle) {
    if(r <= 0.0f || alpha <= 0.0f) return;
    static const float uv[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    const float m = r + 1.0f;   // アンチエイリアスの縁のぶん、少し大きく
    const float s = m / r;
    float uvm[4][2];
    for(int i = 0; i < 4; ++i) { uvm[i][0] = uv[i][0] * s; uvm[i][1] = uv[i][1] * s; }
    PushQuad(layer, Transformed(cx - m, cy - m, cx + m, cy + m, cx, cy, stretch, thin, angle), uvm, color, alpha,
             kDisc, kAdd);
}

void MetalRenderer::FillGlow(Layer& layer, float cx, float cy, float inner, float outer, Rgb3 color, float peak,
                             float stretch, float thin, float angle) {
    if(outer <= inner || peak <= 0.0f) return;
    static const float uv[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    PushQuad(layer, Transformed(cx - outer, cy - outer, cx + outer, cy + outer, cx, cy, stretch, thin, angle), uv,
             color, peak, kGlow, kAdd, kNoImage, inner / outer);
}

// 文字を描く。scale はインクの中心を支点にした拡大率
void MetalRenderer::DrawGlyph(Layer& layer, const GlyphShape& shape, float x, float y, float scale, Rgb3 color,
                              float alpha, Blend blend, Clip clip) {
    if(shape.empty || alpha <= 0.0f) return;
    const Atlas& atlas = shape.emoji ? emojiAtlas_ : glyphAtlas_;
    const float x0 = x + shape.ox, y0 = y + shape.oy;
    const float x1 = x0 + shape.aw * shape.scale, y1 = y0 + shape.ah * shape.scale;
    const float u0 = (float)shape.ax / atlas.width, v0 = (float)shape.ay / atlas.height;
    const float u1 = (float)(shape.ax + shape.aw) / atlas.width, v1 = (float)(shape.ay + shape.ah) / atlas.height;
    const float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
    PushQuad(layer, Transformed(x0, y0, x1, y1, x + shape.inkCX, y + shape.inkCY, scale, scale, 0), uv, color, alpha,
             shape.emoji ? kEmoji : kGlyph, blend, kNoImage, linearLight_ ? 1.0f : 0.0f, clip);
}

void MetalRenderer::DrawTerminalGlyph(Layer& layer, const GlyphShape& shape, const GlyphDraw& d, Rgb3 color,
                                      float alpha, Blend blend, Clip clip) {
    if(shape.empty || alpha <= 0.0f) return;
    const Atlas& atlas = shape.emoji ? emojiAtlas_ : glyphAtlas_;
    const float x0 = d.x + shape.ox, y0 = d.y + shape.oy;
    const float x1 = x0 + shape.aw * shape.scale, y1 = y0 + shape.ah * shape.scale;
    const float u0 = (float)shape.ax / atlas.width, v0 = (float)shape.ay / atlas.height;
    const float u1 = (float)(shape.ax + shape.aw) / atlas.width, v1 = (float)(shape.ay + shape.ah) / atlas.height;
    const float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
    // 点 p → 縮小(インクの中心 I を支点に fit 倍)→ 拡大(支点 P に scale 倍)
    const float ix = d.x + shape.inkCX, iy = d.y + shape.inkCY;
    const float px = d.pivot ? d.x + d.pivotX : ix, py = d.pivot ? d.y + d.pivotY : iy;
    const float fit = shape.fit, scale = d.look.scale;
    Corners c;
    const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
    for(int i = 0; i < 4; ++i) {
        const float fx = ix + (xs[i] - ix) * fit, fy = iy + (ys[i] - iy) * fit;
        c.x[i] = px + (fx - px) * scale;
        c.y[i] = py + (fy - py) * scale;
    }
    PushQuad(layer, c, uv, color, alpha, shape.emoji ? kEmoji : kGlyph, blend, kNoImage, linearLight_ ? 1.0f : 0.0f, clip);
}

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void MetalRenderer::Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection) {
    auto start = std::chrono::steady_clock::now();
    if(atlasFull_) {   // アトラスが埋まった: 覚えた形を捨てて、このフレームで使うものだけ詰め直す
        atlasFull_ = false;
        shapes_.clear();
        glyphAtlas_.Reset();
        emojiAtlas_.Reset();
    }
    visual.CollectGlyphs(list_);
    scene_.Clear();
    dark_.Clear();
    bold_.Clear();
    BuildScene(screen, visual, selection);
    DrawMinimapGlow();
    DrawSelectionHandle(screen, visual, selection);
    hasDark_ = !dark_.Empty();
    hasBold_ = !bold_.Empty();

    id<MTLCommandBuffer> cb = [queue_ commandBuffer];
    Rgb3 bg = Col(kDefaultBg);
    EncodeLayer(cb, scene_, sceneRt_, true, MTLClearColorMake(bg.r, bg.g, bg.b, 1));
    if(hasDark_) {
        if(!darkRt_.texture) {
            darkRt_ = MakeTarget(width_, height_);
            for(int i = 0; i < kBloomLevels; ++i) darkChain_[i] = MakeTarget(bloom_[i].width, bloom_[i].height);
        }
        EncodeLayer(cb, dark_, darkRt_, true, MTLClearColorMake(0, 0, 0, 0));
    }
    if(hasBold_) {
        if(!boldRt_.texture) boldRt_ = MakeTarget(width_, height_);
        EncodeLayer(cb, bold_, boldRt_, true, MTLClearColorMake(0, 0, 0, 0));
    }
    PostProcess(cb);
    // HDR か SDR かの札: 後処理の後の絵へ、じかに重ねる(にじみ・目の慣れを通さない)
    overlay_.Clear();
    DrawHdrBadge();
    if(!overlay_.Empty()) EncodeLayer(cb, overlay_, output_, false, MTLClearColorMake(0, 0, 0, 0), true);

    // 書き出しと窓の絵の保存: 画面に出すのと同じ絵を、CPU で読める所へ写す
    id<MTLBuffer> frameBuffer = nil;
    const size_t rowBytes = (size_t)width_ * (hdr_ ? 8 : 4);
    if(!framePath_.empty() || !captureBase_.empty()) {
        frameBuffer = [device_ newBufferWithLength:rowBytes * height_ options:MTLResourceStorageModeShared];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:output_.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width_, height_, 1) toBuffer:frameBuffer destinationOffset:0
          destinationBytesPerRow:rowBytes destinationBytesPerImage:rowBytes * height_];
        [blit endEncoding];
    }
    id<CAMetalDrawable> drawable = nil;
    if(layer_ && !exportMode) drawable = [layer_ nextDrawable];
    if(drawable && drawable.texture.width == (NSUInteger)width_ && drawable.texture.height == (NSUInteger)height_ &&
       drawable.texture.pixelFormat == output_.texture.pixelFormat) {
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:output_.texture toTexture:drawable.texture];
        [blit endEncoding];
        [cb presentDrawable:drawable];
    }
    [cb commit];
    if(frameBuffer) {
        [cb waitUntilCompleted];
        if(!framePath_.empty()) {
            frameSaved_ = SaveFramePng(frameBuffer.contents, rowBytes, width_, height_, hdr_, hdrWhite_, framePath_);
            framePath_.clear();
        }
        if(!captureBase_.empty()) {
            std::string base, summary;
            base.swap(captureBase_);
            bool ok = SaveCapture(frameBuffer.contents, rowBytes, width_, height_, hdr_, hdrWhite_, hdrPeak_, base,
                                  summary);
            if(captured) captured(ok, summary.empty() ? base : summary);
        }
    }
    lastDrawMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    lastGlyphs_ = (int)list_.size();
}


void MetalRenderer::EncodeLayer(id<MTLCommandBuffer> cb, Layer& layer, const RenderTexture& target, bool clear,
                                MTLClearColor clearColor, bool overlay) {
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target.texture;
    pass.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = clearColor;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if(!layer.vertices.empty()) {
        id<MTLBuffer> vb = [device_ newBufferWithBytes:layer.vertices.data()
                                                length:layer.vertices.size() * sizeof(Vertex)
                                               options:MTLResourceStorageModeShared];
        float size[2] = {(float)target.width, (float)target.height};
        [enc setVertexBuffer:vb offset:0 atIndex:0];
        [enc setVertexBytes:size length:sizeof(size) atIndex:1];
        [enc setFragmentTexture:glyphAtlas_.texture atIndex:0];
        [enc setFragmentTexture:emojiAtlas_.texture atIndex:1];
        for(const Batch& b : layer.batches) {
            [enc setRenderPipelineState:overlay ? overlayPipelines_[hdr_ ? 1 : 0] : quadPipelines_[b.blend]];
            id<MTLTexture> image = b.image == kMinimapImage ? minimapTexture_
                                 : b.image == kMinimapGlowImage ? minimapGlowTexture_ : dummy_;
            [enc setFragmentTexture:image ? image : dummy_ atIndex:2];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:b.first vertexCount:b.count];
        }
    }
    [enc endEncoding];
}

// 下線(win32/renderer.cpp の DrawUnderlines と同じ)
void MetalRenderer::DrawUnderlines(const TerminalScreen& screen) {
    const float t = underlineThickness_, cw = (float)cell_.width;
    for(int y = 0; y < screen.Rows(); ++y) {
        const float top = y * cell_.height + underlineTop_;
        for(int x = 0; x < screen.Columns();) {
            const TerminalCell& first = screen.CellAt(x, y);
            const uint8_t kind = first.underline;
            const Color color = first.underlineColored ? first.underlineColor : first.fg;
            int end = x + 1;
            while(end < screen.Columns()) {
                const TerminalCell& c = screen.CellAt(end, y);
                if(c.underline != kind || (c.underlineColored ? c.underlineColor : c.fg) != color) break;
                ++end;
            }
            if(kind != kUnderlineNone) {
                const float x0 = x * cw, x1 = end * cw;
                const Rgb3 col = Col(color);
                if(kind == kUnderlineDouble) {
                    float lower = std::min(top + 2 * t, (y + 1) * cell_.height - t);
                    FillRect(scene_, x0, lower - 2 * t, x1, lower - t, col, 1, kOver);
                    FillRect(scene_, x0, lower, x1, lower + t, col, 1, kOver);
                } else if(kind == kUnderlineDotted || kind == kUnderlineDashed) {
                    const float on = kind == kUnderlineDotted ? t : std::max(2.0f, cw * 0.5f);
                    const float period = kind == kUnderlineDotted ? 2 * t : cw;
                    for(float a = std::floor(x0 / period) * period; a < x1; a += period) {
                        float l = std::max(a, x0), r = std::min(a + on, x1);
                        if(r > l) FillRect(scene_, l, top, r, top + t, col, 1, kOver);
                    }
                } else if(kind == kUnderlineCurly) {
                    // 波線: 1 セルで 1 つの波。細い縦長の四角形を並べて描く
                    const float amp = std::max(1.0f, t);
                    const float mid = std::min(top + t * 0.5f + amp * 0.5f, (y + 1) * cell_.height - amp - t * 0.5f);
                    for(float px = x0; px < x1; px += 1.0f) {
                        float a = mid + amp * std::sin(px / cw * 6.2831853f);
                        float b = mid + amp * std::sin(std::min(px + 1.0f, x1) / cw * 6.2831853f);
                        FillRect(scene_, px, std::min(a, b) - t * 0.5f, std::min(px + 1.0f, x1), std::max(a, b) + t * 0.5f,
                                 col, 1, kOver);
                    }
                } else {
                    FillRect(scene_, x0, top, x1, top + t, col, 1, kOver);
                }
            }
            x = end;
        }
    }
}

// HDR の絵に描くもの(win32/renderer.cpp の DrawScene と同じ中身・順番)
void MetalRenderer::BuildScene(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection) {
    const float lift = visual.LiftPx();
    lift_ = lift;
    // セルの背景と選択
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            bool selected = selection.ContainsCell(screen, x, y);
            if(cell.bg == kDefaultBg && !selected) continue;
            FillRect(scene_, (float)(x * cell_.width), (float)(y * cell_.height), (float)((x + 1) * cell_.width),
                     (float)((y + 1) * cell_.height), Col(selected ? kSelectionBg : cell.bg), 1, kOver);
        }
    }

    // IME の変換中の文字列の並びと動き
    const CompositionView& comp = composition_;
    const bool composing = comp.active && !comp.text.empty();
    const double now = NowSeconds();
    float seconds = lastScene_ >= 0 ? (float)(now - lastScene_) : 0.0f;
    lastScene_ = now;
    seconds = std::clamp(seconds, 0.0f, 0.05f);
    const int columns = screen.Columns();
    int shiftRowTop = 0, shiftRowBottom = -1;
    int overlapRowEnd = -1;
    float shiftFrom = 0;
    float totalCells = 0, targetFrom = 0, targetTo = 0;
    bool hasTarget = false;
    if(composing) {
        const int startCol = screen.CursorX(), startRow = screen.CursorY() + screen.ViewOffset();
        LayoutComposition(comp, startCol, startRow, columns, compCells_);
        const CompositionCell& end = compCells_[comp.text.size()];
        float shiftTarget = (float)((end.row - startRow) * columns + end.col - startCol);
        for(size_t i = 0; i < comp.text.size(); ++i) {
            if(comp.target[i]) {
                if(!hasTarget) targetFrom = totalCells;
                hasTarget = true;
                targetTo = totalCells + compCells_[i].cells;
            }
            totalCells += compCells_[i].cells;
        }
        if(!wasComposing_) { compShift_ = 0; underlineEnd_ = 0; glint_ = 0; }
        else if(comp.gone != lastComp_.gone) {
            // 先頭の何文字かが本物の文字になり、始まりがその分だけ後ろへ動いた: 見えている位置を変えない
            const float d = (float)(comp.gone - lastComp_.gone);
            for(float* v : {&compShift_, &underlineEnd_, &targetStart_, &targetEnd_}) *v = std::max(0.0f, *v - d);
        }
        if(hasTarget && !hadTarget_) { targetStart_ = targetEnd_ = targetFrom; pulse_ = 0; }
        if(!hasTarget && hadTarget_) glint_ = 0;
        if(!wasComposing_ || comp.text != lastComp_.text || comp.caret != lastComp_.caret ||
           comp.target != lastComp_.target || comp.clauseStart != lastComp_.clauseStart || comp.gone != lastComp_.gone) {
            lastComp_ = comp;
            compIdle_ = 0;
        } else {
            compIdle_ += seconds;
        }
        const bool idle = compIdle_ >= tune_.imeIdleStop;
        float k = 1.0f - std::exp(-seconds / 0.045f);
        bool moving = false;
        auto approach = [&](float& v, float target) {
            v += (target - v) * k;
            if(std::fabs(target - v) < 0.01f) v = target; else moving = true;
        };
        approach(compShift_, shiftTarget);
        approach(underlineEnd_, totalCells);
        if(hasTarget) { approach(targetStart_, targetFrom); approach(targetEnd_, targetTo); }
        const float kGlintPeriod = 1.8f;
        bool resting = false;
        if(!hasTarget) {
            if(idle && glint_ >= 0.6f) resting = true;
            else glint_ = std::fmod(glint_ + seconds / kGlintPeriod, 1.0f);
        } else {
            float phase = std::fmod(pulse_, tune_.imePulsePeriod);
            if(idle && (phase == 0.0f || phase + seconds >= tune_.imePulsePeriod)) { pulse_ = 0; resting = true; }
            else pulse_ = std::fmod(pulse_ + seconds, 1000.0f);
        }
        compAnimating_ = moving || !resting;
        shiftRowTop = shiftRowBottom = startRow;
        while(shiftRowBottom + 1 < screen.Rows() && screen.RowWrapped(shiftRowBottom)) ++shiftRowBottom;
        shiftFrom = (float)(startRow * columns + startCol);
        float lastIndex = -1;
        for(int row = shiftRowBottom; row >= shiftRowTop && lastIndex < 0; --row) {
            if(row < 0 || row >= screen.Rows()) continue;
            for(int col = columns - 1; col >= 0; --col) {
                if(row * columns + col < shiftFrom) break;
                if(screen.CellAt(col, row).id != 0) { lastIndex = (float)(row * columns + col); break; }
            }
        }
        int reach = end.row;
        if(lastIndex >= 0) reach = std::max(reach, (int)std::floor((lastIndex + compShift_) / columns));
        if(reach > shiftRowBottom) overlapRowEnd = std::min(reach, screen.Rows() - 1);
    } else {
        compShift_ = 0;
        compAnimating_ = false;
    }
    wasComposing_ = composing;
    hadTarget_ = composing && hasTarget;

    // 文字
    const float kOverlapDim = tune_.imeOverlapDim;
    const Rgb3 kOverlapTint{tune_.imeOverlapTintR, tune_.imeOverlapTintG, tune_.imeOverlapTintB};
    for(GlyphDraw d : list_) {
        if(d.look.alpha <= 0.0f) continue;
        const bool emoji = d.cells == 2 && IsColorEmoji(d.ch);
        const int style = emoji ? 0 : StyleOfBits((d.bold ? 1 : 0) | (d.italic ? 2 : 0));
        const GlyphShape& shape = ShapeOf(d, style);
        if(shape.empty) continue;
        bool overlapped = false;
        if(compShift_ > 0.0f) {
            float row = std::floor(d.y / cell_.height + 0.5f), col = std::floor(d.x / cell_.width + 0.5f);
            if(row >= shiftRowTop && row <= shiftRowBottom && row * columns + col >= shiftFrom) {
                float newCol, newRow;
                ShiftCell(col, row, compShift_, columns, newCol, newRow);
                d.x += (newCol - col) * cell_.width;
                d.y += (newRow - row) * cell_.height;
            } else if(row > shiftRowBottom && row <= overlapRowEnd) {
                d.look.alpha *= kOverlapDim;
                overlapped = true;
            }
        }
        Color color = d.bold && boldStyle_ == BoldStyle::Bright ? TerminalScreen::BrightOf(d.look.color) : d.look.color;
        Rgb3 ink = Col(color, d.look.intensity);
        if(overlapped) ink = {ink.r * kOverlapTint.r, ink.g * kOverlapTint.g, ink.b * kOverlapTint.b};
        const float alpha = std::clamp(d.look.alpha, 0.0f, 1.0f);
        Clip clip = kNoClip;
        if(d.clipped) clip = Clip{d.clipTop, d.clipBottom};
        // 太字(光): 背景との明るさの差を強める。負の分は闇の絵へ、足した光は光の絵へ回す
        if(d.bold && boldStyle_ == BoldStyle::Light && !emoji) {
            int col = (int)std::floor(d.x / cell_.width + 0.5f), row = (int)std::floor(d.y / cell_.height + 0.5f);
            Color under = kDefaultBg;
            if(row >= 0 && row < screen.Rows() && col >= 0 && col < columns)
                under = selection.ContainsCell(screen, col, row) ? kSelectionBg : screen.CellAt(col, row).bg;
            Rgb3 bg = Col(under);
            const float contrast = tune_.boldContrast;
            auto boost = [contrast](float f, float b) { return b + (f - b) * contrast; };
            Rgb3 n{boost(ink.r, bg.r), boost(ink.g, bg.g), boost(ink.b, bg.b)};
            Rgb3 dark{std::max(-n.r, 0.0f), std::max(-n.g, 0.0f), std::max(-n.b, 0.0f)};
            Rgb3 lit{std::max(n.r, 0.0f), std::max(n.g, 0.0f), std::max(n.b, 0.0f)};
            const float animating = std::clamp((d.look.intensity - 1.0f) * 4.0f, 0.0f, 1.0f);
            Rgb3 extra{std::max(lit.r - ink.r, 0.0f) * (1 - animating), std::max(lit.g - ink.g, 0.0f) * (1 - animating),
                       std::max(lit.b - ink.b, 0.0f) * (1 - animating)};
            ink = {lit.r - extra.r, lit.g - extra.g, lit.b - extra.b};
            if(dark.r + dark.g + dark.b > 0.0f) DrawTerminalGlyph(dark_, shape, d, dark, alpha, kAdd, clip);
            if(extra.r + extra.g + extra.b > 0.0f) DrawTerminalGlyph(bold_, shape, d, extra, alpha, kAdd, clip);
        }
        if(shape.emoji) {
            const float k = d.look.intensity;
            DrawTerminalGlyph(scene_, shape, d, Rgb3{k, k, k}, std::clamp(d.look.alpha * d.look.fade, 0.0f, 1.0f),
                              kOver, clip);
        } else {
            DrawTerminalGlyph(scene_, shape, d, ink, alpha, kOver, clip);
        }
    }
    DrawUnderlines(screen);

    // パーティクル(加算)
    visual.CollectParticles(particles_);
    for(ParticleDraw p : particles_) {
        if(p.alphaIsLight && !linearLight_) p.alpha = std::pow(std::max(p.alpha, 0.0f), 1.0f / 2.2f);
        if(p.alpha <= 0.0f || p.radius <= 0.0f) continue;
        const float sparkBoost = p.firework ? tune_.sparkBoost : 1.0f;
        const float sparkHalo = p.firework ? tune_.sparkHalo : 1.0f;
        const Rgb3 c = Col(p.color, p.intensity * sparkBoost);
        const float outer = p.radius * p.halo * sparkHalo;
        if(linearLight_) {
            FillGlow(scene_, p.x, p.y, p.radius, outer, c,
                     p.alpha * tune_.glowPeak * (p.firework ? tune_.sparkGlow : 1.0f), p.stretch, p.thin, p.angle);
        } else {
            FillDisc(scene_, p.x, p.y, outer, c,
                     std::clamp(p.alpha * (p.firework ? tune_.glowPeak * tune_.sparkGlow : 0.18f), 0.0f, 1.0f),
                     p.stretch, p.thin, p.angle);
        }
        FillDisc(scene_, p.x, p.y, p.radius, c, std::clamp(p.alpha, 0.0f, 1.0f), p.stretch, p.thin, p.angle);
    }

    lift_ = 0;   // ベルとミニマップは、ウインドウに付いたもの

    // ベル
    BellDraw bell = visual.Bell();
    leak_ = LeakParams{};
    shock_ = BellShockAt(bell, (float)width_, (float)height_, cell_.Scale(), tune_.bellShock, tune_.bellShockSize,
                          tune_.bellDaze);
    if(bell.active) {
        const float w = (float)width_, h = (float)height_;
        if(bell.leak > 0.0f) {
            for(int i = 0; i < 2; ++i) {
                const LeakBlob& b = bell.blobs[i];
                if(b.rx <= 0.0f || b.ry <= 0.0f) continue;
                float rad = b.angle * 3.14159265f / 180.0f;
                Rgb3 c = Col(b.color, tune_.bellLeak * bell.leak);
                leak_.shape[i][0] = b.x;
                leak_.shape[i][1] = b.y;
                leak_.shape[i][2] = b.rx * bell.leakScale;
                leak_.shape[i][3] = b.ry * bell.leakScale;
                leak_.misc[i][0] = std::cos(rad);
                leak_.misc[i][1] = std::sin(rad);
                leak_.misc[i][2] = b.seed;
                leak_.color[i][0] = c.r;
                leak_.color[i][1] = c.g;
                leak_.color[i][2] = c.b;
                leak_.active = 1.0f;
            }
            leak_.time = bell.progress;
        }
        if(bell.edge > 0.0f) {
            const Rgb3 c = Col(Rgb(170, 200, 255), 3.0f * tune_.bellBoost);
            const int bands = 12;
            const float bandWidth = 2.0f;
            for(int i = 0; i < bands; ++i) {
                float a = std::clamp(bell.edge * (1.0f - (float)i / bands) * (1.0f - (float)i / bands), 0.0f, 1.0f);
                float o = i * bandWidth;
                FillRect(scene_, o, o, w - o, o + bandWidth, c, a, kAdd);
                FillRect(scene_, o, h - o - bandWidth, w - o, h - o, c, a, kAdd);
                FillRect(scene_, o, o + bandWidth, o + bandWidth, h - o - bandWidth, c, a, kAdd);
                FillRect(scene_, w - o - bandWidth, o + bandWidth, w - o, h - o - bandWidth, c, a, kAdd);
            }
        }
        if(bell.radius > 0.0f && bell.intensity > 0.0f) {
            const Rgb3 c = Col(Rgb(255, 255, 255), bell.intensity * tune_.bellBoost);
            const float centers[2][2] = {{bell.cursorX, bell.cursorY}, {bell.cx, bell.cy}};
            for(const auto& p : centers) {
                if(linearLight_) {
                    FillGlow(scene_, p[0], p[1], bell.radius, bell.radius * 3.0f, c, tune_.glowPeak);
                    FillDisc(scene_, p[0], p[1], bell.radius, c, 1.0f);
                    continue;
                }
                FillDisc(scene_, p[0], p[1], bell.radius * 3.0f, c, 0.12f);
                FillDisc(scene_, p[0], p[1], bell.radius * 1.6f, c, 0.35f);
                FillDisc(scene_, p[0], p[1], bell.radius, c, 1.0f);
            }
        }
    }

    // スクロールバッファをさかのぼって見ている間: ミニマップか細いつまみ
    minimapShown_ = false;
    // いまの画面を見ていても、見えていない所から続く範囲をドラッグで選んでいる間は出す
    bool selectingBeyond = false;
    if(selection.active && selection.dragging) {
        int sx, sy, ex, ey;
        selection.Normalized(sx, sy, ex, ey);
        selectingBeyond = sy < 0 || ey >= screen.Rows();
    }
    const bool wantMinimap = (screen.ViewOffset() > 0 || selectingBeyond) && tune_.minimapEnable >= 0.5f;
    StepMinimapFade(wantMinimap);
    if(tune_.minimapEnable >= 0.5f) {
        if(minimapFade_ > 0.0f) DrawMinimap(screen, selection, wantMinimap);
    } else if(screen.ViewOffset() > 0) {
        float total = (float)(screen.HistorySize() + screen.Rows());
        float h = (float)height_;
        float top = h * (screen.HistorySize() - screen.ViewOffset()) / total;
        float bottom = top + std::max(8.0f, h * screen.Rows() / total);
        Rgb3 c = Col(Rgb(150, 170, 220));
        FillRect(scene_, (float)width_ - 5, 0, (float)width_, h, c, 0.15f, kOver);
        FillRect(scene_, (float)width_ - 5, top, (float)width_, std::min(h, bottom), c, 0.7f, kOver);
    }

    lift_ = lift;

    // カーソルと IME の飾り
    const float s = cell_.Scale();
    auto Px = [s](float v) { return std::max(1.0f, std::round(v * s)); };
    const float cursorBottomCut = Px(2.0f);
    const float cursorH = cell_.height - cursorBottomCut;
    const float smallInsetX = Px(1.0f), smallInsetY = Px(3.0f);
    // 縦棒のカーソルは、見つけやすいように上下の行へ少しはみ出させる(加算で重ねるので、隣の行の文字は隠れない)
    const float barTop = Px(3.0f), barBottom = cell_.height + Px(3.0f);
    const Color cursorColor = imeOn_ ? kImeCursorColor : kSelectionBg;

    if(composing) {
        const size_t n = comp.text.size();
        const float cw = (float)cell_.width, ch = (float)cell_.height;
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = c.col * cw, y = c.row * ch;
            FillRect(scene_, x, y, x + c.cells * cw, y + ch, Col(kCompositionBg), 1, kOver);
        }
        if(hasTarget) {
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    FillRect(scene_, c0 * cw, row * ch, c1 * cw, (row + 1) * ch, Col(kCompositionTargetBg), 1, kOver);
                });
        } else {
            const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)n)];
            float cx = c.col * cw, cy = c.row * ch, w = c.cells * cw;
            float insetX = visual.CursorLarge() ? 0.0f : smallInsetX;
            float insetY = visual.CursorLarge() ? 0.0f : smallInsetY;
            FillRect(scene_, cx + insetX, cy + insetY, cx + w - insetX, cy + cursorH - insetY,
                     Col(cursorColor, cursorIntensity_), 1, kOver);
        }
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            const GlyphShape& shape = Shape(comp.text[i], c.cells);
            const float x = (float)(c.col * cell_.width), y = (float)(c.row * cell_.height);
            DrawGlyph(scene_, shape, x, y, shape.fit, shape.emoji ? Rgb3{1, 1, 1} : Col(kDefaultFg), 1, kOver);
        }
        const float thinLine = Px(1.0f), thickLine = Px(2.0f), gap = Px(1.0f), slice = Px(2.0f);
        const float lineBottom = ch - Px(2.0f);
        const float glintWidth = 10.0f * s;
        auto glintAt = [&](float spanPx, float phase01) {
            float phase = phase01 / 0.6f;
            return phase < 1.0f ? -glintWidth + phase * (spanPx + 2 * glintWidth) : -1e6f;
        };
        const float readingGlint = hasTarget ? -1e6f : glintAt(underlineEnd_ * cw, glint_);
        float clauseFrom = 0, u = 0;
        for(size_t i = 0; i < n; ++i) {
            u += compCells_[i].cells;
            if(i + 1 < n && !comp.clauseStart[i + 1]) continue;
            float a = clauseFrom, b = u;
            clauseFrom = u;
            ForEachCompositionPiece(compCells_, n, a, std::min(b, underlineEnd_),
                [&](float c0, float c1, int row, float s0, float e) {
                    float left = c0 * cw + (s0 <= a ? gap : 0.0f);
                    float right = c1 * cw - (e >= b ? gap : 0.0f);
                    if(right <= left) return;
                    float top = row * ch + lineBottom - thinLine;
                    if(hasTarget) {
                        FillRect(scene_, left, top, right, top + thinLine, Col(kDefaultFg), 1, kOver);
                        return;
                    }
                    for(float x = left; x < right; x += slice) {
                        float along = s0 * cw + (x - c0 * cw) + slice * 0.5f;
                        float d = (along - readingGlint) / glintWidth;
                        FillRect(scene_, x, top, std::min(x + slice, right), top + thinLine,
                                 Col(kDefaultFg, 1.6f + 4.4f * std::exp(-d * d)), 1, kOver);
                    }
                });
        }
        if(hasTarget) {
            float wave = 0.5f - 0.5f * std::cos(pulse_ * 6.2831853f / tune_.imePulsePeriod);
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    float top = row * ch + lineBottom - thickLine;
                    FillRect(scene_, c0 * cw, top, c1 * cw, top + thickLine, Col(kDefaultFg, 1.0f + 1.6f * wave), 1,
                             kOver);
                });
        }
    }
    // カーソル(加算で重ねる)と影のカーソル
    const float cursorW = visual.CursorDrawWidth();   // 合字の途中では細い縦棒
    if(!composing && visual.GhostAlpha() > 0.0f) {
        const float kGhostBright = tune_.ghostBright, kGhostFill = tune_.ghostFill;
        float k = std::clamp(visual.GhostAlpha(), 0.0f, 1.0f);
        float gx = std::floor(visual.GhostDrawX() + 0.5f), gy = std::floor(visual.GhostDrawY() + 0.5f);
        float gw = (float)(visual.GhostCells() * cell_.width), gh = cursorH;
        const bool bar = visual.GhostBar();
        if(bar) {
            gw = visual.CursorBarWidth();
            gx -= std::floor(gw * 0.5f);
        }
        float edge = std::max(1.0f, std::round(2.0f * cell_.Scale()));
        Rgb3 c = Col(cursorColor, cursorIntensity_ * kGhostBright * (bar ? kBarBright : 1.0f));
        if(bar) {
            FillRect(scene_, gx, gy - barTop, gx + gw, gy + barBottom, c, k, kAdd);
        } else {
            FillRect(scene_, gx + edge, gy + edge, gx + gw - edge, gy + gh - edge, c, k * kGhostFill, kAdd);
            FillRect(scene_, gx, gy, gx + gw, gy + edge, c, k, kAdd);
            FillRect(scene_, gx, gy + gh - edge, gx + gw, gy + gh, c, k, kAdd);
            FillRect(scene_, gx, gy + edge, gx + edge, gy + gh - edge, c, k, kAdd);
            FillRect(scene_, gx + gw - edge, gy + edge, gx + gw, gy + gh - edge, c, k, kAdd);
        }
    }
    around_ = false;
    if(composing && !compCells_.empty()) {
        const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)comp.text.size())];
        around_ = true;
        aroundX_ = (c.col + c.cells * 0.5f) * cell_.width;
        aroundY_ = (c.row + 0.5f) * cell_.height - lift;
    } else if(!composing && visual.CursorDrawn()) {
        around_ = true;
        aroundX_ = visual.CursorDrawLeft() + cursorW * 0.5f;
        aroundY_ = visual.CursorDrawY() + cell_.height * 0.5f;
    }
    if(!composing && visual.CursorDrawn()) {
        float cx = std::floor(visual.CursorDrawLeft() + 0.5f), cy = std::floor(visual.CursorDrawY() + 0.5f);
        const float bar = visual.CursorBar();
        float insetX = visual.CursorLarge() ? 0.0f : smallInsetX * (1.0f - bar);
        float insetY = visual.CursorLarge() ? 0.0f : smallInsetY;
        const float stretch = visual.CursorStretch();   // 縦棒になる瞬間は、上下へ大きく伸びる
        const float top = cy - barTop * bar - stretch;
        const float bottom = cy + cursorH + (barBottom - cursorH) * bar + stretch;
        FillRect(scene_, cx + insetX, top + insetY, cx + cursorW - insetX, bottom - insetY,
                 Col(cursorColor, cursorIntensity_ * (1.0f + (kBarBright - 1.0f) * bar * bar)), 1, kAdd);
    }
    lift_ = 0;
}

// ---------------------------------------------------------------------------
// ミニマップ(win32/renderer.cpp の DrawMinimap と同じ)
// ---------------------------------------------------------------------------
void MetalRenderer::StepMinimapFade(bool want) {
    double now = NowSeconds();
    float dt = minimapLast_ >= 0 ? (float)(now - minimapLast_) : 0.0f;
    minimapLast_ = now;
    // 帯は、ミニマップが出切った後も落ち着くまで動かす(ここも 0 にすると目標に届かず、いつまでも描き続ける)。
    // 止まっていたところからドラッグで動き出すときに飛ばないよう、1 フレームぶんで抑える
    const float bandDt = minimapFade_ <= 0.0f ? 0.0f : std::clamp(dt, 0.0f, 1.0f / 30.0f);
    if(minimapFade_ <= 0.0f || minimapFade_ >= 1.0f) dt = 0.0f;
    dt = std::min(dt, 0.1f);
    if(want && minimapFade_ <= 0.0f) minimapBandLevel_ = tune_.minimapBandFlash;
    minimapDt_ = bandDt;
    minimapWant_ = want;
    if(want) minimapFade_ = tune_.minimapInSec <= 0.0f ? 1.0f : std::min(1.0f, minimapFade_ + dt / tune_.minimapInSec);
    else minimapFade_ = tune_.minimapOutSec <= 0.0f ? 0.0f : std::max(0.0f, minimapFade_ - dt / tune_.minimapOutSec);
    if(want && minimapFade_ <= 0.0f) minimapFade_ = 1e-4f;
    if(!want && minimapFade_ >= 1.0f) minimapFade_ = 1.0f - 1e-4f;
}

bool MetalRenderer::MinimapLineAt(int x, int y, bool clampY, int& line) const {
    if(!minimapShown_) return false;
    if(x < minimapRect_[0] || x > minimapRect_[2]) { if(!clampY) return false; }
    if(!clampY && (y < minimapRect_[1] || y > minimapRect_[3])) return false;
    float t = (y - minimapRect_[1]) / std::max(1.0f, minimapRect_[3] - minimapRect_[1]);
    line = std::clamp((int)(t * minimapTotal_), 0, std::max(0, minimapTotal_ - 1));
    return true;
}

void MetalRenderer::DrawMinimap(const TerminalScreen& screen, const Selection& selection, bool active) {
    const int cols = screen.Columns();
    const int total = screen.HistorySize() + screen.Rows();
    if(cols <= 0 || total <= 0) return;
    const float s = cell_.Scale();
    const int w = std::max(1, (int)std::lround(cols * tune_.minimapColumnPx * s));
    const float margin = std::round(6.0f * s);
    const int maxH = std::max(1, (int)(height_ - margin * 2));
    const int linePx = std::max(1, std::min((int)std::lround(tune_.minimapLinePx * s), maxH / total));
    const int h = total * linePx <= maxH ? total * linePx : maxH;
    if(w <= 0 || h <= 0 || w > width_ / 2) return;

    std::unordered_map<uint32_t, std::array<uint16_t, 4>> colors;
    auto half = [&](Color c, float mixWithBg) -> const std::array<uint16_t, 4>& {
        uint32_t key = (uint32_t)c ^ ((uint32_t)(mixWithBg * 255) << 24);
        auto it = colors.find(key);
        if(it != colors.end()) return it->second;
        Rgb3 f = Col(c), b = Col(kDefaultBg);
        std::array<uint16_t, 4> v{FloatToHalf(b.r + (f.r - b.r) * mixWithBg), FloatToHalf(b.g + (f.g - b.g) * mixWithBg),
                                  FloatToHalf(b.b + (f.b - b.b) * mixWithBg), FloatToHalf(1.0f)};
        return colors.emplace(key, v).first->second;
    };
    auto vivid = [](Color c) {
        int hi = std::max({(int)RedOf(c), (int)GreenOf(c), (int)BlueOf(c)});
        int lo = std::min({(int)RedOf(c), (int)GreenOf(c), (int)BlueOf(c)});
        return hi - lo >= 48;
    };
    auto inkMix = [](char32_t ch) -> float {
        if((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF) || (ch >= 0xF900 && ch <= 0xFAFF) ||
           (ch >= 0x20000 && ch <= 0x3FFFF)) return 0.24f;
        if((ch >= 0x3041 && ch <= 0x30FF) || (ch >= 0xFF66 && ch <= 0xFF9F)) return 0.19f;
        if((ch >= U'A' && ch <= U'Z') || (ch >= U'a' && ch <= U'z') || (ch >= 0xC0 && ch <= 0x24F) ||
           (ch >= 0xFF21 && ch <= 0xFF5A)) return 0.15f;
        if((ch >= U'0' && ch <= U'9') || (ch >= 0xFF10 && ch <= 0xFF19)) return 0.12f;
        return 0.08f;
    };
    auto cellColor = [&](const TerminalCell& cell, Color& out, float& mix) -> int {
        bool ink = cell.id != 0 || (cell.ch != U' ' && cell.ch != 0x3000 && cell.ch != 0 && cell.width != 0);
        if(cell.ch == 0x3000) ink = false;
        int light = 0;
        if(ink && vivid(cell.fg)) { out = cell.fg; mix = 1.0f; light = 3000; }
        else if(cell.bg != kDefaultBg) { out = cell.bg; mix = 0.8f; light = 2000; }
        else if(ink) { out = cell.fg; mix = inkMix(cell.ch); light = 1000 + (int)(mix * 100); }
        else return -1;
        return light + RedOf(out) * 2 + GreenOf(out) * 3 + BlueOf(out);
    };
    const std::array<uint16_t, 4> clear{0, 0, 0, 0};
    minimapPixels_.assign((size_t)w * h * 4, 0);
    const bool glow = tune_.minimapGlow > 0.0f;
    std::unordered_map<uint32_t, std::array<uint16_t, 4>> glowColors;
    auto glowHalf = [&](Color c) -> const std::array<uint16_t, 4>& {
        auto it = glowColors.find(c);
        if(it != glowColors.end()) return it->second;
        Rgb3 f = Col(c, tune_.minimapGlow);
        std::array<uint16_t, 4> v{FloatToHalf(f.r), FloatToHalf(f.g), FloatToHalf(f.b), FloatToHalf(0.0f)};
        return glowColors.emplace(c, v).first->second;
    };
    if(glow) minimapGlowPixels_.assign((size_t)w * h * 4, 0);
    bool anyGlow = false;
    for(int py = 0; py < h; py += (total * linePx <= maxH ? linePx : 1)) {
        int a, b;
        if(total * linePx <= maxH) { a = py / linePx; b = a + 1; }
        else { a = (int)((long long)py * total / h); b = std::max(a + 1, (int)((long long)(py + 1) * total / h)); }
        const int samples = std::min(b - a, 4);
        int lastCa = -1, best = -1;
        Color color = kDefaultBg;
        float mix = 1.0f;
        for(int px = 0; px < w; ++px) {
            const int ca = (int)((long long)px * cols / w);
            const int cb = std::max(ca + 1, (int)((long long)(px + 1) * cols / w));
            if(ca != lastCa) {
                lastCa = ca;
                best = -1;
                color = kDefaultBg;
                mix = 1.0f;
                for(int x = ca; x < cb; ++x) {
                    for(int k = 0; k < samples; ++k) {
                        int line = a + (int)((long long)(b - a) * k / samples);
                        const TerminalCell& raw = screen.LineCell(line, x);
                        const TerminalCell& cell = raw.width == 0 && x > 0 ? screen.LineCell(line, x - 1) : raw;
                        Color c;
                        float m = 1.0f;
                        int score = cellColor(cell, c, m);
                        if(score > best) { best = score; color = c; mix = m; }
                    }
                }
            }
            const std::array<uint16_t, 4>& v = best < 0 ? clear : half(color, mix);
            const bool lit = glow && best >= 3000;
            const std::array<uint16_t, 4>* gv = lit ? &glowHalf(color) : nullptr;
            anyGlow |= lit;
            const int rows = total * linePx <= maxH ? linePx : 1;
            for(int dy = 0; dy < rows && py + dy < h; ++dy) {
                if(rows >= 3 && dy == rows - 1) continue;
                size_t at = (((size_t)(py + dy) * w) + px) * 4;
                std::copy(v.begin(), v.end(), &minimapPixels_[at]);
                if(gv) std::copy(gv->begin(), gv->end(), &minimapGlowPixels_[at]);
            }
        }
    }
    auto upload = [&](__strong id<MTLTexture>& tex, const std::vector<uint16_t>& pixels) {
        if(!tex || (int)tex.width != w || (int)tex.height != h) {
            MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                         width:w height:h mipmapped:NO];
            d.usage = MTLTextureUsageShaderRead;
            tex = [device_ newTextureWithDescriptor:d];
        }
        [tex replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:pixels.data() bytesPerRow:(NSUInteger)w * 8];
    };
    upload(minimapTexture_, minimapPixels_);
    minimapW_ = w;
    minimapH_ = h;
    minimapGlowAny_ = false;
    if(anyGlow) {
        upload(minimapGlowTexture_, minimapGlowPixels_);
        minimapGlowAny_ = true;
    }

    const float f = minimapFade_;
    const float ease = f * f * (3.0f - 2.0f * f);
    const float slide = std::round((1.0f - ease) * 18.0f * s);
    const float x0 = width_ - w - margin + slide, y0 = margin;
    const float pad = std::round(4.0f * s);
    minimapShown_ = active;
    minimapRect_[0] = x0 - pad;
    minimapRect_[1] = y0;
    minimapRect_[2] = x0 + w + pad;
    minimapRect_[3] = y0 + h;
    minimapTotal_ = total;
    // 下地: 暗い半透明の板(角を丸める)
    {
        const float l = x0 - pad, t = y0 - pad, r = x0 + w + pad, b = y0 + h + pad;
        const float cx = (l + r) * 0.5f, cy = (t + b) * 0.5f;
        const float uv[4][2] = {{l - cx, t - cy}, {r - cx, t - cy}, {l - cx, b - cy}, {r - cx, b - cy}};
        PushQuad(scene_, Corners{{l, r, l, r}, {t, t, b, b}}, uv, Col(Rgb(8, 10, 16)), tune_.minimapOpacity * ease,
                 kRoundRect, kOver, kNoImage, 0, kNoClip, (r - l) * 0.5f, (b - t) * 0.5f, pad);
    }
    {
        const float uv[4][2] = {{0, 0}, {(float)w, 0}, {0, (float)h}, {(float)w, (float)h}};
        PushQuad(scene_, Corners{{x0, x0 + w, x0, x0 + w}, {y0, y0, y0 + h, y0 + h}}, uv, Rgb3{1, 1, 1}, ease, kImage,
                 kOver, kMinimapImage);
    }
    // 選択した範囲: 青い帯を重ね、左の縁に線を引く(線の光は DrawMinimapGlow)。1 行だけでも見えるよう、高さは 2 px 以上
    std::fill(std::begin(minimapSelectionRect_), std::end(minimapSelectionRect_), 0.0f);
    if(selection.active && tune_.minimapSelection > 0.0f) {
        int sx, sy, ex, ey;
        selection.Normalized(sx, sy, ex, ey);
        const int base = screen.HistorySize() - screen.ViewOffset();   // 見えているいちばん上の行
        const int first = std::max(0, sy + base), last = std::min(total - 1, ey + base);
        if(first <= last) {
            const float perLine = (float)h / total;
            const float a = std::floor(y0 + perLine * first);
            const float b = std::min(y0 + h, std::max(a + 2.0f * s, std::ceil(y0 + perLine * (last + 1))));
            float* r = minimapSelectionRect_;
            r[0] = x0 - pad; r[1] = std::min(a, b - 2.0f * s); r[2] = x0 + w + pad; r[3] = b;
            FillRect(scene_, r[0], r[1], r[2], r[3], Col(kMinimapSelection), std::min(1.0f, 0.35f * tune_.minimapSelection) * ease, kOver);
            FillRect(scene_, r[0], r[1], r[0] + std::round(3.0f * s), r[3], Col(kMinimapSelection), ease, kOver);
        }
    }
    const float lineH = (float)h / total;
    const float top = y0 + lineH * (screen.HistorySize() - screen.ViewOffset());
    const float bottom = top + std::max(4.0f, lineH * screen.Rows());
    FillRect(scene_, x0 - pad, top, x0 + w + pad, bottom, Col(Rgb(150, 170, 220), 0.6f), 0.03f * ease, kOver);
    const float target = MinimapBandTarget();
    minimapBandLevel_ += (target - minimapBandLevel_) * (1.0f - std::exp(-minimapDt_ / 0.35f));
    if(std::fabs(target - minimapBandLevel_) < 0.005f) minimapBandLevel_ = target;
    minimapGlowPending_ = true;
    minimapGlowRect_[0] = x0; minimapGlowRect_[1] = y0; minimapGlowRect_[2] = x0 + w; minimapGlowRect_[3] = y0 + h;
    minimapBandRect_[0] = x0 - pad; minimapBandRect_[1] = top; minimapBandRect_[2] = x0 + w + pad;
    minimapBandRect_[3] = bottom;
    minimapEase_ = ease;
}

void MetalRenderer::DrawMinimapGlow() {
    if(!minimapGlowPending_) return;
    minimapGlowPending_ = false;
    const float band = minimapBandLevel_ * minimapEase_;
    const float* sel = minimapSelectionRect_;
    const bool selected = sel[3] > sel[1];
    if(!minimapGlowAny_ && band <= 0.0f && !selected) return;
    if(minimapGlowAny_) {
        const float* r = minimapGlowRect_;
        const float uv[4][2] = {{0, 0}, {(float)minimapW_, 0}, {0, (float)minimapH_}, {(float)minimapW_, (float)minimapH_}};
        PushQuad(bold_, Corners{{r[0], r[2], r[0], r[2]}, {r[1], r[1], r[3], r[3]}}, uv, Rgb3{1, 1, 1}, minimapEase_,
                 kImage, kAdd, kMinimapGlowImage);
    }
    if(band > 0.0f) {
        const float edge = std::max(1.0f, std::round(cell_.Scale()));
        const float* b = minimapBandRect_;
        FillRect(bold_, b[0], b[1], b[2], b[3], Col(Rgb(150, 170, 220), band * 0.015f), 1, kAdd);
        FillRect(bold_, b[0], b[1], b[2], b[1] + edge, Col(Rgb(150, 170, 220), band), 1, kAdd);
        FillRect(bold_, b[0], b[3] - edge, b[2], b[3], Col(Rgb(150, 170, 220), band), 1, kAdd);
    }
    if(selected)   // 選択した範囲の左の縁
        FillRect(bold_, sel[0], sel[1], sel[0] + std::round(3.0f * cell_.Scale()), sel[3],
                 Col(kMinimapSelection, tune_.minimapSelection * minimapEase_), 1, kAdd);
}

// 選択の端: マウスが近づくと細い縦の光が現れ、つかむと伸びて明るくなり、端に付いて動く。離れると消えていく。
// ミニマップの光と同じく、太字の光の層へ描く(ブルームでにじむ)。画面の中身に付くので、持ち上げに合わせる
void MetalRenderer::DrawSelectionHandle(const TerminalScreen& screen, const VisualTerminal& visual,
                                        const Selection& selection) {
    constexpr float kHandleHover = 0.5f;
    const double now = NowSeconds();
    const float dt = handleLast_ < 0 ? 0.0f : std::clamp((float)(now - handleLast_), 0.0f, 1.0f / 30.0f);
    handleLast_ = now;
    int end = selection.adjusting ? (selection.CaretIsStart() ? Selection::kStart : Selection::kEnd) : selection.hotEnd;
    int border = 0, row = 0;
    if(tune_.selectHandle <= 0.0f || !SelectionBorder(screen, selection, end, border, row)) end = Selection::kNoEnd;
    const float target = !end ? 0.0f : selection.adjusting ? 1.0f : kHandleHover;
    handleMoving_ = false;
    if(end) {
        const float x = (float)(border * cell_.width), y = (float)(row * cell_.height);
        // 現れるときと、別の端へ移ったときは、その場に出す。つかんで動かしている間は、なめらかに追いかける
        if(handleLevel_ <= 0.0f || (end != handleEnd_ && !selection.adjusting)) { handleX_ = x; handleY_ = y; }
        const float k = 1.0f - std::exp(-dt / 0.025f);
        handleX_ += (x - handleX_) * k;
        handleY_ += (y - handleY_) * k;
        if(std::fabs(x - handleX_) + std::fabs(y - handleY_) < 0.3f) { handleX_ = x; handleY_ = y; }
        else handleMoving_ = true;
    }
    handleEnd_ = end;
    handleLevel_ += (target - handleLevel_) * (1.0f - std::exp(-dt / (target > handleLevel_ ? 0.04f : 0.09f)));
    if(std::fabs(target - handleLevel_) < 0.01f) handleLevel_ = target;
    else handleMoving_ = true;
    if(handleLevel_ <= 0.0f) return;

    lift_ = visual.LiftPx();
    const float s = cell_.Scale(), half = 1.25f * s;
    const float x = std::clamp(handleX_, half, std::max(half, width_ - half));   // 窓の端でも切れないように
    const float grow = cell_.height * 0.25f * std::max(0.0f, (handleLevel_ - kHandleHover) / (1.0f - kHandleHover));
    const float top = handleY_ - grow, bottom = handleY_ + cell_.height + grow;
    auto pill = [&](float r, Rgb3 color) {   // 角を丸めた縦長の板(半径 r)
        const float l = x - r, rr = x + r, cy = (top + bottom) * 0.5f;
        const float uv[4][2] = {{-r, top - cy}, {r, top - cy}, {-r, bottom - cy}, {r, bottom - cy}};
        PushQuad(bold_, Corners{{l, rr, l, rr}, {top, top, bottom, bottom}}, uv, color, 1.0f, kRoundRect, kAdd,
                 kNoImage, 0, kNoClip, r, (bottom - top) * 0.5f, r);
    };
    pill(half * 3, Col(kMinimapSelection, tune_.selectHandle * handleLevel_ * 0.12f));
    pill(half, Col(kMinimapSelection, tune_.selectHandle * handleLevel_));
    lift_ = 0;
}

// ---------------------------------------------------------------------------
// 後処理
// ---------------------------------------------------------------------------
void MetalRenderer::FullscreenPass(id<MTLCommandBuffer> cb, id<MTLRenderPipelineState> pipeline,
                                   const RenderTexture& target, const RenderTexture* src, const RenderTexture* src2,
                                   const RenderTexture* src3, const RenderTexture* src4) {
    PostParams p{};
    const int srcWidth = src ? src->width : 1, srcHeight = src ? src->height : 1;
    p.texelX = 1.0f / srcWidth;
    p.texelY = 1.0f / srcHeight;
    p.threshold = tune_.bloomThreshold;
    p.knee = tune_.bloomKnee;
    p.intensity = tune_.bloomIntensity;
    p.linearLight = linearLight_ ? 1.0f : 0.0f;
    p.darkIntensity = passDark_;
    p.hdrWhite = hdr_ ? hdrWhite_ : 0.0f;
    p.hdrPeak = hdrPeak_;
    p.shockX = shock_.centerX;
    p.shockY = shock_.centerY;
    p.shockReach = shock_.reach;
    p.shockSeed = shock_.seed;
    p.shockZoom = shock_.zoom;
    p.shockWarp = shock_.warp;
    p.shockSize = shock_.size;
    p.shockSeconds = shock_.seconds;
    p.shockRush = shock_.rush;
    p.shockDaze = shock_.daze;
    p.flareIntensity = flareIntensity_ * std::pow(cell_.Scale(), -tune_.flareAreaExponent) * tune_.flareScale;
    p.ghostDispersal = tune_.flareGhostDispersal;
    p.haloWidth = tune_.flareHaloWidth;
    p.chroma = tune_.flareChroma;
    p.aspect = (float)width_ / (float)height_;
    p.exposure = linearLight_ ? std::pow(exposure_ * gain_, 2.2f) : exposure_ * gain_;
    p.lightScale = passLightScale_ >= 0.0f ? passLightScale_ : toneBrightness_;
    p.bgR = RedOf(kDefaultBg) / 255.0f;
    p.bgG = GreenOf(kDefaultBg) / 255.0f;
    p.bgB = BlueOf(kDefaultBg) / 255.0f;
    p.bgLuma = 0.2126f * p.bgR + 0.7152f * p.bgG + 0.0722f * p.bgB;
    if(around_) {
        p.aroundX = aroundX_ / width_;
        p.aroundY = aroundY_ / height_;
        p.aroundRX = kAroundCols * cell_.width / width_;
        p.aroundRY = kAroundRows * cell_.height / height_;
    }
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target.texture;
    const bool additive = pipeline == upsampleAddPs_ || pipeline == leakAddPs_ || pipeline == copyAddPs_;
    pass.colorAttachments[0].loadAction = additive ? MTLLoadActionLoad : MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    [enc setRenderPipelineState:pipeline];
    [enc setFragmentBytes:&p length:sizeof(p) atIndex:0];
    [enc setFragmentBytes:&leak_ length:sizeof(leak_) atIndex:1];
    const RenderTexture* srcs[4] = {src, src2, src3, src4};
    for(int i = 0; i < 4; ++i)
        [enc setFragmentTexture:(srcs[i] && srcs[i]->texture) ? srcs[i]->texture : dummy_ atIndex:i];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
}

void MetalRenderer::MeasureExposure(id<MTLCommandBuffer> cb) {
    double now = NowSeconds();
    float dt = lastExposure_ >= 0 ? (float)(now - lastExposure_) : 0.0f;
    lastExposure_ = now;
    dt = std::clamp(dt, 0.0f, 0.1f) * exposureTimeScale_;
    if(settleFrames_ > 0) --settleFrames_;
    if(exposureStrength_ <= 0.0f && brightenStrength_ <= 0.0f) {
        exposureTarget_ = exposure_ = 1.0f;
        gainTarget_ = gain_ = 1.0f;
        return;
    }
    const RenderTexture& smallest = effectChain_[kBloomLevels - 1];
    FullscreenPass(cb, measurePs_, measure_, &smallest, &effectChain_[kAroundLevel]);
    // GPU が書き終えたら読めるように、CPU から見える所へ写す(待たずに、前のフレームのものを読む)
    const int slot = readbackNext_;
    if(readbackState_[slot]->load() != 1) {
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:measure_.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(1, 1, 1) toBuffer:readback_[slot] destinationOffset:0
          destinationBytesPerRow:8 destinationBytesPerImage:8];
        [blit endEncoding];
        readbackState_[slot]->store(1);
        std::shared_ptr<std::atomic<int>> state = readbackState_[slot];
        [cb addCompletedHandler:^(id<MTLCommandBuffer>) { state->store(2); }];
        readbackNext_ = (readbackNext_ + 1) % kReadbackCount;
    }
    // 読めるもののうち、いちばん新しいものを読む
    for(int k = 1; k <= kReadbackCount; ++k) {
        int i = (readbackNext_ - k + kReadbackCount * 2) % kReadbackCount;
        if(readbackState_[i]->load() == 2) {
            const uint16_t* texel = (const uint16_t*)readback_[i].contents;
            measured_ = std::max(0.0f, HalfToFloat(texel[0]));
            measuredLuma_ = std::max(0.0f, HalfToFloat(texel[1]));
            measuredAround_ = HalfToFloat(texel[2]);
            readbackState_[i]->store(0);
            break;
        }
    }
    const float strength = exposureStrength_ * tune_.exposureScale;
    exposureTarget_ = std::max(kMinExposure, 1.0f / (1.0f + strength * std::sqrt(measured_)));
    if(exposureTarget_ < exposure_) exposure_ = exposureTarget_;
    else exposure_ += (exposureTarget_ - exposure_) * (1.0f - std::exp(-dt / kRecoverSeconds));
    if(std::fabs(exposureTarget_ - exposure_) < 0.002f) exposure_ = exposureTarget_;
    const bool useAround = measuredAround_ >= 0.0f;
    const float seen = useAround ? measuredAround_ : measuredLuma_;
    const float reference = useAround ? kBrightenAroundReference : kBrightenReference;
    gainTarget_ = 1.0f + brightenStrength_ * std::clamp(1.0f - seen / reference, 0.0f, 1.0f);
    gain_ += (gainTarget_ - gain_) * (1.0f - std::exp(-dt / kGainSeconds));
    if(std::fabs(gainTarget_ - gain_) < 0.002f) gain_ = gainTarget_;
}

void MetalRenderer::PostProcess(id<MTLCommandBuffer> cb) {
    if(leak_.active > 0.0f) FullscreenPass(cb, leakAddPs_, sceneRt_, nullptr);
    auto extract = [&](RenderTexture* chain) {
        FullscreenPass(cb, prefilterPs_, chain[0], &sceneRt_);
        for(int i = 1; i < kBloomLevels; ++i) FullscreenPass(cb, downsamplePs_, chain[i], &chain[i - 1]);
    };
    const bool separate = toneBrightness_ != 1.0f || hasBold_;
    if(separate) {
        passLightScale_ = 1.0f;
        extract(effect_);
        passLightScale_ = -1.0f;
    }
    if(hasBold_) FullscreenPass(cb, copyAddPs_, sceneRt_, &boldRt_);
    extract(bloom_);
    effectChain_ = separate ? effect_ : bloom_;
    if(flareIntensity_ > 0.0f) {
        FullscreenPass(cb, maxDownPs_, flareSource_, &effectChain_[0]);
        FullscreenPass(cb, flarePs_, flare_, &flareSource_);
    }
    MeasureExposure(cb);
    for(int i = kBloomLevels - 2; i >= 0; --i) FullscreenPass(cb, upsampleAddPs_, bloom_[i], &bloom_[i + 1]);
    if(hasDark_) {
        FullscreenPass(cb, downsamplePs_, darkChain_[0], &darkRt_);
        for(int i = 1; i < kBloomLevels; ++i) FullscreenPass(cb, downsamplePs_, darkChain_[i], &darkChain_[i - 1]);
        for(int i = kBloomLevels - 2; i >= 0; --i) FullscreenPass(cb, upsampleAddPs_, darkChain_[i], &darkChain_[i + 1]);
        passDark_ = tune_.bloomIntensity * tune_.boldDarkBleed;
    }
    FullscreenPass(cb, hdr_ ? compositeHdrPs_ : compositePs_, output_, &sceneRt_, &bloom_[0], flareIntensity_ > 0.0f ? &flare_ : nullptr,
                   hasDark_ ? &darkChain_[0] : nullptr);
    passDark_ = 0;
}

// ---------------------------------------------------------------------------
// HDR(EDR)
//
// Windows の scRGB(1.0 = 80 nit)と違い、EDR では 1.0 が SDR の白。合成のシェーダーは、光の量に hdrWhite を
// 掛けて出すので、hdrWhite = ふつうの白(hdr.whiteScale。1 で SDR の白と同じ)、hdrPeak = 画面が出せる倍率にする。
// hdr.maxNits の上限は、SDR の白を kAssumedWhiteNits と見なして倍率に直す(macOS は SDR の白の nit を教えないため)
// ---------------------------------------------------------------------------
static constexpr float kAssumedWhiteNits = 100.0f;

bool MetalRenderer::RefreshHdr(double potential, double current) {
    displayHdr_ = potential > 1.01;
    const bool want = displayHdr_ && tune_.hdrEnable >= 0.5f && layer_ && !exportMode;
    // EDR を頼むまでは current は 1 のまま。頼んだ後は、いまの明るさで出せる倍率(明るさを上げると小さくなる)
    const float headroom = (float)(current > 1.01 ? current : potential);
    const float oldPeak = hdrPeak_;
    hdrWhite_ = std::clamp(tune_.hdrWhiteScale, 0.25f, std::max(1.0f, headroom));
    hdrPeak_ = std::max(hdrWhite_, std::min(headroom, tune_.hdrMaxNits / kAssumedWhiteNits));
    if(want == hdr_) return hdr_ && std::fabs(hdrPeak_ - oldPeak) > 0.05f;
    hdr_ = SetBackFormat(want) && want;
    ShowHdrBadge();
    return true;
}

// 窓の描き先と、後処理の最後の絵の形を変える。HDR: FP16 のリニアの光の量(extended linear sRGB)。SDR: 8 ビットの sRGB
bool MetalRenderer::SetBackFormat(bool hdr) {
    if(!layer_) return !hdr;
    hdr_ = hdr;
    layer_.wantsExtendedDynamicRangeContent = hdr;
    layer_.pixelFormat = OutputFormat();
    CGColorSpaceRef space = CGColorSpaceCreateWithName(hdr ? kCGColorSpaceExtendedLinearSRGB : kCGColorSpaceSRGB);
    layer_.colorspace = space;
    CGColorSpaceRelease(space);
    output_ = MakeTarget(width_, height_, OutputFormat());
    return output_.texture != nil;
}

// 札: 窓の右上に「HDR ×2.0」か「SDR」。すっと出て 3.5 秒残り、1 秒で消える。HDR では「HDR」の字が、
// ふつうの白から上限の明るさへ 0.8 秒かけて灯る(白より明るい光が出ていることが分かる)
void MetalRenderer::DrawHdrBadge() {
    if(badgeT_ < 0.0f || exportMode) return;
    const double now = NowSeconds();
    if(badgeLast_ >= 0) badgeT_ += (float)std::clamp(now - badgeLast_, 0.0, 0.1);
    badgeLast_ = now;
    const float kIn = 0.25f, kHold = 3.5f, kOut = 1.0f;
    if(badgeT_ >= kHold + kOut) { badgeT_ = -1.0f; return; }
    float fade = badgeT_ < kIn ? badgeT_ / kIn : badgeT_ < kHold ? 1.0f : 1.0f - (badgeT_ - kHold) / kOut;
    fade = fade * fade * (3.0f - 2.0f * fade);
    float glow = std::clamp((badgeT_ - kIn) / 0.8f, 0.0f, 1.0f);
    glow = glow * glow * (3.0f - 2.0f * glow);
    // 出す絵の値: SDR はガンマのかかった値、HDR は光の量(1 = SDR の白)
    auto out = [&](float v) { return hdr_ ? SrgbToLinear(v) * hdrWhite_ : v; };
    const float title = hdr_ ? hdrWhite_ + (hdrPeak_ - hdrWhite_) * glow : 1.0f;

    std::u32string label = hdr_ ? U"HDR" : U"SDR";
    char detailText[32] = "";
    if(hdr_) snprintf(detailText, sizeof(detailText), "*%.1f", hdrPeak_);
    else if(displayHdr_) snprintf(detailText, sizeof(detailText), "HDR off");
    std::u32string detail(detailText, detailText + strlen(detailText));
    if(!detail.empty() && detail[0] == U'*') detail[0] = U'×';
    const float cw = (float)cell_.width, ch = (float)cell_.height;
    const float pad = ch * 0.45f, gap = detail.empty() ? 0.0f : cw;
    const float w = pad * 2 + cw * (label.size() + detail.size()) + gap, h = ch + pad * 0.6f;
    const float x = width_ - w - ch * 0.6f, y = ch * 0.6f;
    {
        const float cx = x + w * 0.5f, cy = y + h * 0.5f;
        const float uv[4][2] = {{-w * 0.5f, -h * 0.5f}, {w * 0.5f, -h * 0.5f}, {-w * 0.5f, h * 0.5f}, {w * 0.5f, h * 0.5f}};
        PushQuad(overlay_, Corners{{x, x + w, x, x + w}, {y, y, y + h, y + h}}, uv,
                 Rgb3{out(0.01f), out(0.012f), out(0.02f)}, 0.8f * fade, kRoundRect, kOver, kNoImage, 0, kNoClip,
                 w * 0.5f, h * 0.5f, h * 0.5f);
        (void)cx; (void)cy;
    }
    float tx = x + pad;
    const float ty = y + pad * 0.3f;
    for(char32_t c : label) {
        DrawGlyph(overlay_, Shape(c, 1, kStyleHeavy), tx, ty, 1.0f, Rgb3{title, title, title}, fade, kOver);
        tx += cw;
    }
    tx += gap;
    const float v = out(0.75f);
    for(char32_t c : detail) {
        DrawGlyph(overlay_, Shape(c, 1), tx, ty, 1.0f, Rgb3{v, v, v}, fade, kOver);
        tx += cw;
    }
}

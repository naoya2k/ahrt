// SPDX-License-Identifier: Apache-2.0
#include "renderer.h"
#include "capture.h"
#include "win32.h"
#include <array>
#include "../emoji.h"
#include "../unicode.h"
#include <d3dcompiler.h>
#include <dwrite_1.h>

template<class T> static void SafeRelease(T*& p) {
    if(p) p->Release();
    p = nullptr;
}

// Direct2D の組み込みエフェクト「色の行列」(d2d1effects.h の CLSID_D2D1ColorMatrix)。
// ヘッダとライブラリに頼らないよう、ここで値を持つ
static const CLSID kClsidColorMatrix = {0x921F03D6, 0x641C, 0x47DF, {0x85, 0x2D, 0xB4, 0xBB, 0x61, 0x53, 0xAE, 0x11}};
constexpr UINT32 kColorMatrixPropMatrix = 0;   // D2D1_COLORMATRIX_PROP_COLOR_MATRIX

// Color に明るさの倍率をかけた色。倍率が 1 を超えると HDR の明るさ(1.0 超え)になる。
// ガンマのかかった値(sRGB の 0〜255 を 255 で割っただけ)
static D2D1_COLOR_F ToColor(Color c, float intensity = 1.0f) {
    return D2D1::ColorF(RedOf(c) / 255.0f * intensity, GreenOf(c) / 255.0f * intensity,
                        BlueOf(c) / 255.0f * intensity, 1.0f);
}

// sRGB のガンマのかかった値を、光の量(リニア)にする。1 を超える HDR の値も、同じ式を延ばして扱う
static float SrgbToLinear(float v) {
    if(v <= 0.0f) return 0.0f;
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// 光の量(リニア)で描くときの色。明るさの倍率は「その色の光の何倍か」として、光の量に掛ける。
// 白なら、しきい値(1.0)を超える分は、ガンマのかかった値に掛けたときと同じ(k - 1)になるので、
// これまで手で決めてきたブルームやレンズフレアの強さの元が、そのまま保たれる。色のついた光は、
// 明るくしても色合いが変わらない(ガンマのかかった値に掛けると、色の比率が光の量では k^2.2 でずれる)。
// 「ガンマのかかった値に掛けた後の色を光の量にする」と、1 を超える分が k^2.4 で増え、ベルの玉(12)などは
// 光の量で数百倍になって、ブルームとレンズフレアが強くなりすぎた(複数行の白い光で、文字の塊のゴーストが出た)
static D2D1_COLOR_F ToLinearColor(Color c, float intensity = 1.0f) {
    return D2D1::ColorF(SrgbToLinear(RedOf(c) / 255.0f) * intensity, SrgbToLinear(GreenOf(c) / 255.0f) * intensity,
                        SrgbToLinear(BlueOf(c) / 255.0f) * intensity, 1.0f);
}

// float を 16ビットの浮動小数(half)にする(絵文字の絵を光の量で持つため)。範囲の外は最大値に
static uint16_t FloatToHalf(float f) {
    if(!(f > 0.0f)) return 0;
    if(f >= 65504.0f) return 0x7BFF;
    int exponent;
    float mantissa = std::frexp(f, &exponent);   // f = mantissa * 2^exponent、0.5 <= mantissa < 1
    int e = exponent + 14;                       // half の指数(バイアス 15、1.m の形)
    if(e <= 0)                                   // 非正規化数
        return (uint16_t)std::lround(std::ldexp(f, 24));
    int m = (int)std::lround((mantissa * 2.0f - 1.0f) * 1024.0f);
    if(m == 1024) { m = 0; ++e; }
    if(e >= 31) return 0x7BFF;
    return (uint16_t)((e << 10) | m);
}

// ---------------------------------------------------------------------------
// 後処理のシェーダー(HLSL)。起動時にコンパイルする
//
// 全部、画面いっぱいの三角形1枚で描く(頂点は SV_VertexID から作る)。
//   PrefilterPS:  明るい部分だけを取り出しながら 1/2 に縮小する(しきい値はなめらかに効かせる)
//   DownsamplePS: 1/2 に縮小する(4か所を双線形で読むので、4×4 の平均になる)
//   UpsamplePS:   テント状(3×3、重み 1-2-1)に読んで拡大する。描き先に足す(加算の重ね方)
//   CompositePS:  元の絵 + 光のにじみ → トーンマッピング(0.8 以下はそのまま)
// ---------------------------------------------------------------------------
static const char kShaderSource[] = R"(
Texture2D src : register(t0);
Texture2D extra : register(t1);
Texture2D flare : register(t2);
Texture2D dark : register(t3);      // 太字の闇のにじみ(暗さ。正の値)
SamplerState linearClamp : register(s0);
cbuffer Params : register(b0) {
    float2 texel;       // 読み出し元の 1 画素の大きさ(UV)
    float threshold;
    float knee;
    float intensity;        // ブルームの強さ
    float flareIntensity;   // レンズフレアの強さ
    float ghostDispersal;   // ゴーストの間隔(画面の中心へ向かうベクトルの何倍ずつ)
    float haloWidth;        // ハローの輪の半径(UV)
    float chroma;           // 色収差(RGB をずらす量。読み出し元の画素数)
    float aspect;           // 画面の横 / 縦(ハローを真円にするため)
    float exposure;         // 露出(1 = そのまま。明るい効果が出ている間は下がり、全体が暗いときは上がる)
    float lightScale;       // 画面の明るさの設定(光そのものを強くする倍率。背景色を基準にかける。
                            // ブルームの元を取り出す前にかけるので、明るくすると、ふつうの文字もにじむ)
    float3 background;      // 既定の背景色。露出はこの色を基準に掛ける(背景の黒は持ち上げない)
    float backgroundLuma;   // その明るさ
    float4 around;          // 明るさを測るカーソルのまわり(中心 xy と、半分の幅・高さ zw。UV)。z = 0 で無し
    float linearLight;      // 1: 絵は光の量(リニア)。最後にガンマをかけて出す。0: 絵はガンマのかかった値のまま
    float darkIntensity;    // 闇のにじみの強さ(0 で無し)
    float hdrWhite;         // HDR で出すとき: ふつうの白の明るさ(scRGB。1 = 80 nit)。0 なら SDR で出す
    float hdrPeak;          // HDR で出すとき: いちばん明るい光の上限(scRGB)
    float4 shockCenter;     // ベルの爆風: 膨らむ中心(px)、膨らみの広さ(px)、ノイズの種
    float4 shock;           // 中心での拡大(0 で爆風は無し)、ゆがみでずれる量(px)、むらの大きさ(px)、時間(秒)
    float4 shockMisc;       // 放射状のぶれ(中心からの距離に掛ける割合)、二重の離れ(px)。zw は空き
};
// ベルの光漏れ(LeakPS)。renderer.h の LeakParams と同じ並び
cbuffer Leak : register(b1) {
    float4 leakShape[2];    // 中心 xy(px)、半径 zw(px)
    float4 leakMisc[2];     // 傾きの cos, sin、ノイズの種
    float4 leakColor[2];    // 芯の色(強さを掛けたもの)
    float leakTime;         // 進み(0〜1)
    float leakActive;
    float2 leakPad;
};

// sRGB のガンマ。1 を超える HDR の値も、同じ式を延ばして扱う
float3 ToLinear(float3 c) {
    c = max(c, 0);
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 ToGamma(float3 c) {
    c = max(c, 0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055;
}

// 背景色(絵と同じ表し方: 光の量か、ガンマのかかった値か)
float3 Background() {
    return linearLight > 0 ? ToLinear(background) : background;
}

// 明るさ(輝度)。背景より明るい分だけを数え、1 で抑える(光る効果を「画面が明るい」に数えすぎないように)。
// 目の慣れの基準(kBrightenReference など)はガンマのかかった値で決めたので、光の量の絵でもガンマに直して測る
float LumaAboveBackground(float3 c) {
    if(linearLight > 0) c = ToGamma(c);
    return clamp(dot(c, float3(0.2126, 0.7152, 0.0722)) - backgroundLuma, 0, 1);
}

struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

V FullscreenVS(uint id : SV_VertexID) {
    V o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2 - 1, 1 - uv.y * 2, 0, 1);
    return o;
}

// 段の間で、ちょうど 2 倍・1/2 倍の位置を読む。画面の大きさが奇数だと、縮小の段は切り捨てで小さくなり
// (551 → 275)、UV(0〜1)で読むと比が 2 からずれて、画面の下ほど読む位置がずれていく。ずれが半画素になった
// あたりでは、1px の線(IME の下線など)が奇数の行だけブルームに拾われなくなり、行ごとに光り方が変わる。
// そこで、描き先の画素の位置(SV_Position。画素の真ん中は 0.5 ずれ)から、読み出し元の位置を決める。
// 縮小: 描き先の画素 k の真ん中は、読み出し元の 2k+1(2 画素の境目)
float2 HalfUv(float2 pos) { return pos * 2 * texel; }
// 拡大・合成で、縦横が半分(切り捨て)の絵 t を読む位置
float2 DoubleUv(Texture2D t, float2 pos) {
    uint w, h;
    t.GetDimensions(w, h);
    return pos * 0.5 / float2(w, h);
}

float4 Box4(float2 uv) {
    float4 s = src.Sample(linearClamp, uv + float2(-texel.x, -texel.y))
             + src.Sample(linearClamp, uv + float2( texel.x, -texel.y))
             + src.Sample(linearClamp, uv + float2(-texel.x,  texel.y))
             + src.Sample(linearClamp, uv + float2( texel.x,  texel.y));
    return s * 0.25;
}

// 光の強さ(画面の明るさの設定)をかけた色。背景色を基準にかける(背景の黒は持ち上げない)。
// ガンマのかかった値をそのまま倍にすると、光の量では約 2.2 乗(3 倍で約 11 倍)になってしまうので、
// 光の量でかける(ガンマのかかった絵なら、いったん光の量に直してかけ、ガンマに戻す)
float3 Lit(float3 c) {
    if(lightScale == 1) return c;
    float3 bg = ToLinear(background);
    if(linearLight > 0) return max(bg + (c - bg) * lightScale, 0);
    return ToGamma(bg + (ToLinear(c) - bg) * lightScale);
}

// 明るい部分を取り出して縮小する。アルファには、元の絵の明るさ(背景より明るい分)を入れておく。
// 縮小の段を下りるとアルファも平均されるので、いちばん小さい段で画面全体の明るさの平均が取れる。
// 光の強さをかけてから取り出す(露出の測りの段は lightScale = 1 で取り出す)
float4 PrefilterPS(V i) : SV_Target {
    float3 raw = Box4(HalfUv(i.pos.xy)).rgb;
    float3 c = Lit(raw);
    float bright = max(c.r, max(c.g, c.b));
    float soft = clamp(bright - threshold + knee, 0, 2 * knee);
    soft = soft * soft / (4 * knee + 1e-5);
    float contribution = max(soft, bright - threshold) / max(bright, 1e-5);
    return float4(c * contribution, LumaAboveBackground(raw));
}

float4 CopyPS(V i) : SV_Target {
    return src.Sample(linearClamp, i.uv);
}

float4 DownsamplePS(V i) : SV_Target {
    return Box4(HalfUv(i.pos.xy));
}

float4 UpsamplePS(V i) : SV_Target {
    float4 d = float4(texel.x, texel.y, -texel.x, 0);
    float2 uv = DoubleUv(src, i.pos.xy);
    float3 s = src.Sample(linearClamp, uv - d.xy).rgb;
    s += src.Sample(linearClamp, uv - d.wy).rgb * 2;
    s += src.Sample(linearClamp, uv - d.zy).rgb;
    s += src.Sample(linearClamp, uv + d.zw).rgb * 2;
    s += src.Sample(linearClamp, uv).rgb * 4;
    s += src.Sample(linearClamp, uv + d.xw).rgb * 2;
    s += src.Sample(linearClamp, uv + d.zy).rgb;
    s += src.Sample(linearClamp, uv + d.wy).rgb * 2;
    s += src.Sample(linearClamp, uv + d.xy).rgb;
    return float4(s / 16, 1);
}

// 0.8 まではそのまま、それより明るい所は 1.0 へなめらかに近づける(傾きがつながる)
float3 SoftClip(float3 x) {
    const float k = 0.8;
    float3 over = max(x - k, 0);
    return min(x, k) + (1 - k) * (1 - exp(-over / (1 - k)));
}

// レンズフレアの元: 1/2 の明るい部分から、4×4 画素のうちいちばん明るい値を取って 1/8 にする。
// 平均で縮小すると、1〜2px の火花は薄まって消えてしまうので、明るさの山を残す
float4 MaxDownPS(V i) : SV_Target {
    float3 m = 0;
    [unroll] for(int y = 0; y < 4; ++y)
        [unroll] for(int x = 0; x < 4; ++x)
            m = max(m, src.Sample(linearClamp, i.uv + (float2(x, y) - 1.5) * texel).rgb);
    return float4(m, 1);
}

// レンズフレア: 明るい部分を、画面の中心を挟んだ反対側に、いくつかの「ゴースト」として映す。
// 加えて、画面の中心を囲む「ハロー」の輪と、RGB を少しずつずらした色収差(虹色のふち)をつける。
// 読み出し元は、明るい部分だけを縮小した(ぼやけた)絵
float3 ChromaSample(float2 uv, float2 dir) {
    float2 d = dir * texel * chroma;
    return float3(src.Sample(linearClamp, uv + d).r,
                  src.Sample(linearClamp, uv).g,
                  src.Sample(linearClamp, uv - d).b);
}

float4 FlarePS(V i) : SV_Target {
    float2 uv = 1 - i.uv;                          // 中心を挟んだ反対側
    float2 ghostVec = (0.5 - uv) * ghostDispersal;
    float2 dir = normalize(ghostVec + 1e-6);
    // ゴーストが映る場所(この画素)が画面の端に近いほど弱くする。光源の位置では重みをつけない
    // (端末では明るい所が画面の端にも出るので、光源の位置で弱めるとゴーストが消えてしまう)
    float edge = pow(saturate(1 - length(0.5 - i.uv) / 0.7071), 0.7);
    float3 result = 0;
    [unroll] for(int k = 0; k < 5; ++k) {
        float2 p = frac(uv + ghostVec * k);
        float w = edge;
        // ゴーストごとに色味を変える(レンズのコーティングの色のつもり)
        float3 tint = 0.6 + 0.4 * cos(6.2831853 * (k * 0.21 + float3(0.0, 0.33, 0.67)));
        result += ChromaSample(p, dir) * w * tint;
    }
    // ハロー: 中心から一定の半径の輪(縦横比を直して真円にする)
    float2 haloVec = dir * haloWidth;
    haloVec.x /= aspect;
    float2 hp = uv + haloVec;
    float2 fromCenter = (hp - 0.5) * float2(aspect, 1);
    float wh = length(fromCenter) / (0.5 * aspect);
    wh = pow(saturate(1 - abs(wh - 0.6) * 3), 4);   // 半径の真ん中あたりの細い輪
    result += ChromaSample(hp, dir) * wh * 0.5 * edge;
    return float4(result, 1);
}

// 露出の測り: 明るい部分だけを縮小した、いちばん小さい段の全部の画素の平均(明るさの山の量)。
// しきい値を超えた分だけが入るので、ふつうの文字がどれだけ多くても 0 のまま。
// カーソルのまわりの明るさは、extra(1/8 に縮小した段)の、around の範囲を、
// 中心ほど重いテント状の重みで平均する(カーソルが動いても、範囲の端で値が跳ねないように)
float4 MeasurePS(V i) : SV_Target {
    uint w, h;
    src.GetDimensions(w, h);
    float sum = 0, luma = 0;
    [loop] for(uint y = 0; y < h; ++y)
        [loop] for(uint x = 0; x < w; ++x) {
            float4 c = src.Load(int3(x, y, 0));
            sum += max(c.r, max(c.g, c.b));
            luma += c.a;
        }
    float local = -1;
    if(around.z > 0) {
        uint ew, eh;
        extra.GetDimensions(ew, eh);
        float2 size = float2(ew, eh);
        int2 lo = max(int2(floor((around.xy - around.zw) * size)), 0);
        int2 hi = min(int2(ceil((around.xy + around.zw) * size)), int2(ew, eh) - 1);
        float weighted = 0, weights = 0;
        [loop] for(int y = lo.y; y <= hi.y; ++y)
            [loop] for(int x = lo.x; x <= hi.x; ++x) {
                float2 d = abs((float2(x, y) + 0.5) / size - around.xy) / around.zw;
                float k = saturate(1 - d.x) * saturate(1 - d.y);
                weighted += extra.Load(int3(x, y, 0)).a * k;
                weights += k;
            }
        if(weights > 0) local = weighted / weights;
    }
    // r: 明るい部分の平均(暗くする手がかり)。g: 画面全体の明るさの平均。
    // b: カーソルのまわりの明るさの平均(明るくする手がかり。カーソルが無ければ -1)
    return float4(sum / (w * h), luma / (w * h), local, 1);
}

// グラディエントノイズ(-0.7〜0.7 くらい)と、その重ね合わせ(fBm)
float2 Hash2(float2 p) {
    p = float2(dot(p, float2(127.1, 311.7)), dot(p, float2(269.5, 183.3)));
    return frac(sin(p) * 43758.5453) * 2 - 1;
}
float Noise(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    return lerp(lerp(dot(Hash2(i), f), dot(Hash2(i + float2(1, 0)), f - float2(1, 0)), u.x),
                lerp(dot(Hash2(i + float2(0, 1)), f - float2(0, 1)), dot(Hash2(i + 1), f - 1), u.x), u.y);
}
float Fbm(float2 p) {
    float s = 0, a = 0.5;
    [unroll] for(int k = 0; k < 4; ++k) { s += a * Noise(p); p = p * 2.03 + 17.1; a *= 0.5; }
    return s;
}

// ベルの光漏れ: 楕円の中の位置を、ノイズでゆがめて(ドメインワープ)、むにょっとした形の光にする。
// 明るさは中心から外へ (1 - r²) でなめらかに 0 へ(段を作らない。2 乗より裾が長く、広く薄く広がる)。さらに別のノイズで濃淡のむらをつける。
// 進み(leakTime)とともに、ゆがみがゆっくり流れて形が変わる。HDR の絵に足す(ブルームと露出の前)
float4 LeakPS(V i) : SV_Target {
    float3 sum = 0;
    [unroll] for(int k = 0; k < 2; ++k) {
        float4 s = leakShape[k];
        if(s.z <= 0) continue;
        float2 d = i.pos.xy - s.xy;
        float c = leakMisc[k].x, sn = leakMisc[k].y, seed = leakMisc[k].z;
        float2 p = float2(d.x * c + d.y * sn, -d.x * sn + d.y * c) / s.zw;   // 楕円の中で、縁が 1
        float t = leakTime;
        float2 w = float2(Fbm(p * 1.3 + seed + float2(t * 0.8, 0)),
                          Fbm(p * 1.3 + seed + 5.2 + float2(0, t * 0.8)));
        float2 q = p + w * 0.6;
        float2 w2 = float2(Fbm(q * 2.4 + seed + 11.3 - t * 0.5), Fbm(q * 2.4 + seed + 3.7 + t * 0.5));
        q += w2 * 0.22;
        float f = saturate(1 - dot(q, q));
        float mottle = max(0, 0.85 + 0.6 * Fbm(q * 3.1 + seed + 23.1 + t * 0.4));
        sum += leakColor[k].rgb * f * mottle;
    }
    return float4(sum, 0);
}

// ベルの爆風: 画素 pos に見える絵を、どれだけずれた所から読むか。玉を中心に画面が手前へ膨らむ(中心へ寄った所を読む = 拡大)。
// 一様に拡大すると平らな板が動いただけに見えるので、光漏れと同じくノイズをノイズでゆがめて(ドメインワープ)、
// 空気の塊がぶつかったように、迫り方を場所ごとに変え、向きも崩す
float2 ShockOffset(float2 pos) {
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

// 光の強さは、元の絵にかける(ブルームは、もうかけた絵から作っている)。レンズフレアは明るい効果だけから
// 作るので、ここで同じ倍率をかける(ふつうの文字はゴーストを作らない)
float4 CompositePS(V i) : SV_Target {
    // 光のにじみ(extra)と闇のにじみ(dark)は、縦横が半分の絵。ちょうど半分の位置を読む
    // 爆風: 絵とにじみをずれた位置から読む。迫ってくる瞬間は放射状にぶれ、戻る間は 2 つの絵が近づいて重なる。
    // ぶれは 8 点の平均で、赤は手前寄り、青は奥寄りの点を多く取って色を割る。点の位置を画素ごとに散らし、段を見えなくする
    // (レンズフレアはレンズの中の光なので、ずらさない)
    float2 at = i.pos.xy;
    float2 apart = 0;
    float3 base;
    if(shock.x != 0) {
        float2 o = ShockOffset(at);
        float2 rush = (at - shockCenter.xy) * shockMisc.x + o * 0.25;
        float turn = shockCenter.w + shock.w * 0.4;             // 二重の向き。鳴るたびに違い、ゆっくり回る(行き来はさせない)
        apart = float2(cos(turn), sin(turn)) * shockMisc.y;
        float jitter = frac(sin(dot(at, float2(12.9898, 78.233))) * 43758.5453);
        at -= o;
        base = 0;
        float3 weight = 0;
        [unroll] for(int k = 0; k < 8; ++k) {
            float x = (k + jitter) / 8;                         // 0 = 手前、1 = 奥
            float3 c = float3(1.5 - x, 1, 0.5 + x);
            float2 from = at - rush * (x - 0.5);
            base += c * (src.SampleLevel(linearClamp, (from + apart) * texel, 0).rgb + src.SampleLevel(linearClamp, (from - apart) * texel, 0).rgb) * 0.5;
            weight += c;
        }
        base /= weight;
    } else base = src.Sample(linearClamp, i.uv).rgb;
    float3 c = Lit(base) + (extra.SampleLevel(linearClamp, DoubleUv(extra, at + apart), 0).rgb +
                             extra.SampleLevel(linearClamp, DoubleUv(extra, at - apart), 0).rgb) * 0.5 * intensity
             + flare.Sample(linearClamp, i.uv).rgb * flareIntensity * lightScale;
    // 闇のにじみ: 光を吸い取る(足し引きでなくかけ算なので、負にならず、背景の色合いを保って暗くなる)
    if(darkIntensity > 0) c *= exp(-max(dark.SampleLevel(linearClamp, DoubleUv(dark, at), 0).rgb, 0) * darkIntensity);
    float3 bg = Background();
    c = bg + (c - bg) * exposure;
    // 光の量の絵は、ここで sRGB のガンマをかけて出す。トーンカーブ(SoftClip)はガンマのかかった値で決めたので、
    // ガンマをかけた後にかける(どちらの絵でも、100% のときの文字の見た目が同じになる)
    if(hdrWhite > 0) {
        // HDR: 光の量のまま出す(scRGB)。ふつうの白(1)を Windows の SDR の白の明るさにそろえ、白より明るい光は
        // 押し込まずにそのまま出す。上限の手前からだけ、上限へなめらかに近づける(色合いを保つよう、3 色を同じ比で縮める)
        float3 l = linearLight > 0 ? max(c, 0) : ToLinear(c);
        float top = max(hdrPeak / hdrWhite, 1);
        float k = min(1, 0.8 * top);
        float m = max(l.r, max(l.g, l.b));
        if(m > k && top > k) l *= (k + (top - k) * (1 - exp(-(m - k) / (top - k)))) / m;
        return float4(l * hdrWhite, 1);
    }
    if(linearLight > 0) c = ToGamma(c);
    return float4(SoftClip(max(c, 0)), 1);
}
)";

// 後処理のシェーダーへ渡す値(16バイト単位にそろえる)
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

D2D1_COLOR_F Renderer::Col(Color c, float intensity) const {
    return linearLight ? ToLinearColor(c, intensity) : ToColor(c, intensity);
}

// ベルの玉と縁の光の倍率。光の量の絵では、明るさの倍率は「光の何倍か」なので、ガンマのかかった値に掛けていた
// ころ(玉の 12 は光の量で約 240 倍)より、ずっと控えめになる。目がくらむ光源らしさを戻すため、光の量のときだけ強める
float Renderer::BellBoost() const { return tune.bellBoost; }

// 芯のまわりの淡い光(光の量の絵で使う)。いまのブラシの色で、芯の縁(inner)で peak、外の縁(outer)で 0 になるよう、
// 外側ほど薄れる光を同心の円の足し合わせで描く(加算合成の中で呼ぶ)。
// 縁のくっきりした平らな円 1 枚だと、光の量の絵ではガンマをかけたときに淡い所が持ち上がって、円の縁が目立つ
void Renderer::FillGlow(D2D1_POINT_2F c, float inner, float outer, float peak, int layers) {
    if(outer <= inner || peak <= 0.0f) return;
    auto falloff = [&](float t) { return peak * (1.0f - t) * (1.0f - t); };   // t: 芯の縁 0 → 外の縁 1
    for(int i = 0; i < layers; ++i) {
        float t0 = (float)i / layers, t1 = (float)(i + 1) / layers;
        float r = inner + (outer - inner) * t1;              // この円の内側すべてに、この層の分が足される
        brush_->SetOpacity(std::clamp(falloff(t0) - falloff(t1), 0.0f, 1.0f));
        dc_->FillEllipse(D2D1::Ellipse(c, r, r), brush_);
    }
}

void Renderer::StampGlow(D2D1_POINT_2F c, float inner, float outer, float peak) {
    if(outer <= inner || peak <= 0.0f) return;
    int k = std::clamp((int)std::lround(inner / outer * (kGlowMasks - 1)), 0, kGlowMasks - 1);
    ID2D1Bitmap*& mask = glowMasks_[k];
    if(!mask) {
        // 中心からの距離 r(外の縁 = 1)で、芯の内側は 1、芯の縁から外の縁へ (1 - t)^2 で 0 へ(FillGlow と同じ)
        const int n = kGlowMaskSize;
        const float q = (float)k / (kGlowMasks - 1);
        std::vector<uint8_t> pixels((size_t)n * n);
        for(int y = 0; y < n; ++y)
            for(int x = 0; x < n; ++x) {
                float dx = (x + 0.5f) / n * 2.0f - 1.0f, dy = (y + 0.5f) / n * 2.0f - 1.0f;
                float r = std::sqrt(dx * dx + dy * dy), v = 0.0f;
                if(r <= q) v = 1.0f;
                else if(r < 1.0f) v = (1.0f - (r - q) / (1.0f - q)) * (1.0f - (r - q) / (1.0f - q));
                pixels[(size_t)y * n + x] = (uint8_t)std::lround(v * 255.0f);
            }
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if(FAILED(dc_->CreateBitmap(D2D1::SizeU(n, n), pixels.data(), n, props, &mask))) {
            mask = nullptr;
            FillGlow(c, inner, outer, peak, 8);
            return;
        }
    }
    // 不透明度の絵は、アンチエイリアスを切って描く決まり。濃さが 1 を超えるぶんは重ねて足す
    D2D1_ANTIALIAS_MODE before = dc_->GetAntialiasMode();
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    D2D1_RECT_F dest = D2D1::RectF(c.x - outer, c.y - outer, c.x + outer, c.y + outer);
    for(float left = peak; left > 0.0f; left -= 1.0f) {
        brush_->SetOpacity(std::min(left, 1.0f));
        dc_->FillOpacityMask(mask, brush_, &dest, nullptr);
    }
    dc_->SetAntialiasMode(before);
}

// 16ビットの浮動小数(half)を float にする(露出の測りを CPU で読むため)
static float HalfToFloat(uint16_t h) {
    int exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    float v;
    if(exponent == 0) v = std::ldexp((float)mantissa, -24);                 // 非正規化数
    else if(exponent == 31) v = mantissa ? 0.0f : 65504.0f;                 // NaN は 0、無限大は最大値に
    else v = std::ldexp((float)(mantissa | 0x400), exponent - 25);
    return (h & 0x8000) ? -v : v;
}

// ---------------------------------------------------------------------------
// 準備・後始末
// ---------------------------------------------------------------------------
bool Renderer::Init(HWND hwnd, const CellMetrics& cell) {
    hwnd_ = hwnd;
    cell_ = cell;
    QueryPerformanceFrequency(&frequency_);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    width_ = std::max(1L, rc.right);
    height_ = std::max(1L, rc.bottom);

    if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                                reinterpret_cast<void**>(&factory_)))) return false;
    if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(&dwrite_)))) return false;
    return CreateFonts() && CreateDevice() && CompileShaders() && CreateSizeDependent();
}

// フォントの書式を作る(起動時と、セルの大きさ・フォントを変えたとき)
bool Renderer::CreateFonts() {
    // GDI 版と同じ行の高さ(px)になる大きさで、フォントの種類ごとに書式を作る。
    // 半角は fontHeight、全角・記号は2セル幅に収まる wideFontHeight
    struct { FontKind kind; const wchar_t* family; float height; } fonts[] = {
        {Narrow, cell_.narrowFont.c_str(), (float)cell_.fontHeight},
        {Wide,   cell_.wideFont.c_str(),   (float)cell_.wideFontHeight},
        {Symbol, cell_.symbolFont.c_str(), (float)cell_.wideFontHeight},
        // 絵文字は同じ高さだと小さく見えるので、少し大きく(はみ出す分は Shape がセルの幅に縮める)
        {Emoji,  cell_.emojiFont.c_str(),  (float)cell_.wideFontHeight * 1.25f},
    };
    // 書体の違い(太い字・斜体)ごとにも作る。フォントに太字・斜体が無ければ、DirectWrite が線を太らせ・傾けて作る
    for(int style = 0; style < kStyleCount; ++style) {
        for(auto& f : fonts) {
            IDWriteTextFormat* format = nullptr;
            if(FAILED(dwrite_->CreateTextFormat(f.family, nullptr,
                    (style & kStyleHeavy) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                    (style & kStyleItalic) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL,
                    // 全角は em を2セル幅にする(全角の字の送り幅は 1em)。行の高さ(アセント+ディセント)で合わせると、
                    // 行の高さが em より大きいフォント(Noto Sans JP は約 1.45em)ほど字が小さくなる。
                    // MS ゴシックは行の高さ = em なので、どちらで合わせても同じ。IME の窓(GDI の負の高さ = em)ともそろう
                    f.kind == Wide ? f.height : EmSizeForHeight(dwrite_, f.family, f.height), L"ja-jp", &format)))
                return false;
            format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);         // セルの横の真ん中
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            formats_[style][f.kind] = format;
        }
    }

    // 半角フォントのベースライン(セルの上端から)。全部の文字をこのベースラインにそろえる
    IDWriteTextLayout* probe = nullptr;
    if(FAILED(dwrite_->CreateTextLayout(L"M", 1, formats_[0][Narrow], (float)cell_.width,
                                        (float)cell_.height, &probe))) return false;
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    probe->GetLineMetrics(&line, 1, &lines);
    baseline_ = line.baseline;
    probe->Release();
    CapturePrimaryFaces();

    // 下線の位置と太さ: 半角フォントの値(ベースラインから下へ)。セルの中に収める
    float position = baseline_ + 2.0f, thickness = 1.0f;   // 測れないときの値
    DWRITE_FONT_METRICS m{};
    if(FontMetricsOf(dwrite_, cell_.narrowFont.c_str(), m) && m.designUnitsPerEm > 0) {
        float unit = EmSizeForHeight(dwrite_, cell_.narrowFont.c_str(), (float)cell_.fontHeight) / m.designUnitsPerEm;
        position = baseline_ - m.underlinePosition * unit;
        thickness = m.underlineThickness * unit;
    }
    underlineThickness_ = std::max(1.0f, std::round(thickness));
    underlineTop_ = std::clamp(std::round(position), 0.0f, (float)cell_.height - underlineThickness_);
    return true;
}

void Renderer::ReleaseFonts() {
    for(auto& kv : shapes_) SafeRelease(kv.second.layout);
    shapes_.clear();
    formShapes_.clear();   // 顔は primaryFaces_ のもの(下で解放する)
    for(auto& face : primaryFaces_) SafeRelease(face);
    for(auto& kv : sprites_) {
        SafeRelease(kv.second.bitmap);
        SafeRelease(kv.second.linearBitmap);
    }
    sprites_.clear();
    for(auto& styles : formats_)
        for(auto& f : styles) SafeRelease(f);
}

bool Renderer::SetCellMetrics(const CellMetrics& cell) {
    ReleaseFonts();
    cell_ = cell;
    return CreateFonts();
}

void Renderer::Release() {
    ReleaseFonts();
    ReleaseSizeDependent();
    SafeRelease(fullscreenVs_);
    SafeRelease(prefilterPs_);
    SafeRelease(downsamplePs_);
    SafeRelease(copyPs_);
    SafeRelease(upsamplePs_);
    SafeRelease(maxDownPs_);
    SafeRelease(flarePs_);
    SafeRelease(measurePs_);
    SafeRelease(compositePs_);
    SafeRelease(linear_);
    SafeRelease(additiveBlend_);
    SafeRelease(params_);
    SafeRelease(leakPs_);
    SafeRelease(leakBuffer_);
    SafeRelease(brush_);
    for(auto& m : glowMasks_) SafeRelease(m);
    SafeRelease(colorMatrix_);
    SafeRelease(defaultTextParams_);
    SafeRelease(linearTextParams_);
    SafeRelease(dc_);
    SafeRelease(d2dDevice_);
    if(frameWait_) CloseHandle(frameWait_);
    frameWait_ = nullptr;
    SafeRelease(swapChain_);
    SafeRelease(hdrFactory_);
    if(d3d_) d3d_->ClearState();
    SafeRelease(d3d_);
    SafeRelease(device_);
    SafeRelease(dwrite_);
    SafeRelease(factory_);
}

// Direct3D 11 のデバイス、Direct2D のデバイス、スワップチェーン
bool Renderer::CreateDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;   // Direct2D と共有するために必要
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                  D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   (UINT)std::size(levels), D3D11_SDK_VERSION, &device_, nullptr, &d3d_);
    if(FAILED(hr)) {   // GPU が使えなければ、ソフトウェア(WARP)で描く
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                               (UINT)std::size(levels), D3D11_SDK_VERSION, &device_, nullptr, &d3d_);
        if(FAILED(hr)) return false;
    }

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* dxgiFactory = nullptr;
    bool ok = SUCCEEDED(device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice))) &&
              SUCCEEDED(factory_->CreateDevice(dxgiDevice, &d2dDevice_)) &&
              SUCCEEDED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_)) &&
              SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) &&
              SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&dxgiFactory)));
    if(ok) {
        // フリップ方式。溜めるフレームを1枚にするため、待てるオブジェクトを付ける
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = (UINT)width_;
        desc.Height = (UINT)height_;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_NONE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        if(FAILED(dxgiFactory->CreateSwapChainForHwnd(device_, hwnd_, &desc, nullptr, nullptr, &swapChain_))) {
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;   // 古い Windows 10 向け
            ok = SUCCEEDED(dxgiFactory->CreateSwapChainForHwnd(device_, hwnd_, &desc, nullptr, nullptr,
                                                               &swapChain_));
        }
        if(ok) dxgiFactory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
    }
    if(ok) {
        IDXGISwapChain2* swapChain2 = nullptr;
        if(SUCCEEDED(swapChain_->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void**>(&swapChain2)))) {
            swapChain2->SetMaximumFrameLatency(1);
            frameWait_ = swapChain2->GetFrameLatencyWaitableObject();
            swapChain2->Release();
        }
        dc_->SetDpi(96.0f, 96.0f);   // DIP = px
        // 描画先が浮動小数なので ClearType は使えない
        dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        // 文字のアンチエイリアスの補正。DirectWrite の既定(システムの設定。gamma 1.8〜2.2 とコントラストの強調)は、
        // ガンマのかかった値の描き先で混ぜる前提で、縁の濃さを「光の量で混ぜたように見える」よう補正する。
        // 光の量の絵では、混ぜ合わせがもう光の量なので、補正を重ねないよう gamma 1.0・強調なしのものを使う
        SafeRelease(defaultTextParams_);
        SafeRelease(linearTextParams_);
        if(SUCCEEDED(dwrite_->CreateRenderingParams(&defaultTextParams_))) {
            IDWriteFactory1* dwrite1 = nullptr;
            if(SUCCEEDED(dwrite_->QueryInterface(__uuidof(IDWriteFactory1), reinterpret_cast<void**>(&dwrite1)))) {
                IDWriteRenderingParams1* params = nullptr;
                if(SUCCEEDED(dwrite1->CreateCustomRenderingParams(1.0f, 0.0f, 0.0f, 0.0f, DWRITE_PIXEL_GEOMETRY_FLAT,
                        defaultTextParams_->GetRenderingMode(), &params)))
                    linearTextParams_ = params;
                dwrite1->Release();
            }
        }
        ok = SUCCEEDED(dc_->CreateSolidColorBrush(ToColor(kDefaultFg), &brush_));
        // エフェクトの途中の絵を浮動小数で持つ(絵文字に 1 を超える明るさをかけても、途中で切り詰めない)
        D2D1_RENDERING_CONTROLS controls{};
        dc_->GetRenderingControls(&controls);
        controls.bufferPrecision = D2D1_BUFFER_PRECISION_16BPC_FLOAT;
        dc_->SetRenderingControls(&controls);
        // 作れなくても、絵文字を(明るさ・フェードなしで)ふつうに描くだけなので、失敗にはしない
        if(FAILED(dc_->CreateEffect(kClsidColorMatrix, &colorMatrix_))) colorMatrix_ = nullptr;
    }
    SafeRelease(dxgiFactory);
    SafeRelease(adapter);
    SafeRelease(dxgiDevice);
    return ok;
}

bool Renderer::CompileShaders() {
    auto compile = [&](const char* entry, const char* target, ID3DBlob** blob) {
        ID3DBlob* errors = nullptr;
        HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "bloom", nullptr, nullptr,
                                entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob, &errors);
        if(errors) {
            if(FAILED(hr)) MessageBoxA(hwnd_, (const char*)errors->GetBufferPointer(), entry, MB_ICONERROR);
            errors->Release();
        }
        return SUCCEEDED(hr);
    };
    auto pixel = [&](const char* entry, ID3D11PixelShader** ps) {
        ID3DBlob* blob = nullptr;
        bool ok = compile(entry, "ps_4_0", &blob) &&
                  SUCCEEDED(device_->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                                       nullptr, ps));
        SafeRelease(blob);
        return ok;
    };
    ID3DBlob* vsBlob = nullptr;
    bool ok = compile("FullscreenVS", "vs_4_0", &vsBlob) &&
              SUCCEEDED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                                    nullptr, &fullscreenVs_));
    SafeRelease(vsBlob);
    ok = ok && pixel("PrefilterPS", &prefilterPs_) && pixel("DownsamplePS", &downsamplePs_) &&
         pixel("UpsamplePS", &upsamplePs_) && pixel("MaxDownPS", &maxDownPs_) &&
         pixel("FlarePS", &flarePs_) && pixel("MeasurePS", &measurePs_) &&
         pixel("CompositePS", &compositePs_) && pixel("LeakPS", &leakPs_) &&
         pixel("CopyPS", &copyPs_);
    if(!ok) return false;

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if(FAILED(device_->CreateSamplerState(&sampler, &linear_))) return false;

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if(FAILED(device_->CreateBlendState(&blend, &additiveBlend_))) return false;

    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(PostParams);
    buffer.Usage = D3D11_USAGE_DEFAULT;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if(FAILED(device_->CreateBuffer(&buffer, nullptr, &params_))) return false;
    buffer.ByteWidth = sizeof(LeakParams);
    return SUCCEEDED(device_->CreateBuffer(&buffer, nullptr, &leakBuffer_));
}

bool Renderer::CreateRenderTexture(RenderTexture& rt, int width, int height) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = (UINT)width;
    desc.Height = (UINT)height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    rt.width = width;
    rt.height = height;
    return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &rt.texture)) &&
           SUCCEEDED(device_->CreateRenderTargetView(rt.texture, nullptr, &rt.rtv)) &&
           SUCCEEDED(device_->CreateShaderResourceView(rt.texture, nullptr, &rt.srv));
}

void Renderer::ReleaseRenderTexture(RenderTexture& rt) {
    SafeRelease(rt.srv);
    SafeRelease(rt.rtv);
    SafeRelease(rt.texture);
}

// 窓の大きさで決まるもの: バックバッファ、HDR の絵(scene)と、その Direct2D の描画先、ブルームの段
bool Renderer::CreateSizeDependent() {
    ID3D11Texture2D* back = nullptr;
    if(FAILED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)))) return false;
    HRESULT hr = device_->CreateRenderTargetView(back, nullptr, &backBuffer_);
    back->Release();
    if(FAILED(hr) || !CreateRenderTexture(scene_, width_, height_)) return false;

    IDXGISurface* surface = nullptr;
    if(FAILED(scene_.texture->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void**>(&surface)))) return false;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    hr = dc_->CreateBitmapFromDxgiSurface(surface, &props, &sceneBitmap_);
    surface->Release();
    if(FAILED(hr)) return false;
    // 太字の闇の絵・光の絵とその段は、初めて要るフレームで作る(EnsureLayer。太字の無い画面ではメモリを使わない)

    // ブルームの段: 1/2, 1/4, ... (どちらかの辺が 2px を切るところでやめる)
    int w = width_, h = height_;
    for(int i = 0; i < kBloomLevels; ++i) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        if(!CreateRenderTexture(bloom_[i], w, h) || !CreateRenderTexture(effect_[i], w, h)) return false;
    }
    // レンズフレアは 1/4 の大きさで描く(ぼやけていてよい)。その元は 1/8(明るさの山を残した縮小)
    if(!CreateRenderTexture(flareSource_, bloom_[2].width, bloom_[2].height) ||
       !CreateRenderTexture(flare_, bloom_[1].width, bloom_[1].height)) return false;

    // 露出の測り(1×1)と、それを CPU で読むための写し(数フレーム遅れで、待たずに読む)
    if(!CreateRenderTexture(measure_, 1, 1)) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 1;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for(int i = 0; i < kReadbackCount; ++i) {
        readbackFilled_[i] = false;
        if(FAILED(device_->CreateTexture2D(&desc, nullptr, &readback_[i]))) return false;
    }
    readbackNext_ = 0;
    return true;
}

void Renderer::ReleaseSizeDependent() {
    if(dc_) dc_->SetTarget(nullptr);
    SafeRelease(backBitmap_);
    SafeRelease(minimapGlowBitmap_);
    SafeRelease(minimapBitmap_);
    SafeRelease(sceneBitmap_);
    SafeRelease(darkBitmap_);
    SafeRelease(boldBitmap_);
    ReleaseRenderTexture(boldScene_);
    for(auto& level : dark_) ReleaseRenderTexture(level);
    ReleaseRenderTexture(darkScene_);
    for(auto& level : bloom_) ReleaseRenderTexture(level);
    for(auto& level : effect_) ReleaseRenderTexture(level);
    ReleaseRenderTexture(flare_);
    ReleaseRenderTexture(flareSource_);
    ReleaseRenderTexture(measure_);
    for(auto& r : readback_) SafeRelease(r);
    ReleaseRenderTexture(scene_);
    SafeRelease(backBuffer_);
}

// ---------------------------------------------------------------------------
// HDR
// ---------------------------------------------------------------------------

// Windows の「SDR コンテンツの明るさ」(nit)。GDI の画面の名前(\\.\DISPLAY1 など)で探す。分からなければ 80
static float SdrWhiteNits(const wchar_t* gdiName) {
    UINT32 pathCount = 0, modeCount = 0;
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return 80.0f;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
       ERROR_SUCCESS) return 80.0f;
    for(UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        if(DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        if(wcscmp(source.viewGdiDeviceName, gdiName) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        white.header.size = sizeof(white);
        white.header.adapterId = paths[i].targetInfo.adapterId;
        white.header.id = paths[i].targetInfo.id;
        if(DisplayConfigGetDeviceInfo(&white.header) != ERROR_SUCCESS) return 80.0f;
        return white.SDRWhiteLevel / 1000.0f * 80.0f;   // 1000 が 80 nit
    }
    return 80.0f;
}

// バックバッファの絵の形と色空間を変える。HDR: FP16 の光の量(scRGB)。SDR: 8 ビットの sRGB
bool Renderer::SetBackFormat(bool hdr) {
    IDXGISwapChain3* swapChain3 = nullptr;
    if(FAILED(swapChain_->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain3))))
        return !hdr;
    const DXGI_COLOR_SPACE_TYPE space = hdr ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                            : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    ReleaseSizeDependent();
    if(d3d_) d3d_->ClearState();
    bool ok = SUCCEEDED(swapChain_->ResizeBuffers(0, (UINT)width_, (UINT)height_,
                            hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM,
                            DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT));
    UINT support = 0;
    if(ok && SUCCEEDED(swapChain3->CheckColorSpaceSupport(space, &support)) &&
       (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
        ok = SUCCEEDED(swapChain3->SetColorSpace1(space));
    else if(hdr) ok = false;
    swapChain3->Release();
    if(!ok && hdr) {   // HDR にできなければ SDR に戻す
        swapChain_->ResizeBuffers(0, (UINT)width_, (UINT)height_, DXGI_FORMAT_B8G8R8A8_UNORM,
                                  DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    }
    CreateSizeDependent();
    return ok;
}

bool Renderer::RefreshHdr() {
    hdrDirty_ = false;
    if(!swapChain_) return false;
    // 窓といちばん広く重なる画面を探す(画面の構成が変わると古い工場は古い情報を返すので、毎回作り直す)
    SafeRelease(hdrFactory_);
    bool displayHdr = false;
    float white = 80.0f, peak = 80.0f;
    if(SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&hdrFactory_)))) {
        RECT window;
        GetWindowRect(hwnd_, &window);
        long bestArea = -1;
        IDXGIAdapter1* adapter = nullptr;
        for(UINT a = 0; hdrFactory_->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
            IDXGIOutput* output = nullptr;
            for(UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
                IDXGIOutput6* output6 = nullptr;
                DXGI_OUTPUT_DESC1 desc{};
                if(SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&output6))) &&
                   SUCCEEDED(output6->GetDesc1(&desc))) {
                    const RECT& r = desc.DesktopCoordinates;
                    long w = std::max(0L, std::min(window.right, r.right) - std::max(window.left, r.left));
                    long h = std::max(0L, std::min(window.bottom, r.bottom) - std::max(window.top, r.top));
                    if(w * h > bestArea) {
                        bestArea = w * h;
                        displayHdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                        peak = desc.MaxLuminance;
                        white = displayHdr ? SdrWhiteNits(desc.DeviceName) : 80.0f;
                    }
                }
                SafeRelease(output6);
                output->Release();
            }
            adapter->Release();
        }
    }
    displayHdr_ = displayHdr;
    const bool want = displayHdr && tune.hdrEnable >= 0.5f;
    hdrWhite_ = std::max(1.0f, white * tune.hdrWhiteScale / 80.0f);
    hdrPeak_ = std::max(hdrWhite_, std::min(peak > 0.0f ? peak : tune.hdrMaxNits, tune.hdrMaxNits) / 80.0f);
    if(want == hdr_) return false;
    hdr_ = SetBackFormat(want) && want;
    ShowHdrBadge();
    return true;
}

// 描き終えたバックバッファ(表示するのと同じ絵)を保存する(capture.cpp)
void Renderer::CaptureFrame() {
    std::wstring base;
    base.swap(captureBase_);
    ID3D11Texture2D* back = nullptr;
    bool ok = SUCCEEDED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))) &&
              SaveCapture(device_, d3d_, back, hdr_, hdrWhite_, hdrPeak_, base, captureSummary_);
    SafeRelease(back);
    if(!ok && captureSummary_.empty()) captureSummary_ = base;
    PostMessageW(hwnd_, WM_AHRT_CAPTURED, ok ? 1 : 0, 0);
}

// バックバッファ(後処理の後の、画面に出す絵)へ Direct2D で描くための描き先
bool Renderer::EnsureBackBitmap() {
    if(backBitmap_) return true;
    IDXGISurface* surface = nullptr;
    if(FAILED(swapChain_->GetBuffer(0, __uuidof(IDXGISurface), reinterpret_cast<void**>(&surface)))) return false;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(hdr_ ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    HRESULT hr = dc_->CreateBitmapFromDxgiSurface(surface, &props, &backBitmap_);
    surface->Release();
    if(FAILED(hr)) { backBitmap_ = nullptr; return false; }
    return true;
}

void Renderer::SetFrameGraph(bool on) {
    if(on == frameGraph_) return;
    frameGraph_ = on;
    graphHead_ = graphCount_ = 0;
    graphLastStart_.QuadPart = 0;
    if(!on && badgeT_ < 0.0f) SafeRelease(backBitmap_);
}

// フレームのグラフ: 横軸は直近のフレーム(右端が今)、縦軸は時間(ms。下が 0、上が 50ms)。
// 線 = フレームの間隔(1/fps)、棒 = そのフレームの処理時間。16.7ms と 33.3ms(60fps / 30fps)に目盛り。
// 止まっていた後の最初のフレーム(間隔が 250ms を超える)は間隔を描かず、線をそこで切る。
// 下地は敷かず、すべて加算で重ねる(端末の文字は見えたまま)
void Renderer::DrawFrameGraph(const LARGE_INTEGER& frameStart) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double freq = (double)frequency_.QuadPart;
    FrameSample sample;
    sample.workMs = (float)(tickMs_ + (now.QuadPart - frameStart.QuadPart) * 1000.0 / freq);
    if(graphLastStart_.QuadPart != 0) {
        sample.intervalMs = (float)((frameStart.QuadPart - graphLastStart_.QuadPart) * 1000.0 / freq);
        sample.gap = sample.intervalMs > 250.0f;
    }
    graphLastStart_ = frameStart;
    graph_[graphHead_] = sample;
    graphHead_ = (graphHead_ + 1) % kGraphSamples;
    graphCount_ = std::min(graphCount_ + 1, kGraphSamples);
    if(!EnsureBackBitmap()) return;

    // 大きさ: 文字の大きさに合わせる(1 フレーム = step px)
    const float size = std::max(11.0f, cell_.fontHeight * 0.95f);
    const float step = std::max(1.0f, std::round(cell_.fontHeight / 16.0f));
    const float w = step * kGraphSamples, h = std::round(size * 4.5f);
    const float margin = std::round(size * 0.6f);
    float right = width_ - margin;
    if(minimapShown_) right = std::min(right, minimapRect_.left - margin);
    const float left = right - w, bottom = height_ - margin, top = bottom - h;
    const float kTopMs = 50.0f;
    auto Y = [&](float ms) { return bottom - std::min(ms, kTopMs) / kTopMs * h; };
    // 明るさ(HDR の描き先は scRGB: 1 = 80 nit。SDR は 0〜1)。ふつうの白を超えない
    const float white = hdr_ ? hdrWhite_ : 1.0f;
    auto C = [&](float r, float g, float b) { return D2D1::ColorF(r * white, g * white, b * white, 1.0f); };

    dc_->SetTarget(backBitmap_);
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    // 枠の底と目盛り(60fps / 30fps)
    brush_->SetColor(C(0.10f, 0.10f, 0.12f));
    dc_->DrawLine(D2D1::Point2F(left, bottom + 0.5f), D2D1::Point2F(right, bottom + 0.5f), brush_, 1.0f);
    brush_->SetColor(C(0.07f, 0.09f, 0.07f));
    dc_->DrawLine(D2D1::Point2F(left, Y(1000.0f / 60) + 0.5f), D2D1::Point2F(right, Y(1000.0f / 60) + 0.5f), brush_, 1.0f);
    brush_->SetColor(C(0.09f, 0.07f, 0.05f));
    dc_->DrawLine(D2D1::Point2F(left, Y(1000.0f / 30) + 0.5f), D2D1::Point2F(right, Y(1000.0f / 30) + 0.5f), brush_, 1.0f);
    // 古い順に並べる(i = 0 がいちばん古い。右端に今のフレーム)
    auto At = [&](int i) -> const FrameSample& {
        return graph_[(graphHead_ - graphCount_ + i + kGraphSamples) % kGraphSamples];
    };
    const float x0 = right - step * graphCount_;
    // 処理時間の棒(橙)。上限を超えたものは明るく
    for(int i = 0; i < graphCount_; ++i) {
        const FrameSample& s = At(i);
        const float x = x0 + step * i;
        brush_->SetColor(s.workMs > kTopMs ? C(0.55f, 0.18f, 0.05f) : C(0.30f, 0.15f, 0.03f));
        dc_->FillRectangle(D2D1::RectF(x, Y(s.workMs), x + step, bottom), brush_);
    }
    // フレームの間隔の線(水色)。止まっていた後の所で切る
    brush_->SetColor(C(0.15f, 0.55f, 0.65f));
    const float stroke = std::max(1.0f, step * 1.25f);
    for(int i = 1; i < graphCount_; ++i) {
        const FrameSample& a = At(i - 1);
        const FrameSample& b = At(i);
        if(a.gap || b.gap) continue;
        dc_->DrawLine(D2D1::Point2F(x0 + step * (i - 0.5f), Y(a.intervalMs)),
                      D2D1::Point2F(x0 + step * (i + 0.5f), Y(b.intervalMs)), brush_, stroke);
    }
    // 数字: 直近 0.5 秒の平均(fps、間隔、処理時間)
    float sumInterval = 0, sumWork = 0;
    int n = 0;
    for(int i = graphCount_ - 1; i >= 0 && sumInterval < 500.0f; --i) {
        const FrameSample& s = At(i);
        if(s.gap) break;
        sumInterval += s.intervalMs;
        sumWork += s.workMs;
        ++n;
    }
    IDWriteTextFormat* format = nullptr;
    IDWriteTextLayout* layout = nullptr;
    wchar_t text[96];
    if(n > 0) swprintf(text, 96, L"%.0f fps   %.1f ms / frame   work %.1f ms",
                       n * 1000.0f / sumInterval, sumInterval / n, sumWork / n);
    else swprintf(text, 96, L"-- fps   work %.1f ms", sample.workMs);
    if(SUCCEEDED(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL, size * 0.72f, L"en-us", &format)) &&
       SUCCEEDED(dwrite_->CreateTextLayout(text, (UINT32)wcslen(text), format, w, 100, &layout))) {
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        GlyphShape shape;
        shape.layout = layout;
        DrawTextLight(shape, left, top - m.height, C(0.55f, 0.58f, 0.6f), true);
    }
    SafeRelease(layout);
    SafeRelease(format);
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    dc_->EndDraw();
    dc_->SetTarget(nullptr);
}

void Renderer::DrawHdrBadge() {
    if(badgeT_ < 0.0f || exportMode) return;
    LARGE_INTEGER now;
    Now(now);
    badgeT_ += (float)((now.QuadPart - badgeLast_.QuadPart) / (double)frequency_.QuadPart);
    badgeLast_ = now;
    const float kIn = 0.25f, kHold = 3.5f, kOut = 1.0f;
    if(badgeT_ >= kHold + kOut) {   // 消えた: 描き先を捨てる(次の切り替えまで要らない。グラフを出していれば残す)
        badgeT_ = -1.0f;
        if(!frameGraph_) SafeRelease(backBitmap_);
        return;
    }
    if(!EnsureBackBitmap()) { badgeT_ = -1.0f; return; }
    // 濃さ: すっと出て、しばらく残り、ゆっくり消える
    float fade = badgeT_ < kIn ? badgeT_ / kIn
               : badgeT_ < kHold ? 1.0f : 1.0f - (badgeT_ - kHold) / kOut;
    fade = fade * fade * (3.0f - 2.0f * fade);
    // 明るさ(HDR の描き先は scRGB: 1 = 80 nit。SDR の描き先は 0〜1)。HDR では「HDR」の字が、ふつうの白から
    // 上限の明るさへ 0.8 秒かけて灯る。数字はふつうの白より少し暗く
    const float white = hdr_ ? hdrWhite_ : 1.0f;
    float glow = std::clamp((badgeT_ - kIn) / 0.8f, 0.0f, 1.0f);
    glow = glow * glow * (3.0f - 2.0f * glow);
    const float title = hdr_ ? (hdrWhite_ + (hdrPeak_ - hdrWhite_) * glow) : 1.0f;

    const float size = std::max(11.0f, cell_.fontHeight * 0.95f);
    IDWriteTextFormat* big = nullptr;
    IDWriteTextFormat* small = nullptr;
    IDWriteTextLayout* label = nullptr;
    IDWriteTextLayout* detail = nullptr;
    wchar_t text[48];
    if(hdr_) swprintf(text, 48, L"%.0f nit", hdrPeak_ * 80.0f);
    else swprintf(text, 48, L"%ls", displayHdr_ ? L"HDR off" : L"");
    bool ok = SUCCEEDED(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                                  DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &big)) &&
              SUCCEEDED(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                  size * 0.72f, L"en-us", &small)) &&
              SUCCEEDED(dwrite_->CreateTextLayout(hdr_ ? L"HDR" : L"SDR", 3, big, 1000, 100, &label)) &&
              SUCCEEDED(dwrite_->CreateTextLayout(text, (UINT32)wcslen(text), small, 1000, 100, &detail));
    if(ok) {
        DWRITE_TEXT_METRICS lm{}, dm{};
        label->GetMetrics(&lm);
        detail->GetMetrics(&dm);
        const float pad = size * 0.45f, gap = dm.width > 0 ? size * 0.35f : 0.0f;
        const float w = pad + lm.width + gap + dm.width + pad, h = lm.height + pad * 0.6f;
        const float x = width_ - w - size * 0.6f, y = size * 0.6f;
        const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), h * 0.5f, h * 0.5f);
        dc_->SetTarget(backBitmap_);
        dc_->BeginDraw();
        dc_->SetTransform(D2D1::Matrix3x2F::Identity());
        // 下地: 文字の上でも読めるよう、暗く半透明に
        brush_->SetColor(D2D1::ColorF(0.01f * white, 0.012f * white, 0.02f * white, 0.8f * fade));
        dc_->FillRoundedRectangle(pill, brush_);
        // 縁: ふつうの白の半分の明るさの細い線
        brush_->SetColor(D2D1::ColorF(0.5f * white * fade, 0.55f * white * fade, 0.6f * white * fade, 1.0f));
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        dc_->DrawRoundedRectangle(pill, brush_, std::max(1.0f, size * 0.08f));
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        // 字(1 を超える色は、1 以下ずつ加算で重ねて描く)
        GlyphShape shape;
        shape.layout = label;
        DrawTextLight(shape, x + pad, y + pad * 0.3f, D2D1::ColorF(title * fade, title * fade, title * fade, 1), true);
        if(dm.width > 0) {
            shape.layout = detail;
            float v = 0.75f * white * fade;
            DrawTextLight(shape, x + pad + lm.width + gap, y + pad * 0.3f + (lm.height - dm.height) * 0.72f,
                          D2D1::ColorF(v, v, v, 1), true);
        }
        dc_->EndDraw();
        dc_->SetTarget(nullptr);
    }
    SafeRelease(detail);
    SafeRelease(label);
    SafeRelease(small);
    SafeRelease(big);
}

void Renderer::Resize(int width, int height) {
    width = std::max(1, width);
    height = std::max(1, height);
    if(!swapChain_ || (width == width_ && height == height_)) return;
    width_ = width;
    height_ = height;
    ReleaseSizeDependent();
    if(d3d_) d3d_->ClearState();
    swapChain_->ResizeBuffers(0, (UINT)width_, (UINT)height_, DXGI_FORMAT_UNKNOWN,
                              DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    CreateSizeDependent();
}

// ---------------------------------------------------------------------------
// フォント
// ---------------------------------------------------------------------------

// 行の高さ(アセント + ディセント)が height px になる em の大きさ。
// GDI の CreateFontW(正の高さ) と同じ大きさにそろえるため
float Renderer::EmSizeForHeight(IDWriteFactory* dwrite, const wchar_t* family, float height) {
    IDWriteFontCollection* collection = nullptr;
    float em = height * 0.8f;   // フォントが見つからないときのおおよその値
    if(SUCCEEDED(dwrite->GetSystemFontCollection(&collection))) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        IDWriteFontFamily* fam = nullptr;
        IDWriteFont* font = nullptr;
        if(SUCCEEDED(collection->FindFamilyName(family, &index, &exists)) && exists &&
           SUCCEEDED(collection->GetFontFamily(index, &fam)) &&
           SUCCEEDED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, &font))) {
            DWRITE_FONT_METRICS m{};
            font->GetMetrics(&m);
            if(m.ascent + m.descent > 0) em = height * m.designUnitsPerEm / (m.ascent + m.descent);
        }
        SafeRelease(font);
        SafeRelease(fam);
        collection->Release();
    }
    return em;
}

// そのフォント(ふつうの太さ・立体)の寸法(下線の位置と太さなど)。見つからなければ false
bool Renderer::FontMetricsOf(IDWriteFactory* dwrite, const wchar_t* family, DWRITE_FONT_METRICS& m) {
    IDWriteFontCollection* collection = nullptr;
    bool found = false;
    if(SUCCEEDED(dwrite->GetSystemFontCollection(&collection))) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        IDWriteFontFamily* fam = nullptr;
        IDWriteFont* font = nullptr;
        if(SUCCEEDED(collection->FindFamilyName(family, &index, &exists)) && exists &&
           SUCCEEDED(collection->GetFontFamily(index, &fam)) &&
           SUCCEEDED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, &font))) {
            font->GetMetrics(&m);
            found = true;
        }
        SafeRelease(font);
        SafeRelease(fam);
        collection->Release();
    }
    return found;
}

// そのフォント(ファミリー名。どの言語の名前でもよい)が入っているか
static bool FontFamilyExists(IDWriteFactory* dwrite, const std::wstring& family) {
    if(family.empty()) return false;
    IDWriteFontCollection* collection = nullptr;
    if(FAILED(dwrite->GetSystemFontCollection(&collection))) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    bool found = SUCCEEDED(collection->FindFamilyName(family.c_str(), &index, &exists)) && exists;
    collection->Release();
    return found;
}

CellMetrics Renderer::MeasureCell(const std::wstring& narrowFont, const std::wstring& wideFont,
                                  int fontHeight, int lineGap) {
    CellMetrics cell;   // 測れなければ既定のまま
    IDWriteFactory* dwrite = nullptr;
    if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(&dwrite)))) return cell;
    if(FontFamilyExists(dwrite, narrowFont)) cell.narrowFont = narrowFont;
    if(FontFamilyExists(dwrite, wideFont)) cell.wideFont = wideFont;
    cell.fontHeight = std::max(1, fontHeight);
    cell.height = cell.fontHeight + std::max(0, lineGap);

    // セルの幅: 半角フォントの「M」の送り幅(等幅フォントならどの字も同じ)を、整数に丸める
    IDWriteTextFormat* format = nullptr;
    IDWriteTextLayout* layout = nullptr;
    if(SUCCEEDED(dwrite->CreateTextFormat(cell.narrowFont.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            EmSizeForHeight(dwrite, cell.narrowFont.c_str(), (float)cell.fontHeight), L"ja-jp", &format)) &&
       SUCCEEDED(dwrite->CreateTextLayout(L"M", 1, format, 1000.0f, 1000.0f, &layout))) {
        DWRITE_TEXT_METRICS m{};
        if(SUCCEEDED(layout->GetMetrics(&m)))
            cell.width = std::max(1, (int)std::lround(m.widthIncludingTrailingWhitespace));
    }
    SafeRelease(layout);
    SafeRelease(format);
    dwrite->Release();
    cell.wideFontHeight = cell.width * 2;   // 全角は2セル幅に収まる高さで描く
    return cell;
}

void Renderer::ListFonts(std::vector<std::wstring>& mono, std::vector<std::wstring>& japanese) {
    mono.clear();
    japanese.clear();
    IDWriteFactory* dwrite = nullptr;
    IDWriteFontCollection* collection = nullptr;
    if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(&dwrite)))) return;
    if(SUCCEEDED(dwrite->GetSystemFontCollection(&collection))) {
        UINT32 count = collection->GetFontFamilyCount();
        for(UINT32 i = 0; i < count; ++i) {
            IDWriteFontFamily* family = nullptr;
            IDWriteLocalizedStrings* names = nullptr;
            IDWriteFont* font = nullptr;
            IDWriteFont1* font1 = nullptr;
            if(SUCCEEDED(collection->GetFontFamily(i, &family)) && SUCCEEDED(family->GetFamilyNames(&names)) &&
               SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                      DWRITE_FONT_STYLE_NORMAL, &font))) {
                UINT32 index = 0;
                BOOL exists = FALSE;
                if(FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || !exists) index = 0;
                UINT32 length = 0;
                std::wstring name;
                if(SUCCEEDED(names->GetStringLength(index, &length))) {
                    name.resize(length + 1);
                    if(SUCCEEDED(names->GetString(index, name.data(), length + 1))) name.resize(length);
                    else name.clear();
                }
                if(!name.empty() && name[0] != L'@' && font->GetSimulations() == DWRITE_FONT_SIMULATIONS_NONE) {
                    if(SUCCEEDED(font->QueryInterface(__uuidof(IDWriteFont1), reinterpret_cast<void**>(&font1))) &&
                       font1->IsMonospacedFont())
                        mono.push_back(name);
                    BOOL hasKana = FALSE, hasKanji = FALSE;
                    font->HasCharacter(0x3042, &hasKana);    // あ
                    font->HasCharacter(0x6F22, &hasKanji);   // 漢
                    if(hasKana && hasKanji) japanese.push_back(name);
                }
            }
            SafeRelease(font1);
            SafeRelease(font);
            SafeRelease(names);
            SafeRelease(family);
        }
        collection->Release();
    }
    dwrite->Release();
    std::sort(mono.begin(), mono.end());
    std::sort(japanese.begin(), japanese.end());
}

// 全角は2セル幅に収まるフォントで描く。絵文字はカラーの絵文字のフォント、記号は記号のフォント(白黒)
Renderer::FontKind Renderer::KindOf(char32_t ch, int cells) {
    if(cells != 2) return Narrow;
    if(IsColorEmoji(ch)) return Emoji;
    if(ch >= 0x1F000 || (ch >= 0x2190 && ch < 0x2C00)) return Symbol;
    return Wide;
}

// 1文字ぶんのレイアウトと、インクの範囲の中心。文字とフォントの種類ごとに1回だけ作る
const Renderer::GlyphShape& Renderer::Shape(char32_t ch, int cells, int style) {
    FontKind kind = KindOf(ch, cells);
    if(kind == Emoji) style = 0;   // カラーの絵文字は書体を変えない
    uint64_t key = (uint64_t)ch | ((uint64_t)kind << 32) | ((uint64_t)cells << 40) | ((uint64_t)style << 48);
    auto it = shapes_.find(key);
    if(it != shapes_.end()) return it->second;

    GlyphShape shape;
    float boxW = (float)(cells * cell_.width), boxH = (float)cell_.height;
    shape.inkCX = boxW * 0.5f;
    shape.inkCY = boxH * 0.5f;
    wchar_t text[2];
    int length = IsDefaultIgnorable(ch) ? 0 : ToUtf16(ch, text);   // 見た目の無い文字は何も描かない
    if(SUCCEEDED(dwrite_->CreateTextLayout(text, length, formats_[style][kind], boxW, boxH, &shape.layout))) {
        DWRITE_LINE_METRICS line{};
        UINT32 lines = 0;
        shape.layout->GetLineMetrics(&line, 1, &lines);
        shape.originY = baseline_ - line.baseline;

        // インクの範囲: レイアウトの枠(boxW × boxH)からのはみ出しで表される
        DWRITE_OVERHANG_METRICS over{};
        if(SUCCEEDED(shape.layout->GetOverhangMetrics(&over))) {
            float left = -over.left, right = boxW + over.right;
            float top = -over.top, bottom = boxH + over.bottom;
            if(right > left && bottom > top) {
                shape.inkCX = (left + right) * 0.5f;
                shape.inkCY = shape.originY + (top + bottom) * 0.5f;
                // 横がセルの幅を少し(1px)より多くはみ出すなら、セルに収まるまで縮める
                float inkW = right - left;
                // 太い字・斜体は、はみ出してよい(縮めると、ふつうの字より小さく見える)
                if(inkW > boxW + 1.0f && style == 0) shape.fit = boxW / inkW;
            }
        }
    }
    return shapes_.emplace(key, shape).first->second;
}

void Renderer::InkCenter(char32_t ch, int cells, float& cx, float& cy) {
    const GlyphShape& shape = Shape(ch, cells);
    cx = shape.inkCX;
    cy = shape.inkCY;
}

// 絵文字の絵(BGRA、乗算済みアルファ)から、主な色を最大 max 個選ぶ。
// 色相を12に分けて「鮮やかさ × 明るさ」で重みを足し、重い順に取る(全体の 8% に満たない色は取らない)。
// 白っぽい・灰色の部分が多ければ白も入れる。火花として光るよう、いちばん強い成分が 255 になるまで明るくする
static int DominantColors(const BYTE* pixels, UINT32 pitch, int width, int height, Color* out,
                          float* shares, int max) {
    const int kBins = 12;
    double weight[kBins] = {}, sumR[kBins] = {}, sumG[kBins] = {}, sumB[kBins] = {};
    double neutral = 0, total = 0;
    for(int y = 0; y < height; ++y) {
        const BYTE* row = pixels + (size_t)y * pitch;
        for(int x = 0; x < width; ++x) {
            const BYTE* p = row + x * 4;
            int a = p[3];
            if(a < 128) continue;
            float b = p[0] * 255.0f / a / 255.0f, g = p[1] * 255.0f / a / 255.0f, r = p[2] * 255.0f / a / 255.0f;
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

Renderer::EmojiSprite* Renderer::Sprite(char32_t ch, int cells) {
    if(!dc_ || KindOf(ch, cells) != Emoji) return nullptr;
    uint64_t key = (uint64_t)ch | ((uint64_t)cells << 32);
    auto it = sprites_.find(key);
    if(it != sprites_.end()) return it->second.bitmap ? &it->second : nullptr;

    EmojiSprite& sprite = sprites_[key];   // 作れなかったときも覚えておく(毎回作り直さない)
    const GlyphShape& shape = Shape(ch, cells);
    if(!shape.layout) return nullptr;
    const float k = kEmojiSupersample;
    sprite.margin = std::ceil(cell_.height * 0.5f);
    UINT32 w = (UINT32)std::ceil((cells * cell_.width + 2 * sprite.margin) * k);
    UINT32 h = (UINT32)std::ceil((cell_.height + 2 * sprite.margin) * k);
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if(FAILED(dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, props, &sprite.bitmap))) {
        sprite.bitmap = nullptr;
        return nullptr;
    }
    // 絵文字を描く(描画先を一時的に、この絵に替える)
    ID2D1Image* previous = nullptr;
    dc_->GetTarget(&previous);
    dc_->SetTarget(sprite.bitmap);
    dc_->BeginDraw();
    dc_->SetTextRenderingParams(defaultTextParams_);   // この絵はガンマのかかった値(8 ビット)
    dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc_->SetTransform(D2D1::Matrix3x2F::Scale(k, k));
    brush_->SetColor(ToColor(kDefaultFg));   // 絵文字は自分の色で描かれる(この絵はガンマのかかった値で持つ)
    brush_->SetOpacity(1.0f);
    dc_->DrawTextLayout(D2D1::Point2F(sprite.margin, sprite.margin + shape.originY), shape.layout, brush_,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->EndDraw();
    dc_->SetTarget(previous);
    SafeRelease(previous);

    // 主な色を読む(CPU で読める写しを作って調べる。絵文字ごとに1回だけ)
    D2D1_BITMAP_PROPERTIES1 readProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ID2D1Bitmap1* readable = nullptr;
    if(SUCCEEDED(dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, readProps, &readable))) {
        D2D1_MAPPED_RECT mapped{};
        if(SUCCEEDED(readable->CopyFromBitmap(nullptr, sprite.bitmap, nullptr)) &&
           SUCCEEDED(readable->Map(D2D1_MAP_OPTIONS_READ, &mapped))) {
            sprite.colorCount = DominantColors(mapped.bits, mapped.pitch, (int)w, (int)h, sprite.colors,
                                               sprite.shares, 4);
            // 光の量(リニア)で描くときの絵: 不透明度で割り戻した色を光の量に直し、また掛ける(FP16)
            std::vector<uint16_t> pixels((size_t)w * h * 4);
            for(UINT32 y = 0; y < h; ++y) {
                const uint8_t* row = mapped.bits + (size_t)y * mapped.pitch;
                for(UINT32 x = 0; x < w; ++x) {
                    const uint8_t* p = row + x * 4;   // B, G, R, A(不透明度を掛けた値)
                    float a = p[3] / 255.0f;
                    uint16_t* out = &pixels[((size_t)y * w + x) * 4];
                    out[3] = FloatToHalf(a);
                    for(int c = 0; c < 3; ++c) {
                        float v = a > 0.0f ? SrgbToLinear(p[2 - c] / 255.0f / a) * a : 0.0f;
                        out[c] = FloatToHalf(v);   // R, G, B の順
                    }
                }
            }
            D2D1_BITMAP_PROPERTIES1 linearProps = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            if(FAILED(dc_->CreateBitmap(D2D1::SizeU(w, h), pixels.data(), w * 8, linearProps,
                                        &sprite.linearBitmap)))
                sprite.linearBitmap = nullptr;
            readable->Unmap();
        }
        readable->Release();
    }
    return &sprite;
}

int Renderer::Palette(char32_t ch, Color* colors, int max) {
    if(!IsColorEmoji(ch)) return 0;
    EmojiSprite* sprite = Sprite(ch, 2);
    if(!sprite) return 0;
    // 主な色を、絵文字の中での割合に応じた数の枠に並べる(どの色も少なくとも1枠)。
    // 受け取る側は枠から無作為に選ぶので、多い色ほど多くの火花になる(🍓 なら赤が多く、緑が少し)
    int n = std::min(max, sprite->colorCount);
    if(n <= 0) return 0;
    float total = 0;
    for(int i = 0; i < n; ++i) total += sprite->shares[i];
    int filled = 0;
    for(int i = 0; i < n && filled < max; ++i) {
        int slots = std::max(1, (int)std::lround(sprite->shares[i] / std::max(total, 1e-6f) * max));
        if(i == n - 1) slots = std::max(1, max - filled);   // 余りは最後の色へ
        for(int k = 0; k < slots && filled < max; ++k) colors[filled++] = sprite->colors[i];
    }
    return filled;
}

// ---------------------------------------------------------------------------
// 合字(リガチャ)
//
// 文字の並びを DirectWrite のレイアウトで並べ、描く代わりに、並べた結果の字形(glyph run)を受け取る。
// フォントの前後の文字による形の置き換え(calt・liga)は、レイアウトが既定でかける。
// 文字ごとに、その文字だけのときの字形(cmap)と違えば、その字形の番号を形として返す。
// 半角フォントの顔で並べた字形だけを使う(フォントに無い文字を別のフォントで代わりに描いた所は、合字にしない)
// ---------------------------------------------------------------------------
namespace {
// レイアウトが並べた字形を受け取る(描かない)
struct GlyphRunSink : IDWriteTextRenderer {
    // 受け取った字形の使い道: 顔を1つ覚える(primary が null のとき)か、文字ごとの形を決める
    IDWriteFontFace* primary = nullptr;
    IDWriteFontFace* firstFace = nullptr;      // 最初に受け取った顔(AddRef 済み)
    const char32_t* text = nullptr;
    const int* charOf = nullptr;               // UTF-16 の位置 → 文字の番号
    uint16_t* forms = nullptr;

    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if(id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IDWriteTextRenderer)) {
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override { *disabled = TRUE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override { *m = {1, 0, 0, 1, 0, 0}; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* ppd) override { *ppd = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION* desc, IUnknown*) override {
        if(!firstFace && run->fontFace) {
            firstFace = run->fontFace;
            firstFace->AddRef();
        }
        if(!forms || run->fontFace != primary || !desc->clusterMap) return S_OK;
        const UINT32 base = desc->textPosition, length = desc->stringLength;
        for(UINT32 i = 0; i < length; ++i) {
            const int ch = charOf[base + i];
            if(base + i > 0 && charOf[base + i - 1] == ch) continue;   // サロゲートの後半
            const UINT16 cluster = desc->clusterMap[i];
            // この文字がまとまり(cluster)の先頭か。まとまりの字形の数
            const bool head = i == 0 || desc->clusterMap[i - 1] != cluster;
            UINT32 next = i + 1;
            while(next < length && desc->clusterMap[next] == cluster) ++next;
            const UINT32 glyphEnd = next < length ? desc->clusterMap[next] : run->glyphCount;
            if(glyphEnd != (UINT32)cluster + 1u) continue;   // 1文字が2つ以上の字形になった: 置き換えない
            if(!head) { forms[ch] = kHiddenForm; continue; } // 前の文字とまとめて1つの字形になった: 何も描かない
            UINT32 cp = text[ch];
            UINT16 alone = 0;
            run->fontFace->GetGlyphIndices(&cp, 1, &alone);
            const UINT16 glyph = run->glyphIndices[cluster];
            if(glyph != alone && glyph != kHiddenForm) forms[ch] = glyph;
        }
        return S_OK;
    }
    static constexpr uint16_t kHiddenForm = 0xFFFF;
};
}   // namespace

int Renderer::StyleOfBits(int bits) const {
    return ((bits & 1) && boldStyle == BoldStyle::Heavy ? kStyleHeavy : 0) | ((bits & 2) ? kStyleItalic : 0);
}

int Renderer::StyleOf(const GlyphDraw& d) const {
    if(d.cells == 2 && IsColorEmoji(d.ch)) return 0;
    return StyleOfBits((d.bold ? 1 : 0) | (d.italic ? 2 : 0));
}

// 書体ごとに、半角フォントで「M」を並べて、使われる顔を覚える(合字はこの顔で並べたものだけを使う)
void Renderer::CapturePrimaryFaces() {
    for(int s = 0; s < kStyleCount; ++s) {
        SafeRelease(primaryFaces_[s]);
        IDWriteTextLayout* layout = nullptr;
        if(!formats_[s][Narrow] ||
           FAILED(dwrite_->CreateTextLayout(L"M", 1, formats_[s][Narrow], 1000.0f, 1000.0f, &layout))) continue;
        GlyphRunSink sink;
        layout->Draw(nullptr, &sink, 0, 0);
        primaryFaces_[s] = sink.firstFace;   // AddRef 済み
        layout->Release();
    }
}

void Renderer::ShapeRun(const char32_t* text, int n, int style, uint16_t* forms) {
    for(int i = 0; i < n; ++i) forms[i] = 0;
    const int s = StyleOfBits(style);
    if(n <= 0 || !dwrite_ || !primaryFaces_[s] || !formats_[s][Narrow]) return;
    std::wstring w;
    std::vector<int> charOf;
    w.reserve(n);
    charOf.reserve(n);
    for(int i = 0; i < n; ++i) {
        wchar_t units[2];
        int length = ToUtf16(text[i], units);
        for(int k = 0; k < length; ++k) {
            w.push_back(units[k]);
            charOf.push_back(i);
        }
    }
    IDWriteTextLayout* layout = nullptr;
    if(FAILED(dwrite_->CreateTextLayout(w.data(), (UINT32)w.size(), formats_[s][Narrow], 100000.0f,
                                        (float)cell_.height * 4, &layout))) return;
    GlyphRunSink sink;
    sink.primary = primaryFaces_[s];
    sink.text = text;
    sink.charOf = charOf.data();
    sink.forms = forms;
    layout->Draw(nullptr, &sink, 0, 0);
    SafeRelease(sink.firstFace);
    layout->Release();
}

// 合字の形(字形の番号)を描くための形。原点はセルの左上で、送り幅をセルの真ん中に置く
// (1文字のレイアウトと同じ。レイアウトは真ん中寄せ)。インクの範囲はフォントの字形の値から
const Renderer::GlyphShape& Renderer::FormShape(UINT16 glyph, int style) {
    uint32_t key = glyph | ((uint32_t)style << 16);
    auto it = formShapes_.find(key);
    if(it != formShapes_.end()) return it->second;
    GlyphShape shape;
    shape.inkCX = cell_.width * 0.5f;
    shape.inkCY = cell_.height * 0.5f;
    IDWriteFontFace* face = primaryFaces_[style];
    if(face && glyph != GlyphRunSink::kHiddenForm && formats_[style][Narrow]) {
        shape.face = face;
        shape.glyph = glyph;
        shape.emSize = formats_[style][Narrow]->GetFontSize();
        DWRITE_FONT_METRICS fm{};
        DWRITE_GLYPH_METRICS gm{};
        face->GetMetrics(&fm);
        if(fm.designUnitsPerEm > 0 && SUCCEEDED(face->GetDesignGlyphMetrics(&glyph, 1, &gm, FALSE))) {
            const float unit = shape.emSize / fm.designUnitsPerEm;
            const float advance = gm.advanceWidth * unit;
            const float box = cell_.width * std::max(1.0f, std::round(advance / cell_.width));
            shape.originX = (box - advance) * 0.5f;
            shape.originY = baseline_;
            const float left = gm.leftSideBearing * unit, right = ((float)gm.advanceWidth - gm.rightSideBearing) * unit;
            const float top = ((float)gm.topSideBearing - gm.verticalOriginY) * unit;
            const float bottom = ((float)gm.advanceHeight - gm.bottomSideBearing - gm.verticalOriginY) * unit;
            if(right > left && bottom > top) {
                shape.inkCX = shape.originX + (left + right) * 0.5f;
                shape.inkCY = baseline_ + (top + bottom) * 0.5f;
            }
        }
    }
    return formShapes_.emplace(key, shape).first->second;
}

const Renderer::GlyphShape& Renderer::ShapeOf(const GlyphDraw& d, int style) {
    if(d.form != 0 && d.cells == 1) return FormShape(d.form, style);
    return Shape(d.ch, d.cells, style);
}

D2D1::Matrix3x2F Renderer::ZoomOf(const GlyphDraw& d, const GlyphShape& shape) const {
    D2D1::Matrix3x2F m = D2D1::Matrix3x2F::Identity();
    const D2D1_POINT_2F ink = D2D1::Point2F(d.x + shape.inkCX, d.y + shape.inkCY);
    if(shape.fit != 1.0f) m = D2D1::Matrix3x2F::Scale(shape.fit, shape.fit, ink);
    if(d.look.scale != 1.0f) {
        // 合字の形の変化では、合字の全体の真ん中を支点にする(セルごとの支点だと、つながった形がばらける)
        D2D1_POINT_2F pivot = d.pivot ? D2D1::Point2F(d.x + d.pivotX, d.y + d.pivotY) : ink;
        m = m * D2D1::Matrix3x2F::Scale(d.look.scale, d.look.scale, pivot);
    }
    return m;
}

void Renderer::DrawShape(const GlyphShape& shape, float x, float y) {
    if(shape.layout) {
        dc_->DrawTextLayout(D2D1::Point2F(x, y + shape.originY), shape.layout, brush_,
                            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    } else if(shape.face) {
        DWRITE_GLYPH_RUN run{};
        run.fontFace = shape.face;
        run.fontEmSize = shape.emSize;
        run.glyphCount = 1;
        run.glyphIndices = &shape.glyph;
        dc_->DrawGlyphRun(D2D1::Point2F(x + shape.originX, y + shape.originY), &run, brush_);
    }
}

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void Renderer::Draw(const TerminalScreen& screen, const VisualTerminal& visual,
                    const Selection& selection) {
    // 前のフレームで GPU のデバイスを失っていたら、描画を全部作り直す
    if(deviceLost_) {
        deviceLost_ = false;
        HWND hwnd = hwnd_;
        CellMetrics cell = cell_;
        Release();
        hdrDirty_ = true;
        Init(hwnd, cell);
        ++deviceRecoveries;
    }
    if(!swapChain_) return;
    // 画面の構成が変わった(HDR の入り切り、画面の付け外しなど)か、hdr.* の値が変わったら、HDR で出すかを決め直す
    if(hdrDirty_ || !hdrFactory_ || !hdrFactory_->IsCurrent()) RefreshHdr();
    if(!sceneBitmap_) return;
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);

    // 描く文字を並べ、初めて出たカラーの絵文字の絵を作っておく(絵は描き始める前に作る)
    visual.CollectGlyphs(list_);
    for(const GlyphDraw& d : list_)
        if(d.cells == 2 && IsColorEmoji(d.ch)) Sprite(d.ch, d.cells);

    DrawScene(screen, visual, selection);
    DrawDark();
    DrawMinimapGlow();
    DrawSelectionHandle(screen, selection);

    LARGE_INTEGER beforeEnd;
    QueryPerformanceCounter(&beforeEnd);
    PostProcess();
    DrawHdrBadge();
    if(frameGraph_) DrawFrameGraph(start);
    if(!captureBase_.empty()) CaptureFrame();
    if(!framePath_.empty()) {   // 書き出しの 1 フレーム
        ID3D11Texture2D* back = nullptr;
        frameSaved_ = SUCCEEDED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))) &&
                      SaveFramePng(device_, d3d_, back, hdr_, hdrWhite_, framePath_);
        SafeRelease(back);
        framePath_.clear();
    }
    // 調査用: 環境変数 AHRT_TEST_FRAME_FAULT があると、300 フレーム目は画面に出さず(合図を受け取ったまま)、
    // 600 フレーム目は「デバイスを失った」とみなす。止まらずに描き続けられるかを確かめる
    static const bool faultTest = std::getenv("AHRT_TEST_FRAME_FAULT") != nullptr;
    static int faultFrame = 0;
    if(faultTest && !exportMode) {
        ++faultFrame;
        if(faultFrame == 300) return;
        if(faultFrame == 600) { lastLostReason = DXGI_ERROR_DEVICE_RESET; deviceLost_ = true; }
    }
    HRESULT presented = swapChain_->Present(exportMode ? 0 : 1, 0);
    if(presented == DXGI_ERROR_DEVICE_REMOVED || presented == DXGI_ERROR_DEVICE_RESET) {
        HRESULT reason = device_ ? device_->GetDeviceRemovedReason() : presented;
        lastLostReason = FAILED(reason) ? reason : presented;
        deviceLost_ = true;   // 次のフレームで作り直す
    }

    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    lastDrawMs = (end.QuadPart - start.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastEndDrawMs = (end.QuadPart - beforeEnd.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastGlyphs = (int)list_.size();
}

// 下線: 行ごとに、同じ形・同じ色のセルの続きをまとめて引く(空白のセルにも)。文字の上に重ねる。
// 点線・破線・波線の模様は画面の x にそろえるので、続きが途中で切れても模様はずれない。
// 下線はセルに付いたもので、文字の動き(スクロールの滑りなど)には付いていかない
void Renderer::DrawUnderlines(const TerminalScreen& screen) {
    const float t = underlineThickness_, cw = (float)cell_.width;
    brush_->SetOpacity(1.0f);
    for(int y = 0; y < screen.Rows(); ++y) {
        const float top = y * cell_.height + underlineTop_;
        for(int x = 0; x < screen.Columns(); ) {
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
                brush_->SetColor(Col(color));
                if(kind == kUnderlineDouble) {
                    // 2本目は 1本目の下に、太さ1つぶん空けて。セルからはみ出すなら上へずらす
                    float lower = std::min(top + 2 * t, (y + 1) * cell_.height - t);
                    dc_->FillRectangle(D2D1::RectF(x0, lower - 2 * t, x1, lower - t), brush_);
                    dc_->FillRectangle(D2D1::RectF(x0, lower, x1, lower + t), brush_);
                } else if(kind == kUnderlineDotted || kind == kUnderlineDashed) {
                    const float on = kind == kUnderlineDotted ? t : std::max(2.0f, cw * 0.5f);
                    const float period = kind == kUnderlineDotted ? 2 * t : cw;
                    for(float a = std::floor(x0 / period) * period; a < x1; a += period) {
                        float l = std::max(a, x0), r = std::min(a + on, x1);
                        if(r > l) dc_->FillRectangle(D2D1::RectF(l, top, r, top + t), brush_);
                    }
                } else if(kind == kUnderlineCurly && factory_) {
                    // 波線: 1セルで1つの波。振れ幅は太さに合わせ、セルの下へはみ出さないよう真ん中を上げる
                    const float amp = std::max(1.0f, t);
                    const float mid = std::min(top + t * 0.5f + amp * 0.5f, (y + 1) * cell_.height - amp - t * 0.5f);
                    ID2D1PathGeometry* path = nullptr;
                    ID2D1GeometrySink* sink = nullptr;
                    if(SUCCEEDED(factory_->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
                        const float step = 1.0f;
                        auto at = [&](float px) {
                            return D2D1::Point2F(px, mid + amp * std::sin(px / cw * 6.2831853f));
                        };
                        sink->BeginFigure(at(x0), D2D1_FIGURE_BEGIN_HOLLOW);
                        for(float px = x0 + step; px < x1; px += step) sink->AddLine(at(px));
                        sink->AddLine(at(x1));
                        sink->EndFigure(D2D1_FIGURE_END_OPEN);
                        sink->Close();
                        dc_->DrawGeometry(path, brush_, t);
                    }
                    SafeRelease(sink);
                    SafeRelease(path);
                } else {
                    dc_->FillRectangle(D2D1::RectF(x0, top, x1, top + t), brush_);
                }
            }
            x = end;
        }
    }
}

// 文字を color で描く(いまの変換と不透明度のまま)。1 を超える色は、1 以下で描いてから残りを 1 以下ずつ加算で重ねる
// (Direct2D の文字は、1 を超える色で描くと縁の半透明の画素が壊れ、背景より暗い縁取りになる)。
// additiveFirst なら最初の1回も加算で描く(層の絵は、重なった文字の光や暗さを足し合わせる)
void Renderer::DrawTextLight(const GlyphShape& shape, float x, float y, D2D1_COLOR_F color, bool additiveFirst) {
    D2D1_COLOR_F rest = color;
    for(bool first = true; ; first = false) {
        D2D1_COLOR_F part{std::min(rest.r, 1.0f), std::min(rest.g, 1.0f), std::min(rest.b, 1.0f), 1};
        brush_->SetColor(part);
        if(!first || additiveFirst) dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        DrawShape(shape, x, y);
        rest = {rest.r - part.r, rest.g - part.g, rest.b - part.b, 1};
        if(std::max({rest.r, rest.g, rest.b}) <= 1e-4f) break;
    }
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

// ミニマップ: スクロールバッファと画面の全部の行を、1 セル = 横 minimap.columnPx px の色の点にして、右端に縦に並べる。
// 色のついた文字(プロンプト、エラー、差分など)は明るく、ふつうの色の文字は暗く沈めて、色で場所が分かるようにする。
// 背景色のあるセルは背景色、空白は下地のまま。行が多くて 1 px に何行も入るときは、その中から何行か選んで、
// いちばん目立つ点(色のついた文字を優先)を残す(エラーの赤い行を落とさないように)。
// 見ている範囲を明るい枠で囲む。描く色は scene と同じ表し方(Col)で FP16 の絵にして、1 枚の絵として描く
// ミニマップの出入りの進みを、前のフレームからの時間だけ動かす。止まっていた(出切っていた/消え切っていた)ところから
// 動き始めるフレームは、止まっていた間の時間を数えない
void Renderer::StepMinimapFade(bool want) {
    LARGE_INTEGER now;
    Now(now);
    float dt = (float)((now.QuadPart - minimapLast_.QuadPart) / (double)frequency_.QuadPart);
    minimapLast_ = now;
    // 帯は、ミニマップが出切った後も落ち着くまで動かす(ここも 0 にすると目標に届かず、いつまでも描き続ける)。
    // 止まっていたところからドラッグで動き出すときに飛ばないよう、1 フレームぶんで抑える
    const float bandDt = minimapFade_ <= 0.0f ? 0.0f : std::clamp(dt, 0.0f, 1.0f / 30.0f);
    if(minimapFade_ <= 0.0f || minimapFade_ >= 1.0f) dt = 0.0f;
    dt = std::min(dt, 0.1f);
    // 光の帯: 出始めの瞬間は明るく(点灯)、そこから、ふだん(ドラッグ中は明るめ)の明るさへ 0.35 秒ほどで追いかける
    if(want && minimapFade_ <= 0.0f) minimapBandLevel_ = tune.minimapBandFlash;
    minimapDt_ = bandDt;
    minimapWant_ = want;
    if(want) minimapFade_ = tune.minimapInSec <= 0.0f ? 1.0f : std::min(1.0f, minimapFade_ + dt / tune.minimapInSec);
    else minimapFade_ = tune.minimapOutSec <= 0.0f ? 0.0f : std::max(0.0f, minimapFade_ - dt / tune.minimapOutSec);
    // 止まっていたところから動き始めるときは、次のフレームから時間を数えられるよう、ほんの少し進めておく
    if(want && minimapFade_ <= 0.0f) minimapFade_ = 1e-4f;
    if(!want && minimapFade_ >= 1.0f) minimapFade_ = 1.0f - 1e-4f;
}

// active: さかのぼって見ている(クリック・ドラッグを受ける)。false なら消えていくところ
void Renderer::DrawMinimap(const TerminalScreen& screen, const Selection& selection, bool active) {
    const int cols = screen.Columns();
    const int allLines = screen.HistorySize() + screen.Rows();
    if(cols <= 0 || allLines <= 0 || !minimap) return;
    const float s = cell_.Scale();
    // 見せる範囲。消えていく間は、いまの画面に戻った位置へ飛ばさない(残りの行が減ったときだけ合わせ直す)
    const int viewTop = screen.HistorySize() - screen.ViewOffset();
    if(active || minimap->count <= 0 || minimap->first + minimap->count > allLines)
        minimap->Update(screen.TopLine() - viewTop, allLines, viewTop, screen.Rows(), (int)tune.minimapLines, minimapDragging_);
    const int from = minimap->first, total = minimap->count;
    // 1 桁の幅は 1 px より細くてもよい(0.25 なら 4 桁で 1 点)。点の列ごとに受け持つ桁の範囲を決める
    const int w = std::max(1, (int)std::lround(cols * tune.minimapColumnPx * s));
    const float margin = std::round(6.0f * s);
    const int maxH = std::max(1, (int)(height_ - margin * 2));
    const int linePx = std::max(1, std::min((int)std::lround(tune.minimapLinePx * s), maxH / total));
    const int h = total * linePx <= maxH ? total * linePx : maxH;   // 行が多ければ、窓の高さに縮める
    if(w <= 0 || h <= 0 || w > width_ / 2) return;

    // 色(scene と同じ表し方の FP16)。同じ色は何度も出るので覚えておく
    std::unordered_map<uint32_t, std::array<uint16_t, 4>> colors;
    auto half = [&](Color c, float mixWithBg) -> const std::array<uint16_t, 4>& {
        uint32_t key = (uint32_t)c ^ ((uint32_t)(mixWithBg * 255) << 24);
        auto it = colors.find(key);
        if(it != colors.end()) return it->second;
        D2D1_COLOR_F f = Col(c), b = Col(kDefaultBg);
        std::array<uint16_t, 4> v{FloatToHalf(b.r + (f.r - b.r) * mixWithBg), FloatToHalf(b.g + (f.g - b.g) * mixWithBg),
                                  FloatToHalf(b.b + (f.b - b.b) * mixWithBg), FloatToHalf(1.0f)};
        return colors.emplace(key, v).first->second;
    };
    // セルの点の色と、目立ち具合(空白は -1)。色のついた文字 > 背景色 > ふつうの色の文字。
    // 「色のついた」は鮮やかさで決める(ConPTY は既定の色の文字も白や灰色として送ってくるので、既定の色かでは分からない)
    auto vivid = [](Color c) {
        int hi = std::max({(int)RedOf(c), (int)GreenOf(c), (int)BlueOf(c)});
        int lo = std::min({(int)RedOf(c), (int)GreenOf(c), (int)BlueOf(c)});
        return hi - lo >= 48;
    };
    // ふつうの色の文字の濃さを、文字の種類で変える(のっぺりしないように)。
    // 漢字 > かな > 英字 > 数字 > 記号。字画の多い字ほど濃く見えるのに合わせる
    auto inkMix = [](char32_t ch) -> float {
        if((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF) || (ch >= 0xF900 && ch <= 0xFAFF) ||
           (ch >= 0x20000 && ch <= 0x3FFFF)) return 0.24f;                               // 漢字
        if((ch >= 0x3041 && ch <= 0x30FF) || (ch >= 0xFF66 && ch <= 0xFF9F)) return 0.19f;   // かな
        if((ch >= U'A' && ch <= U'Z') || (ch >= U'a' && ch <= U'z') || (ch >= 0xC0 && ch <= 0x24F) ||
           (ch >= 0xFF21 && ch <= 0xFF5A)) return 0.15f;                                  // 英字(全角も)
        if((ch >= U'0' && ch <= U'9') || (ch >= 0xFF10 && ch <= 0xFF19)) return 0.12f;    // 数字
        return 0.08f;                                                                     // 記号・罫線など
    };
    auto cellColor = [&](const TerminalCell& cell, Color& out, float& mix) -> int {
        bool ink = cell.id != 0 || (cell.ch != U' ' && cell.ch != 0x3000 && cell.ch != 0 && cell.width != 0);
        if(cell.ch == 0x3000) ink = false;   // 全角スペースは空白
        int light = 0;
        if(ink && vivid(cell.fg)) { out = cell.fg; mix = 1.0f; light = 3000; }
        else if(cell.bg != kDefaultBg) { out = cell.bg; mix = 0.8f; light = 2000; }
        else if(ink) { out = cell.fg; mix = inkMix(cell.ch); light = 1000 + (int)(mix * 100); }
        else return -1;
        return light + RedOf(out) * 2 + GreenOf(out) * 3 + BlueOf(out);
    };
    const std::array<uint16_t, 4> clear{0, 0, 0, 0};
    minimapPixels_.assign((size_t)w * h * 4, 0);
    // 光の層へ足す点(色のついた文字だけ。光の強さ minimap.glow)
    const bool glow = tune.minimapGlow > 0.0f;
    std::unordered_map<uint32_t, std::array<uint16_t, 4>> glowColors;
    auto glowHalf = [&](Color c) -> const std::array<uint16_t, 4>& {
        auto it = glowColors.find(c);
        if(it != glowColors.end()) return it->second;
        D2D1_COLOR_F f = Col(c, tune.minimapGlow);
        std::array<uint16_t, 4> v{FloatToHalf(f.r), FloatToHalf(f.g), FloatToHalf(f.b), FloatToHalf(0.0f)};
        return glowColors.emplace(c, v).first->second;
    };
    if(glow) minimapGlowPixels_.assign((size_t)w * h * 4, 0);
    bool anyGlow = false;
    for(int py = 0; py < h; py += (total * linePx <= maxH ? linePx : 1)) {
        // この点の行が受け持つ行の範囲 [a, b)
        int a, b;
        if(total * linePx <= maxH) { a = py / linePx; b = a + 1; }
        else { a = (int)((long long)py * total / h); b = std::max(a + 1, (int)((long long)(py + 1) * total / h)); }
        const int samples = std::min(b - a, 8);
        int lastCa = -1, best = -1;
        Color color = kDefaultBg;
        float mix = 1.0f;
        for(int px = 0; px < w; ++px) {
            // この点の列が受け持つ桁の範囲 [ca, cb)。1 桁が何 px にもなるときは、同じ桁の点を使い回す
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
                        // 全角の右半分(後続のセル)は、左隣の先頭のセルと同じ点にする(空白にすると点線になる)
                        const TerminalCell& raw = screen.LineCell(from + line, x);
                        const TerminalCell& cell = raw.width == 0 && x > 0 ? screen.LineCell(from + line, x - 1) : raw;
                        Color c;
                        float m = 1.0f;
                        int score = cellColor(cell, c, m);
                        if(score > best) { best = score; color = c; mix = m; }
                    }
                }
            }
            const std::array<uint16_t, 4>& v = best < 0 ? clear : half(color, mix);
            const bool lit = glow && best >= 3000;   // 色のついた文字
            const std::array<uint16_t, 4>* gv = lit ? &glowHalf(color) : nullptr;
            anyGlow |= lit;
            const int rows = total * linePx <= maxH ? linePx : 1;
            for(int dy = 0; dy < rows && py + dy < h; ++dy) {
                // 行の間に隙間を作る(3 px 以上の行は、下の 1 px を空ける)
                if(rows >= 3 && dy == rows - 1) continue;
                size_t at = (((size_t)(py + dy) * w) + px) * 4;
                std::copy(v.begin(), v.end(), &minimapPixels_[at]);
                if(gv) std::copy(gv->begin(), gv->end(), &minimapGlowPixels_[at]);
            }
        }
    }
    if(!minimapBitmap_ || minimapW_ != w || minimapH_ != h) {
        SafeRelease(minimapBitmap_);
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if(FAILED(dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, props, &minimapBitmap_))) {
            minimapBitmap_ = nullptr;
            return;
        }
        minimapW_ = w;
        minimapH_ = h;
    }
    minimapBitmap_->CopyFromMemory(nullptr, minimapPixels_.data(), w * 8);
    minimapGlowAny_ = false;
    if(anyGlow) {
        if(!minimapGlowBitmap_ || minimapGlowBitmap_->GetPixelSize().width != (UINT32)w ||
           minimapGlowBitmap_->GetPixelSize().height != (UINT32)h) {
            SafeRelease(minimapGlowBitmap_);
            D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            if(FAILED(dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, props, &minimapGlowBitmap_)))
                minimapGlowBitmap_ = nullptr;
        }
        if(minimapGlowBitmap_) {
            minimapGlowBitmap_->CopyFromMemory(nullptr, minimapGlowPixels_.data(), w * 8);
            minimapGlowAny_ = true;
        }
    }

    // 出入り: なめらかに(smoothstep)濃くなりながら、右から少し滑ってくる
    const float f = minimapFade_;
    const float ease = f * f * (3.0f - 2.0f * f);
    const float slide = std::round((1.0f - ease) * 18.0f * s);
    const float pad = std::round(4.0f * s);
    // 見せているのが一部だけなら、右の縁に、全体を表す細いバーを付ける
    minimapBar_ = total < allLines;
    const float barW = minimapBar_ ? std::round(5.0f * s) : 0.0f, barSpace = minimapBar_ ? barW + pad : 0.0f;
    const float x0 = width_ - w - margin - barSpace + slide, y0 = margin;
    minimapShown_ = active;
    minimapRect_ = D2D1::RectF(x0 - pad, y0, x0 + w + pad, y0 + h);
    // 下地: 暗い半透明の板
    brush_->SetColor(Col(Rgb(8, 10, 16)));
    brush_->SetOpacity(tune.minimapOpacity * ease);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0 - pad, y0 - pad, x0 + w + pad + barSpace, y0 + h + pad), pad, pad),
                              brush_);
    brush_->SetOpacity(1.0f);
    dc_->DrawBitmap(minimapBitmap_, D2D1::RectF(x0, y0, x0 + w, y0 + h), ease,
                    D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    // 選択した範囲: 青い帯を重ね、左の縁に線を引く(線の光は DrawMinimapGlow)。1 行だけでも見えるよう、高さは 2 px 以上
    minimapSelectionRect_ = {};
    if(selection.active && tune.minimapSelection > 0.0f) {
        int sx, sy, ex, ey;
        selection.Normalized(sx, sy, ex, ey);
        const int base = viewTop - from;   // 見えているいちばん上の行
        const int first = std::max(0, sy + base), last = std::min(total - 1, ey + base);
        if(first <= last) {
            const float perLine = (float)h / total;
            const float a = std::floor(y0 + perLine * first);
            const float b = std::min(y0 + h, std::max(a + 2.0f * s, std::ceil(y0 + perLine * (last + 1))));
            minimapSelectionRect_ = D2D1::RectF(x0 - pad, std::min(a, b - 2.0f * s), x0 + w + pad, b);
            brush_->SetColor(Col(kMinimapSelection));
            brush_->SetOpacity(std::min(1.0f, 0.35f * tune.minimapSelection) * ease);
            dc_->FillRectangle(minimapSelectionRect_, brush_);
            brush_->SetOpacity(ease);
            dc_->FillRectangle(D2D1::RectF(x0 - pad, minimapSelectionRect_.top, x0 - pad + std::round(3.0f * s), b), brush_);
        }
    }
    // 見ている範囲: 薄い下地だけここで描き、光の帯は光の層へ(DrawMinimapGlow。ブルームで柔らかくにじむ)
    const float lineH = (float)h / total;
    const float bandH = std::max(4.0f, lineH * screen.Rows());
    const float top = std::clamp(y0 + lineH * (viewTop - from), y0, std::max(y0, y0 + h - bandH));
    const float bottom = top + bandH;
    brush_->SetColor(Col(Rgb(150, 170, 220), 0.6f));
    brush_->SetOpacity(0.03f * ease);
    dc_->FillRectangle(D2D1::RectF(x0 - pad, top, x0 + w + pad, bottom), brush_);
    brush_->SetOpacity(1.0f);
    if(minimapBar_) {   // 全体のバー: 溝、地図が見せている範囲、選択した範囲、見ている所
        const float left = x0 + w + pad, right = left + barW;
        auto mark = [&](float a, float b, float minH, Color color, float opacity) {   // a, b: 全体の中の行
            const float height = std::min((float)h, std::max(minH, (b - a) * h / allLines));
            const float t = std::clamp(y0 + a * h / allLines, y0, y0 + h - height);
            brush_->SetColor(Col(color));
            brush_->SetOpacity(opacity * ease);
            dc_->FillRectangle(D2D1::RectF(left, t, right, t + height), brush_);
        };
        mark(0, (float)allLines, 0, Rgb(70, 80, 110), 0.35f);
        mark((float)from, (float)(from + total), 4.0f * s, Rgb(150, 170, 220), 0.45f);
        if(selection.active && tune.minimapSelection > 0.0f) {
            int sx, sy, ex, ey;
            selection.Normalized(sx, sy, ex, ey);
            const int first = std::max(0, sy + viewTop), last = std::min(allLines - 1, ey + viewTop);
            if(first <= last) mark((float)first, last + 1.0f, 2.0f * s, kMinimapSelection, std::min(1.0f, tune.minimapSelection));
        }
        mark((float)viewTop, (float)(viewTop + screen.Rows()), 2.0f * s, Rgb(225, 232, 255), 1.0f);
        brush_->SetOpacity(1.0f);
    }
    // 帯の明るさを、ふだん(ドラッグ中は明るめ)へ追いかける
    const float target = MinimapBandTarget();
    minimapBandLevel_ += (target - minimapBandLevel_) * (1.0f - std::exp(-minimapDt_ / 0.35f));
    if(std::fabs(target - minimapBandLevel_) < 0.005f) minimapBandLevel_ = target;
    minimapGlowPending_ = true;
    minimapGlowRect_ = D2D1::RectF(x0, y0, x0 + w, y0 + h);
    minimapBandRect_ = D2D1::RectF(x0 - pad, top, x0 + w + pad, bottom);
    minimapEase_ = ease;
}

// ミニマップの光(色のついた文字の点と、見ている範囲の光の帯)を、太字の光と同じ層へ足す。
// この層は露出を測った後で HDR の絵に足され、ブルームでにじむ(明るくしても、画面全体が暗くならない)
void Renderer::DrawMinimapGlow() {
    if(!minimapGlowPending_) return;
    minimapGlowPending_ = false;
    const float band = minimapBandLevel_ * minimapEase_;
    const bool selected = minimapSelectionRect_.bottom > minimapSelectionRect_.top;
    if(!minimapGlowAny_ && band <= 0.0f && !selected) return;
    if(!EnsureLayer(boldScene_, boldBitmap_, nullptr)) return;
    dc_->SetTarget(boldBitmap_);
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    if(!hasBold_) dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    if(minimapGlowAny_)
        dc_->DrawBitmap(minimapGlowBitmap_, minimapGlowRect_, minimapEase_, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    if(band > 0.0f) {
        // 帯: 上下の縁を明るい線に、中は薄く光らせる。縁がブルームでにじんで、柔らかい光の帯に見える
        const float s = cell_.Scale();
        const float edge = std::max(1.0f, std::round(1.0f * s));
        const D2D1_RECT_F& b = minimapBandRect_;
        brush_->SetOpacity(1.0f);
        brush_->SetColor(Col(Rgb(150, 170, 220), band * 0.015f));
        dc_->FillRectangle(b, brush_);
        brush_->SetColor(Col(Rgb(150, 170, 220), band));
        dc_->FillRectangle(D2D1::RectF(b.left, b.top, b.right, b.top + edge), brush_);
        dc_->FillRectangle(D2D1::RectF(b.left, b.bottom - edge, b.right, b.bottom), brush_);
    }
    if(selected) {   // 選択した範囲の左の縁
        const D2D1_RECT_F& r = minimapSelectionRect_;
        brush_->SetOpacity(1.0f);
        brush_->SetColor(Col(kMinimapSelection, tune.minimapSelection * minimapEase_));
        dc_->FillRectangle(D2D1::RectF(r.left, r.top, r.left + std::round(3.0f * cell_.Scale()), r.bottom), brush_);
    }
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    dc_->EndDraw();
    dc_->SetTarget(nullptr);
    hasBold_ = true;
}

// 選択の端: マウスが近づくと細い縦の光が現れ、つかむと伸びて明るくなり、端に付いて動く。離れると消えていく。
// ミニマップの光と同じく、露出を測った後に足す層へ描く(ブルームでにじむ)
void Renderer::DrawSelectionHandle(const TerminalScreen& screen, const Selection& selection) {
    constexpr float kHandleHover = 0.5f;
    LARGE_INTEGER now;
    Now(now);
    const float dt = std::clamp((float)((now.QuadPart - handleLast_.QuadPart) / (double)frequency_.QuadPart), 0.0f, 1.0f / 30.0f);
    handleLast_ = now;
    int end = selection.adjusting ? (selection.CaretIsStart() ? Selection::kStart : Selection::kEnd) : selection.hotEnd;
    int border = 0, row = 0;
    if(tune.selectHandle <= 0.0f || !SelectionBorder(screen, selection, end, border, row)) end = Selection::kNoEnd;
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
    if(handleLevel_ <= 0.0f || !EnsureLayer(boldScene_, boldBitmap_, nullptr)) return;

    dc_->SetTarget(boldBitmap_);
    dc_->BeginDraw();
    dc_->SetTransform(view_);
    if(!hasBold_) dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    const float s = cell_.Scale(), half = 1.25f * s;
    const float x = std::clamp(handleX_, half, std::max(half, width_ - half));   // 窓の端でも切れないように
    const float grow = cell_.height * 0.25f * std::max(0.0f, (handleLevel_ - kHandleHover) / (1.0f - kHandleHover));
    const float top = handleY_ - grow, bottom = handleY_ + cell_.height + grow;
    brush_->SetOpacity(1.0f);
    brush_->SetColor(Col(kMinimapSelection, tune.selectHandle * handleLevel_ * 0.12f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - half * 3, top, x + half * 3, bottom), half * 3, half * 3), brush_);
    brush_->SetColor(Col(kMinimapSelection, tune.selectHandle * handleLevel_));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - half, top, x + half, bottom), half, half), brush_);
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    dc_->EndDraw();
    dc_->SetTarget(nullptr);
    hasBold_ = true;
}

// 太字の闇の絵と光の絵を描く(DrawScene が並べた文字)。無いフレームは何もしない
void Renderer::DrawDark() {
    // 絵が作れなければ、そのフレームは闇・光の層なしで描く(太字は、ふつうの文字の明るさになる)
    if(!darkList_.empty() && !EnsureLayer(darkScene_, darkBitmap_, dark_)) darkList_.clear();
    if(!boldList_.empty() && !EnsureLayer(boldScene_, boldBitmap_, nullptr)) boldList_.clear();
    hasDark_ = DrawGlyphLayer(darkBitmap_, darkList_);
    hasBold_ = DrawGlyphLayer(boldBitmap_, boldList_);
}

// 文字の層の絵(画面と同じ大きさ。Direct2D の描画先)と、chain があればブルームと同じ大きさの縮小の段を、無ければ作る。
// 窓の大きさが変わると ReleaseSizeDependent が捨てるので、また初めて要るときに作り直す
bool Renderer::EnsureLayer(RenderTexture& rt, ID2D1Bitmap1*& bitmap, RenderTexture* chain) {
    if(!bitmap) {
        IDXGISurface* surface = nullptr;
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        bool ok = CreateRenderTexture(rt, width_, height_) &&
                  SUCCEEDED(rt.texture->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void**>(&surface))) &&
                  SUCCEEDED(dc_->CreateBitmapFromDxgiSurface(surface, &props, &bitmap));
        SafeRelease(surface);
        if(!ok) {
            SafeRelease(bitmap);
            ReleaseRenderTexture(rt);
            return false;
        }
    }
    if(chain && !chain[0].texture) {
        for(int i = 0; i < kBloomLevels; ++i) {
            if(!CreateRenderTexture(chain[i], bloom_[i].width, bloom_[i].height)) {
                for(int k = 0; k < kBloomLevels; ++k) ReleaseRenderTexture(chain[k]);
                return false;
            }
        }
    }
    return true;
}

bool Renderer::DrawGlyphLayer(ID2D1Bitmap1* target, std::vector<DarkGlyph>& list) {
    if(list.empty()) return false;
    dc_->SetTarget(target);
    dc_->BeginDraw();
    dc_->SetTransform(view_);
    dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    for(const DarkGlyph& g : list) {
        const GlyphDraw& d = g.d;
        const GlyphShape& shape = ShapeOf(d, g.style);
        if(!shape.Drawable()) continue;
        brush_->SetOpacity(std::clamp(d.look.alpha, 0.0f, 1.0f));
        if(d.clipped) dc_->PushAxisAlignedClip(D2D1::RectF(0, d.clipTop, (float)width_, d.clipBottom),
                                               D2D1_ANTIALIAS_MODE_ALIASED);
        dc_->SetTransform(ZoomOf(d, shape) * view_);
        DrawTextLight(shape, d.x, d.y, g.dark, true);
        dc_->SetTransform(view_);
        if(d.clipped) dc_->PopAxisAlignedClip();
    }
    brush_->SetOpacity(1.0f);
    dc_->EndDraw();
    dc_->SetTarget(nullptr);
    list.clear();
    return true;
}

// Direct2D で HDR の絵(scene)を描く
void Renderer::DrawScene(const TerminalScreen& screen, const VisualTerminal& visual,
                         const Selection& selection) {
    dc_->SetTarget(sceneBitmap_);
    const float lift = visual.LiftPx();
    view_ = D2D1::Matrix3x2F::Translation(0, -lift);
    dc_->BeginDraw();
    // 文字の補正: 光の量の絵では補正なし(gamma 1.0)、ガンマのかかった絵ではシステムの既定
    dc_->SetTextRenderingParams(linearLight && linearTextParams_ ? linearTextParams_ : defaultTextParams_);
    dc_->SetTransform(view_);
    dc_->Clear(Col(kDefaultBg));

    // セルの背景と選択(静的)
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            bool selected = selection.ContainsCell(screen, x, y);
            if(cell.bg == kDefaultBg && !selected) continue;
            brush_->SetColor(Col(selected ? kSelectionBg : cell.bg));
            brush_->SetOpacity(1.0f);
            dc_->FillRectangle(D2D1::RectF((float)(x * cell_.width), (float)(y * cell_.height),
                (float)((x + 1) * cell_.width), (float)((y + 1) * cell_.height)), brush_);
        }
    }

    // IME の変換中の文字列の並びと、その動き。動きは実時間でなめらかに追いかける
    //   ・カーソルより後ろの端末の文字(同じ論理行)を、変換中の文字列のぶんだけ押しのける
    //   ・細い下線は、文字が増えると右へ伸び、減ると縮む
    //   ・変換中の文節の背景と太い下線は、別の文節へ移るとき滑って移る(初めは文節の頭から広がる)
    //   ・読みを打っている間(変換前)は、細い下線の上を、ときどき光が左から右へ走る
    //   ・変換中の文節の太い下線は、全体がゆっくり明滅する
    const CompositionView& comp = composition;
    const bool composing = comp.active && !comp.text.empty();
    LARGE_INTEGER nowQ;
    Now(nowQ);
    float seconds = lastScene_.QuadPart
        ? (float)((nowQ.QuadPart - lastScene_.QuadPart) / (double)frequency_.QuadPart) : 0.0f;
    lastScene_ = nowQ;
    seconds = std::clamp(seconds, 0.0f, 0.05f);
    const int columns = screen.Columns();
    int shiftRowTop = 0, shiftRowBottom = -1;
    int overlapRowEnd = -1;         // 押しのけた文字(と変換中の文字)が、次の行(論理行の外)へはみ出した最後の行
    float shiftFrom = 0;            // 押しのける文字の通し番号(row * columns + col)の始まり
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
        if(!hasTarget && hadTarget_) glint_ = 0;   // 変換をやめて読みに戻ったら、光は左端から
        if(!wasComposing_ || comp.text != lastComp_.text || comp.caret != lastComp_.caret ||
           comp.target != lastComp_.target || comp.clauseStart != lastComp_.clauseStart || comp.gone != lastComp_.gone) {
            lastComp_ = comp;
            compIdle_ = 0;
        } else {
            compIdle_ += seconds;
        }
        const bool idle = compIdle_ >= tune.imeIdleStop;
        // 時定数 45ms で目標へ近づき、十分近づいたら止める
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
        // しばらく入力が無ければ止める: 走る光は休みの間(位相 0.6 以降。光は見えない)で、明滅は周期の
        // 切れ目(いちばん暗い、ふつうの明るさ)で止める
        bool resting = false;
        if(!hasTarget) {
            if(idle && glint_ >= 0.6f) resting = true;
            else glint_ = std::fmod(glint_ + seconds / kGlintPeriod, 1.0f);
        } else {
            float phase = std::fmod(pulse_, tune.imePulsePeriod);
            if(idle && (phase == 0.0f || phase + seconds >= tune.imePulsePeriod)) { pulse_ = 0; resting = true; }
            else pulse_ = std::fmod(pulse_ + seconds, 1000.0f);
        }
        compAnimating_ = moving || !resting;
        shiftRowTop = shiftRowBottom = startRow;
        while(shiftRowBottom + 1 < screen.Rows() && screen.RowWrapped(shiftRowBottom)) ++shiftRowBottom;
        shiftFrom = (float)(startRow * columns + startCol);
        // 押しのけた文字が論理行の最後の行を越えて折り返すと、次の行の文字と重なる。次の行はずらさず、
        // 重なる行の文字を暗く描いて、押しのけた文字を読めるようにする
        float lastIndex = -1;   // 押しのける文字のうち、いちばん後ろの文字の通し番号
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
        // 確定した文字がシェルから送り返されると、真実の側で後ろの文字がずれるので、押しのけはすぐやめる
        compShift_ = 0;
        compAnimating_ = false;
    }
    wasComposing_ = composing;
    hadTarget_ = composing && hasTarget;

    // 押しのけた文字と重なる次の行の文字: 濃さと、青みがかった色(光の量に掛ける)。奥に沈んで見えるように
    const float kOverlapDim = tune.imeOverlapDim;
    const D2D1_COLOR_F kOverlapTint{tune.imeOverlapTintR, tune.imeOverlapTintG, tune.imeOverlapTintB, 1};
    // 文字: インクの中心を支点に拡大し、不透明度つきで重ねる。明るさの倍率で 1.0 を超えてよい
    // (list_ は Draw が並べたもの)
    for(GlyphDraw d : list_) {
        if(d.look.alpha <= 0.0f) continue;
        const bool emoji = d.cells == 2 && IsColorEmoji(d.ch);
        const int style = StyleOf(d);
        const GlyphShape& shape = ShapeOf(d, style);
        if(!shape.Drawable()) continue;
        bool overlapped = false;
        // 変換中は、カーソルより後ろの文字を押しのけて描く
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
        // 太字を明るい色で表すとき: 基本の8色を明るい8色にする(Windows Terminal と同じ)
        Color color = d.bold && boldStyle == BoldStyle::Bright ? TerminalScreen::BrightOf(d.look.color) : d.look.color;
        D2D1_COLOR_F ink = Col(color, d.look.intensity);
        if(overlapped) ink = {ink.r * kOverlapTint.r, ink.g * kOverlapTint.g, ink.b * kOverlapTint.b, 1};
        // 太字: 線を太くせず、セルの背景との明るさの差を tune.boldContrast 倍にする。明るい文字はより光り、
        // 暗い文字は 0 より暗く(負の光に)なる。負の分は闇の絵へ回し、ここでは 0 で(黒く)描く
        if(d.bold && boldStyle == BoldStyle::Light && !emoji) {
            int col = (int)std::floor(d.x / cell_.width + 0.5f), row = (int)std::floor(d.y / cell_.height + 0.5f);
            Color under = kDefaultBg;
            if(row >= 0 && row < screen.Rows() && col >= 0 && col < columns)
                under = selection.ContainsCell(screen, col, row) ? kSelectionBg : screen.CellAt(col, row).bg;
            D2D1_COLOR_F bg = Col(under);
            const float contrast = tune.boldContrast;
            auto boost = [contrast](float f, float b) { return b + (f - b) * contrast; };
            D2D1_COLOR_F n{boost(ink.r, bg.r), boost(ink.g, bg.g), boost(ink.b, bg.b), 1};
            D2D1_COLOR_F dark{std::max(-n.r, 0.0f), std::max(-n.g, 0.0f), std::max(-n.b, 0.0f), 1};
            D2D1_COLOR_F lit{std::max(n.r, 0.0f), std::max(n.g, 0.0f), std::max(n.b, 0.0f), 1};
            // 太字が足した光(ふつうの文字より明るい分)は、落ち着いている間は太字の光の絵へ回す。
            // 出現のアニメで明るさの倍率が 1 を超えている間は、その分だけ HDR の絵に残す(フレアと目の慣れにも効く)
            const float animating = std::clamp((d.look.intensity - 1.0f) * 4.0f, 0.0f, 1.0f);
            D2D1_COLOR_F extra{std::max(lit.r - ink.r, 0.0f) * (1 - animating), std::max(lit.g - ink.g, 0.0f) * (1 - animating),
                               std::max(lit.b - ink.b, 0.0f) * (1 - animating), 1};
            ink = {lit.r - extra.r, lit.g - extra.g, lit.b - extra.b, 1};
            if(dark.r + dark.g + dark.b > 0.0f) darkList_.push_back({d, dark, style});
            if(extra.r + extra.g + extra.b > 0.0f) boldList_.push_back({d, extra, style});
        }
        brush_->SetColor(ink);
        brush_->SetOpacity(std::clamp(d.look.alpha, 0.0f, 1.0f));
        // スクロールで流れ去る・滑り込む文字は、スクロールした範囲で切り抜く(範囲の縁から出入りする)
        if(d.clipped) {
            dc_->SetTransform(view_);
            dc_->PushAxisAlignedClip(D2D1::RectF(0, d.clipTop, (float)width_, d.clipBottom),
                                     D2D1_ANTIALIAS_MODE_ALIASED);
        }
        D2D1::Matrix3x2F zoom = ZoomOf(d, shape) * view_;
        EmojiSprite* sprite = (colorMatrix_ && d.cells == 2 && IsColorEmoji(d.ch)) ? Sprite(d.ch, d.cells) : nullptr;
        if(sprite) {
            // カラーの絵文字: 絵に、明るさ(HDR の倍率。1 を超えるとブルームとレンズフレアで光る)と
            // 不透明度(消去のフェードを含む)を色の行列でかけて描く。色は絵文字自身の色のまま
            // 光の量で描くときは、光の量に直した絵を使う(明るさの倍率は、ふつうの文字と同じく光の量に掛ける)
            const bool lin = linearLight && sprite->linearBitmap;
            float k = d.look.intensity;
            float a = std::clamp(d.look.alpha * d.look.fade, 0.0f, 1.0f);
            D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(k, 0, 0, 0,  0, k, 0, 0,  0, 0, k, 0,  0, 0, 0, a,  0, 0, 0, 0);
            colorMatrix_->SetInput(0, lin ? sprite->linearBitmap : sprite->bitmap);
            colorMatrix_->SetValue(kColorMatrixPropMatrix, D2D1_PROPERTY_TYPE_MATRIX_5X4,
                                   reinterpret_cast<const BYTE*>(&m), sizeof(m));
            dc_->SetTransform(D2D1::Matrix3x2F::Scale(1.0f / kEmojiSupersample, 1.0f / kEmojiSupersample) *
                              D2D1::Matrix3x2F::Translation(d.x - sprite->margin, d.y - sprite->margin) * zoom);
            ID2D1Image* image = nullptr;
            colorMatrix_->GetOutput(&image);
            dc_->DrawImage(image, nullptr, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
            SafeRelease(image);
        } else {
            dc_->SetTransform(zoom);
            // Direct2D の文字は、1 を超える色で描くと縁(半透明の画素)が壊れ、背景より暗い縁取りになる。
            // そこで 1 以下の色で描き、残りの明るさは 1 以下ずつ加算で重ねる(縁の重なりは光として足される)
            DrawTextLight(shape, d.x, d.y, ink, false);
        }
        if(d.clipped) {
            dc_->SetTransform(view_);
            dc_->PopAxisAlignedClip();
        }
    }
    dc_->SetTransform(view_);
    DrawUnderlines(screen);

    // パーティクル: 加算合成(重なるほど明るくなり、1.0 を超えて光る)。淡く大きな光と、明るい芯
    visual.CollectParticles(particles_);
    if(!particles_.empty()) {
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        for(ParticleDraw p : particles_) {
            // 光の量の減り方の火花: 光の量で描かない絵では、見た目の値(ガンマ 2.2 をかけた値)に直す
            if(p.alphaIsLight && !linearLight) p.alpha = std::pow(std::max(p.alpha, 0.0f), 1.0f / 2.2f);
            if(p.alpha <= 0.0f || p.radius <= 0.0f) continue;
            D2D1_POINT_2F c = D2D1::Point2F(p.x, p.y);
            // 光の量の絵では、花火の火花を強め、まわりの淡い光を広く濃くする(ブルームが光の量では
            // 0.5 倍と控えめなので、そのままでは粒が点になり、出た瞬間の白い玉のにじみも小さい)
            // 花火の火花の明るさ・淡い光の広さと濃さ(tune。描き方ごとに既定の値が違う)
            const float sparkBoost = p.firework ? tune.sparkBoost : 1.0f;
            const float sparkHalo = p.firework ? tune.sparkHalo : 1.0f;
            // 飛ぶ向きに細長く: 中心を支点に、向きへ伸ばして回す(淡い光も芯も同じ形)
            if(p.stretch != 1.0f)
                dc_->SetTransform(D2D1::Matrix3x2F::Scale(p.stretch, p.thin, c) * D2D1::Matrix3x2F::Rotation(p.angle, c) * view_);
            brush_->SetColor(Col(p.color, p.intensity * sparkBoost));
            if(linearLight)
                StampGlow(c, p.radius, p.radius * p.halo * sparkHalo,
                          p.alpha * tune.glowPeak * (p.firework ? tune.sparkGlow : 1.0f));
            else {
                // ガンマのまま描くときは、平らな円 1 枚(花火は glow.peak × spark.glow、軌跡は 0.18 の濃さ)
                brush_->SetOpacity(std::clamp(p.alpha * (p.firework ? tune.glowPeak * tune.sparkGlow : 0.18f), 0.0f, 1.0f));
                dc_->FillEllipse(D2D1::Ellipse(c, p.radius * p.halo * sparkHalo, p.radius * p.halo * sparkHalo), brush_);
            }
            brush_->SetOpacity(std::clamp(p.alpha, 0.0f, 1.0f));
            dc_->FillEllipse(D2D1::Ellipse(c, p.radius, p.radius), brush_);
            if(p.stretch != 1.0f) dc_->SetTransform(view_);
        }
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }

    dc_->SetTransform(D2D1::Matrix3x2F::Identity());   // ベルとミニマップは、ウインドウに付いたもの

    // ベル(すべて加算合成。HDR の明るさで描くので、ブルームで光る)
    BellDraw bell = visual.Bell();
    leak_ = LeakParams{};
    shock_ = BellShockAt(bell, (float)width_, (float)height_, cell_.Scale(), tune.bellShock, tune.bellShockSize,
                          tune.bellDaze);
    if(bell.active) {
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        float w = (float)width_, h = (float)height_;

        // 光漏れ: ここでは描かず、後処理の初めに LeakPS が HDR の絵へ足す(ノイズでゆがめた、なめらかな光)。
        // 以前は同心の楕円を 16 枚重ねていたが、段差が見え(光の量の絵では特に)、形も楕円のままだった
        if(bell.leak > 0.0f) {
            for(int i = 0; i < 2; ++i) {
                const LeakBlob& b = bell.blobs[i];
                if(b.rx <= 0.0f || b.ry <= 0.0f) continue;
                float rad = b.angle * 3.14159265f / 180.0f;
                D2D1_COLOR_F c = Col(b.color, tune.bellLeak * bell.leak);
                leak_.shape[i][0] = b.x;  leak_.shape[i][1] = b.y;
                leak_.shape[i][2] = b.rx * bell.leakScale; leak_.shape[i][3] = b.ry * bell.leakScale;
                leak_.misc[i][0] = std::cos(rad); leak_.misc[i][1] = std::sin(rad);
                leak_.misc[i][2] = b.seed;
                leak_.color[i][0] = c.r; leak_.color[i][1] = c.g; leak_.color[i][2] = c.b;
                leak_.active = 1.0f;
            }
            leak_.time = bell.progress;
        }

        // 画面の縁: 外側ほど濃い細い帯を重ねて、内側へなめらかに薄れる光にする
        if(bell.edge > 0.0f) {
            brush_->SetColor(Col(Rgb(170, 200, 255), 3.0f * BellBoost()));
            const int bands = 12;
            const float bandWidth = 2.0f;
            for(int i = 0; i < bands; ++i) {
                float a = bell.edge * (1.0f - (float)i / bands) * (1.0f - (float)i / bands);
                brush_->SetOpacity(std::clamp(a, 0.0f, 1.0f));
                float o = i * bandWidth;
                dc_->FillRectangle(D2D1::RectF(o, o, w - o, o + bandWidth), brush_);              // 上
                dc_->FillRectangle(D2D1::RectF(o, h - o - bandWidth, w - o, h - o), brush_);      // 下
                dc_->FillRectangle(D2D1::RectF(o, o + bandWidth, o + bandWidth, h - o - bandWidth), brush_);          // 左
                dc_->FillRectangle(D2D1::RectF(w - o - bandWidth, o + bandWidth, w - o, h - o - bandWidth), brush_);  // 右
            }
        }

        // 白い玉(カーソルの位置と、中央へ寄った所): 淡く大きな光と明るい芯を重ねる。
        // 明るさが 1 を大きく超えるので、ブルームとレンズフレア(色つきのゴーストとハロー)が起きる
        if(bell.radius > 0.0f && bell.intensity > 0.0f) {
            brush_->SetColor(Col(Rgb(255, 255, 255), bell.intensity * BellBoost()));
            D2D1_POINT_2F centers[] = {D2D1::Point2F(bell.cursorX, bell.cursorY), D2D1::Point2F(bell.cx, bell.cy)};
            for(const D2D1_POINT_2F& c : centers) {
                if(linearLight) {
                    FillGlow(c, bell.radius, bell.radius * 3.0f, tune.glowPeak, 16);
                    brush_->SetOpacity(1.0f);
                    dc_->FillEllipse(D2D1::Ellipse(c, bell.radius, bell.radius), brush_);
                    continue;
                }
                brush_->SetOpacity(0.12f);
                dc_->FillEllipse(D2D1::Ellipse(c, bell.radius * 3.0f, bell.radius * 3.0f), brush_);
                brush_->SetOpacity(0.35f);
                dc_->FillEllipse(D2D1::Ellipse(c, bell.radius * 1.6f, bell.radius * 1.6f), brush_);
                brush_->SetOpacity(1.0f);
                dc_->FillEllipse(D2D1::Ellipse(c, bell.radius, bell.radius), brush_);
            }
        }
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }

    // スクロールバッファをさかのぼって見ている間は、右端にミニマップ(全体の縮小)か、細いつまみで、全体の中の見ている位置を出す
    // ミニマップは、さかのぼり始めるとふわっと出てきて、いまの画面に戻ると消えていく
    minimapShown_ = false;
    // いまの画面を見ていても、見えていない所から続く範囲をドラッグで選んでいる間は出す
    bool selectingBeyond = false;
    if(selection.active && selection.dragging) {
        int sx, sy, ex, ey;
        selection.Normalized(sx, sy, ex, ey);
        selectingBeyond = sy < 0 || ey >= screen.Rows();
    }
    const bool wantMinimap = (screen.ViewOffset() > 0 || selectingBeyond) && tune.minimapEnable >= 0.5f;
    StepMinimapFade(wantMinimap);
    if(tune.minimapEnable >= 0.5f) {
        if(minimapFade_ > 0.0f) DrawMinimap(screen, selection, wantMinimap);
        else if(minimap) minimap->Reset();   // 次は最新の行から見せる
    }
    else if(screen.ViewOffset() > 0) {
        float total = (float)(screen.HistorySize() + screen.Rows());
        float h = (float)height_;
        float top = h * (screen.HistorySize() - screen.ViewOffset()) / total;
        float bottom = top + std::max(8.0f, h * screen.Rows() / total);
        brush_->SetColor(Col(Rgb(150, 170, 220)));
        brush_->SetOpacity(0.15f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, 0, (float)width_, h), brush_);
        brush_->SetOpacity(0.7f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, top, (float)width_, std::min(h, bottom)), brush_);
    }

    dc_->SetTransform(view_);

    // カーソルと IME の飾りの大きさは、既定のセル(8×22)で決めた px に、セルの倍率 s を掛ける。
    // 線の太さや隙間のように画素にそろえたいものは Px(整数に丸め、1px 未満にしない)、
    // 光の尾の長さのように連続でよいものは s を掛けるだけ
    const float s = cell_.Scale();
    auto Px = [s](float v) { return std::max(1.0f, std::round(v * s)); };

    // カーソルの大きさ。縦はセルの上端から、下の cursorBottomCut px を削る(行間のぶん下へはみ出して見えないように)
    const float cursorBottomCut = Px(2.0f);   // 8×22 のセルで 8×20
    const float cursorH = cell_.height - cursorBottomCut;
    // 明滅の小さな矩形: 大きな矩形より左右 1px、上下 3px 内側(既定のセルで)
    const float smallInsetX = Px(1.0f), smallInsetY = Px(3.0f);
    // 縦棒のカーソルは、見つけやすいように上下の行へ少しはみ出させる(加算で重ねるので、隣の行の文字は隠れない)
    const float barTop = Px(3.0f), barBottom = cell_.height + Px(3.0f);   // セルの上端から上へ、下へ
    const Color cursorColor = imeOn ? kImeCursorColor : kSelectionBg;

    // IME の変換中の文字列(on-the-spot): カーソルの位置から重ねる(後ろの端末の文字は押しのけてある)。
    // 変換中の文字列の全体に薄い青の背景を敷き、文節ごとに細い下線を引く(文節の境目は下線を 1px 空ける)。
    // 変換中の文節は、それより明るい青の背景にし、太い下線を引く。動きは上で計算したもの
    if(composing) {
        const size_t n = comp.text.size();
        const float cw = (float)cell_.width, ch = (float)cell_.height;
        brush_->SetOpacity(1.0f);
        brush_->SetColor(Col(kCompositionBg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = c.col * cw, y = c.row * ch;
            dc_->FillRectangle(D2D1::RectF(x, y, x + c.cells * cw, y + ch), brush_);
        }
        if(hasTarget) {
            brush_->SetColor(Col(kCompositionTargetBg));
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    dc_->FillRectangle(D2D1::RectF(c0 * cw, row * ch, c1 * cw, (row + 1) * ch), brush_);
                });
        } else {
            // 変換前(読みを打っている間)のカーソル: 文字の後ろに背景として敷く(加算で重ねると、
            // 白い文字が明るくなりすぎて読めなくなる)。変換中は文節の背景が位置を示すので出さない
            const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)n)];
            float cx = c.col * cw, cy = c.row * ch, w = c.cells * cw;
            float insetX = visual.CursorLarge() ? 0.0f : smallInsetX;
            float insetY = visual.CursorLarge() ? 0.0f : smallInsetY;
            brush_->SetColor(Col(cursorColor, cursorIntensity));
            dc_->FillRectangle(D2D1::RectF(cx + insetX, cy + insetY, cx + w - insetX, cy + cursorH - insetY), brush_);
        }
        brush_->SetColor(Col(kDefaultFg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = (float)(c.col * cell_.width), y = (float)(c.row * cell_.height);
            const GlyphShape& shape = Shape(comp.text[i], c.cells);
            if(shape.layout) {
                if(shape.fit != 1.0f) {
                    dc_->SetTransform(D2D1::Matrix3x2F::Scale(shape.fit, shape.fit,
                        D2D1::Point2F(x + shape.inkCX, y + shape.inkCY)) * view_);
                }
                dc_->DrawTextLayout(D2D1::Point2F(x, y + shape.originY), shape.layout, brush_,
                                    D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                dc_->SetTransform(view_);
            }
        }

        // 細い下線: 文節ごと(境目を 1px 空ける)。右端は underlineEnd_ まで(文字が増えると伸びていく)。
        // 読みを打っている間(変換前)は、光が左から右へ走る: 2px の細切れで描き、光のところだけ明るく
        // (HDR で少し光る)する。光は周期の前半 60% で読みの全体を左から右へ抜け、残りは休む
        // 線の太さ・隙間・細切れの幅(既定のセルで 1px・2px・1px・2px)
        const float thinLine = Px(1.0f), thickLine = Px(2.0f), gap = Px(1.0f), slice = Px(2.0f);
        const float lineBottom = ch - Px(2.0f);
        const float glintWidth = 10.0f * s;
        auto glintAt = [&](float spanPx, float phase01) {   // 走る光の中心(読みの左端から px。休みの間は遠く)
            float phase = phase01 / 0.6f;
            return phase < 1.0f ? -glintWidth + phase * (spanPx + 2 * glintWidth) : -1e6f;
        };
        const float readingGlint = hasTarget ? -1e6f : glintAt(underlineEnd_ * cw, glint_);
        float clauseFrom = 0, u = 0;
        for(size_t i = 0; i < n; ++i) {
            u += compCells_[i].cells;
            if(i + 1 < n && !comp.clauseStart[i + 1]) continue;
            float a = clauseFrom, b = u;   // 文節 [a, b)
            clauseFrom = u;
            ForEachCompositionPiece(compCells_, n, a, std::min(b, underlineEnd_),
                [&](float c0, float c1, int row, float s0, float e) {
                    float left = c0 * cw + (s0 <= a ? gap : 0.0f);
                    float right = c1 * cw - (e >= b ? gap : 0.0f);
                    if(right <= left) return;
                    float top = row * ch + lineBottom - thinLine;
                    if(hasTarget) {   // 変換中は、読みの下線はふつうの明るさ
                        dc_->FillRectangle(D2D1::RectF(left, top, right, top + thinLine), brush_);
                        return;
                    }
                    for(float x = left; x < right; x += slice) {
                        float along = s0 * cw + (x - c0 * cw) + slice * 0.5f;
                        float d = (along - readingGlint) / glintWidth;
                        brush_->SetColor(Col(kDefaultFg, 1.6f + 4.4f * std::exp(-d * d)));
                        dc_->FillRectangle(D2D1::RectF(x, top, std::min(x + slice, right), top + thinLine), brush_);
                    }
                    brush_->SetColor(Col(kDefaultFg));
                });
        }
        // 太い下線(変換中の文節): 全体が、明るさ 1〜2.6 倍の間をゆっくり(1.2 秒の周期で)明滅する。
        // 変換を始めた直後(pulse_ = 0)は暗い側から始める
        if(hasTarget) {
            float wave = 0.5f - 0.5f * std::cos(pulse_ * 6.2831853f / tune.imePulsePeriod);
            brush_->SetColor(Col(kDefaultFg, 1.0f + 1.6f * wave));
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    float top = row * ch + lineBottom - thickLine;
                    dc_->FillRectangle(D2D1::RectF(c0 * cw, top, c1 * cw, top + thickLine), brush_);
                });
            brush_->SetColor(Col(kDefaultFg));
        }
    }
    // カーソル(ブロック): 範囲選択の背景のような色の矩形を、文字の上に加算合成で重ねる。
    // 文字を反転させず、下の文字はそのまま透けて(明るくなって)見える。
    // 明滅は、セルいっぱいの大きな矩形と、少し小さな矩形の交互。
    // IME で文字を作るモード(ひらがななど)の間は、暖かい色にする。
    // 変換中は、上で文字の後ろに描いたので、ここでは描かない
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    const float cursorW = visual.CursorDrawWidth();   // 合字の途中では細い縦棒
    // 影のカーソル: 落ち着き待ちの間、いまのカーソル位置に出す。押しっぱなしの矢印キーでは本物は止まっていて、
    // 位置を示すのは影だけなので、中身も暗くせず、本物より少し明るい(kGhostBright 倍の)枠と中身で描く
    // (中身を暗くすると、下の文字と見分けにくかった)。本物は枠が無いので、枠で見分ける。
    // 濃さ(GhostAlpha)は、落ち着いたら薄れて消える分
    if(!composing && visual.GhostAlpha() > 0.0f) {
        const float kGhostBright = tune.ghostBright, kGhostFill = tune.ghostFill;   // 枠の明るさ(本物の倍率)と、中身の濃さ
        float k = std::clamp(visual.GhostAlpha(), 0.0f, 1.0f);
        float gx = std::floor(visual.GhostDrawX() + 0.5f), gy = std::floor(visual.GhostDrawY() + 0.5f);
        float gw = (float)(visual.GhostCells() * cell_.width), gh = cursorH;
        const bool bar = visual.GhostBar();   // 縦棒は細くて枠と中身を分けられないので、枠の明るさで塗る
        if(bar) {
            gw = visual.CursorBarWidth();
            gx -= std::floor(gw * 0.5f);
        }
        float edge = std::max(1.0f, std::round(2.0f * cell_.Scale()));   // 枠の太さ(既定のセルで 2px)
        brush_->SetColor(Col(cursorColor, cursorIntensity * kGhostBright * (bar ? kBarBright : 1.0f)));
        if(bar) {
            brush_->SetOpacity(k);
            dc_->FillRectangle(D2D1::RectF(gx, gy - barTop, gx + gw, gy + barBottom), brush_);
        } else {
            brush_->SetOpacity(k * kGhostFill);
            dc_->FillRectangle(D2D1::RectF(gx + edge, gy + edge, gx + gw - edge, gy + gh - edge), brush_);
            brush_->SetOpacity(k);
            dc_->FillRectangle(D2D1::RectF(gx, gy, gx + gw, gy + edge), brush_);                     // 上
            dc_->FillRectangle(D2D1::RectF(gx, gy + gh - edge, gx + gw, gy + gh), brush_);           // 下
            dc_->FillRectangle(D2D1::RectF(gx, gy + edge, gx + edge, gy + gh - edge), brush_);       // 左
            dc_->FillRectangle(D2D1::RectF(gx + gw - edge, gy + edge, gx + gw, gy + gh - edge), brush_);   // 右
        }
    }
    // 明るさを測る「見ている所」の中心: カーソルの中心(変換中は変換中の文字列のカーソル)
    around_ = false;
    if(composing && !compCells_.empty()) {
        const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)comp.text.size())];
        around_ = true;
        aroundX_ = (c.col + c.cells * 0.5f) * cell_.width;
        aroundY_ = (c.row + 0.5f) * cell_.height - lift;
    } else if(!composing && visual.CursorDrawn()) {
        around_ = true;
        aroundX_ = visual.CursorDrawLeft() + cursorW * 0.5f;
        aroundY_ = visual.CursorDrawY() + cell_.height * 0.5f - lift;
    }
    if(!composing && visual.CursorDrawn()) {
        float cx = std::floor(visual.CursorDrawLeft() + 0.5f), cy = std::floor(visual.CursorDrawY() + 0.5f);
        // 縦棒は細いので、明滅の小さな矩形でも左右は削らない。細い分、明るくして見つけやすくする
        const float bar = visual.CursorBar();
        float insetX = visual.CursorLarge() ? 0.0f : smallInsetX * (1.0f - bar);
        float insetY = visual.CursorLarge() ? 0.0f : smallInsetY;
        brush_->SetColor(Col(cursorColor, cursorIntensity * (1.0f + (kBarBright - 1.0f) * bar * bar)));
        brush_->SetOpacity(1.0f);
        const float stretch = visual.CursorStretch();   // 縦棒になる瞬間は、上下へ大きく伸びる
        const float top = cy - barTop * bar - stretch;
        const float bottom = cy + cursorH + (barBottom - cursorH) * bar + stretch;
        dc_->FillRectangle(D2D1::RectF(cx + insetX, top + insetY, cx + cursorW - insetX, bottom - insetY),
                           brush_);
    }
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);

    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->EndDraw();
    dc_->SetTarget(nullptr);   // 後処理で scene をシェーダーから読むので、描画先から外す
}

// 画面いっぱいの1回の描画。src を読んで target に描く(additive なら描き先に足す)
void Renderer::FullscreenPass(ID3D11PixelShader* ps, ID3D11RenderTargetView* target, int width, int height,
                              ID3D11ShaderResourceView* src, int srcWidth, int srcHeight,
                              ID3D11ShaderResourceView* src2, bool additive,
                              ID3D11ShaderResourceView* src3, ID3D11ShaderResourceView* src4) {
    PostParams p{};
    p.texelX = 1.0f / srcWidth;
    p.texelY = 1.0f / srcHeight;
    p.threshold = tune.bloomThreshold;
    p.knee = tune.bloomKnee;
    p.intensity = tune.bloomIntensity;
    p.linearLight = linearLight ? 1.0f : 0.0f;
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
    // ゴーストは明るい部分を拡大・縮小して写したものなので、光の量は光源の面積に比例する。
    // 光源(カーソル・花火・ベルの玉)は文字の大きさに比例するので、倍率 s の 2 乗で割って光の量を保つ
    // (ゴーストは大きく、そのぶん薄くなる)
    p.flareIntensity = flareIntensity * std::pow(cell_.Scale(), -tune.flareAreaExponent) * tune.flareScale;
    p.ghostDispersal = tune.flareGhostDispersal;
    p.haloWidth = tune.flareHaloWidth;
    p.chroma = tune.flareChroma;
    p.aspect = (float)width_ / (float)height_;
    // 画面の明るさの設定は光の強さとして、ブルームの元を取り出す前と合成でかける。
    // 露出の測りの段を作るときだけ 1(passLightScale_)。目の慣れ(露出)とは別に効く
    // 光の量の絵では、目の慣れの倍率も光の量に直す(ガンマのかかった値で k 倍の見た目は、光の量で約 k^2.2 倍)
    p.exposure = linearLight ? std::pow(exposure_ * gain_, 2.2f) : exposure_ * gain_;
    p.lightScale = passLightScale_ >= 0.0f ? passLightScale_ : toneBrightness;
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
    d3d_->UpdateSubresource(params_, 0, nullptr, &p, 0, 0);

    D3D11_VIEWPORT vp{0, 0, (float)width, (float)height, 0, 1};
    d3d_->RSSetViewports(1, &vp);
    d3d_->OMSetRenderTargets(1, &target, nullptr);
    float factor[4] = {0, 0, 0, 0};
    d3d_->OMSetBlendState(additive ? additiveBlend_ : nullptr, factor, 0xffffffff);
    d3d_->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* views[4] = {src, src2, src3, src4};
    d3d_->PSSetShaderResources(0, 4, views);
    d3d_->Draw(3, 0);
    // 次の描画で、いま描いたテクスチャを読めるように外しておく
    ID3D11ShaderResourceView* none[4] = {nullptr, nullptr, nullptr, nullptr};
    d3d_->PSSetShaderResources(0, 4, none);
    ID3D11RenderTargetView* noTarget = nullptr;
    d3d_->OMSetRenderTargets(1, &noTarget, nullptr);
}

// 露出(目の慣れ): 明るい部分の量を測り、明るい効果が出ている間は全体を暗くする。
// 測りは GPU で 1×1 に縮め、数フレーム前の値を待たずに読む(読める写しが無ければ前の値のまま)。
// 暗くなるのは一瞬、戻るのは 0.2 秒ほど(kRecoverSeconds)。時間はアニメーションの時間
// (exposureTimeScale。スローの間は目の慣れもゆっくり)
void Renderer::MeasureExposure() {
    LARGE_INTEGER now;
    Now(now);
    float dt = lastExposure_.QuadPart
        ? (float)((now.QuadPart - lastExposure_.QuadPart) / (double)frequency_.QuadPart) : 0.0f;
    lastExposure_ = now;
    dt = std::clamp(dt, 0.0f, 0.1f) * exposureTimeScale;
    if(settleFrames_ > 0) --settleFrames_;

    if(exposureStrength <= 0.0f && brightenStrength <= 0.0f) {
        exposureTarget_ = exposure_ = 1.0f;
        gainTarget_ = gain_ = 1.0f;
        return;
    }
    const RenderTexture& smallest = effectChain_[kBloomLevels - 1];
    FullscreenPass(measurePs_, measure_.rtv, 1, 1, smallest.srv, smallest.width, smallest.height,
                   effectChain_[kAroundLevel].srv);
    d3d_->CopyResource(readback_[readbackNext_], measure_.texture);
    readbackFilled_[readbackNext_] = true;
    readbackNext_ = (readbackNext_ + 1) % kReadbackCount;
    // いちばん古い写し(次に上書きするもの)を、待たずに読む
    if(readbackFilled_[readbackNext_]) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if(d3d_->Map(readback_[readbackNext_], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped) == S_OK) {
            const uint16_t* texel = static_cast<const uint16_t*>(mapped.pData);
            measured_ = std::max(0.0f, HalfToFloat(texel[0]));
            measuredLuma_ = std::max(0.0f, HalfToFloat(texel[1]));
            measuredAround_ = HalfToFloat(texel[2]);   // カーソルが無ければ -1
            d3d_->Unmap(readback_[readbackNext_], 0);
        }
    }

    // 明るさの量の平方根で暗くする(小さな花火には少し、ベルのように画面の広い所が光ると大きく)
    const float strength = exposureStrength * tune.exposureScale;
    exposureTarget_ = std::max(kMinExposure, 1.0f / (1.0f + strength * std::sqrt(measured_)));
    if(exposureTarget_ < exposure_) exposure_ = exposureTarget_;   // 暗くなるのは一瞬
    else exposure_ += (exposureTarget_ - exposure_) * (1.0f - std::exp(-dt / kRecoverSeconds));
    if(std::fabs(exposureTarget_ - exposure_) < 0.002f) exposure_ = exposureTarget_;

    // 見ている所が暗いとき(文字が少ない、暗い色の文字が多い)は、背景を基準にして全体を明るくする。
    // 見ている所 = カーソルのまわり(上下 kAroundRows 行、左右 kAroundCols 桁)。カーソルが出ていなければ画面全体。
    // その明るさの平均が基準以上ならそのまま、0 に近いほど 1 + brightenStrength 倍へ。
    // 文字を打つたびに揺れないよう、両向きともゆっくり(kGainSeconds)追いかける
    const bool useAround = measuredAround_ >= 0.0f;
    const float seen = useAround ? measuredAround_ : measuredLuma_;
    const float reference = useAround ? kBrightenAroundReference : kBrightenReference;
    gainTarget_ = 1.0f + brightenStrength * std::clamp(1.0f - seen / reference, 0.0f, 1.0f);
    gain_ += (gainTarget_ - gain_) * (1.0f - std::exp(-dt / kGainSeconds));
    if(std::fabs(gainTarget_ - gain_) < 0.002f) gain_ = gainTarget_;
}

// ブルーム: 明るい部分を取り出して縮小を重ね、テントで拡大しながら足し戻し、元の絵に足す
void Renderer::PostProcess() {
    d3d_->IASetInputLayout(nullptr);
    d3d_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d3d_->VSSetShader(fullscreenVs_, nullptr, 0);
    d3d_->PSSetSamplers(0, 1, &linear_);
    d3d_->PSSetConstantBuffers(0, 1, &params_);

    // ベルの光漏れを HDR の絵に足す(ブルーム・露出・画面の明るさの設定が、ほかの光と同じに効く)
    if(leak_.active > 0.0f) {
        d3d_->UpdateSubresource(leakBuffer_, 0, nullptr, &leak_, 0, 0);
        d3d_->PSSetConstantBuffers(1, 1, &leakBuffer_);
        FullscreenPass(leakPs_, scene_.rtv, width_, height_, nullptr, 1, 1, nullptr, true);
    }

    auto extract = [&](RenderTexture* chain) {
        FullscreenPass(prefilterPs_, chain[0].rtv, chain[0].width, chain[0].height,
                       scene_.srv, scene_.width, scene_.height);
        for(int i = 1; i < kBloomLevels; ++i)
            FullscreenPass(downsamplePs_, chain[i].rtv, chain[i].width, chain[i].height,
                           chain[i - 1].srv, chain[i - 1].width, chain[i - 1].height);
    };
    // ブルームの元は、画面の明るさの設定(光の強さ)をかけてから取り出す。明るくすると、ふつうの文字もにじむ。
    // 露出の測りとレンズフレアは、明るい効果(花火・ベルなど)だけを見たいので、かける前の絵から別に取り出す
    // (かけた絵で測ると、明るくした文字を「まぶしい」と数えて画面を暗くしてしまう)。倍率が 1 なら同じもの
    // 落ち着いた太字の光は、露出の測りとレンズフレアの元を取り出した後で、HDR の絵に足す(ブルームと合成には入る)
    const bool separate = toneBrightness != 1.0f || hasBold_;
    if(separate) {
        passLightScale_ = 1.0f;
        extract(effect_);
        passLightScale_ = -1.0f;
    }
    if(hasBold_)
        FullscreenPass(copyPs_, scene_.rtv, scene_.width, scene_.height, boldScene_.srv, boldScene_.width,
                       boldScene_.height, nullptr, true);
    extract(bloom_);
    effectChain_ = separate ? effect_ : bloom_;
    // レンズフレア: 1/2 の明るい部分(足し戻す前)から明るさの山を残して 1/8 に縮め、それから作る
    if(flareIntensity > 0.0f) {
        FullscreenPass(maxDownPs_, flareSource_.rtv, flareSource_.width, flareSource_.height,
                       effectChain_[0].srv, effectChain_[0].width, effectChain_[0].height);
        FullscreenPass(flarePs_, flare_.rtv, flare_.width, flare_.height,
                       flareSource_.srv, flareSource_.width, flareSource_.height);
    }
    MeasureExposure();
    for(int i = kBloomLevels - 2; i >= 0; --i)
        FullscreenPass(upsamplePs_, bloom_[i].rtv, bloom_[i].width, bloom_[i].height,
                       bloom_[i + 1].srv, bloom_[i + 1].width, bloom_[i + 1].height, nullptr, true);
    // 太字の闇: ブルームと同じく縮小を重ね、テントで拡大しながら足し戻す(しきい値は無し。暗さは 0 を下回った分だけ)
    if(hasDark_) {
        FullscreenPass(downsamplePs_, dark_[0].rtv, dark_[0].width, dark_[0].height,
                       darkScene_.srv, darkScene_.width, darkScene_.height);
        for(int i = 1; i < kBloomLevels; ++i)
            FullscreenPass(downsamplePs_, dark_[i].rtv, dark_[i].width, dark_[i].height,
                           dark_[i - 1].srv, dark_[i - 1].width, dark_[i - 1].height);
        for(int i = kBloomLevels - 2; i >= 0; --i)
            FullscreenPass(upsamplePs_, dark_[i].rtv, dark_[i].width, dark_[i].height,
                           dark_[i + 1].srv, dark_[i + 1].width, dark_[i + 1].height, nullptr, true);
        passDark_ = tune.bloomIntensity * tune.boldDarkBleed;
    }
    FullscreenPass(compositePs_, backBuffer_, width_, height_,
                   scene_.srv, scene_.width, scene_.height, bloom_[0].srv, false,
                   flareIntensity > 0.0f ? flare_.srv : nullptr, hasDark_ ? dark_[0].srv : nullptr);
    passDark_ = 0;
}

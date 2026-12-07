// SPDX-License-Identifier: Apache-2.0
#include "renderer.h"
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

// Color に明るさの倍率をかけた色。倍率が 1 を超えると HDR の明るさ(1.0 超え)になる
static D2D1_COLOR_F ToColor(Color c, float intensity = 1.0f) {
    return D2D1::ColorF(RedOf(c) / 255.0f * intensity, GreenOf(c) / 255.0f * intensity,
                        BlueOf(c) / 255.0f * intensity, 1.0f);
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
};

// 明るさ(輝度)。背景より明るい分だけを数え、1 で抑える(光る効果を「画面が明るい」に数えすぎないように)
float LumaAboveBackground(float3 c) {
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

float4 Box4(float2 uv) {
    float4 s = src.Sample(linearClamp, uv + float2(-texel.x, -texel.y))
             + src.Sample(linearClamp, uv + float2( texel.x, -texel.y))
             + src.Sample(linearClamp, uv + float2(-texel.x,  texel.y))
             + src.Sample(linearClamp, uv + float2( texel.x,  texel.y));
    return s * 0.25;
}

// sRGB のガンマ(この後処理の絵は、ガンマのかかった値のまま。1 を超える HDR の値も、同じ式を延ばして扱う)
float3 ToLinear(float3 c) {
    c = max(c, 0);
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 ToGamma(float3 c) {
    c = max(c, 0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055;
}

// 光の強さ(画面の明るさの設定)をかけた色。背景色を基準にかける(背景の黒は持ち上げない)。
// ガンマのかかった値をそのまま倍にすると、光の量では約 2.2 乗(3 倍で約 11 倍)になってしまうので、
// いったん光の量(リニア)に直してかけ、ガンマに戻す
float3 Lit(float3 c) {
    if(lightScale == 1) return c;
    float3 bg = ToLinear(background);
    return ToGamma(bg + (ToLinear(c) - bg) * lightScale);
}

// 明るい部分を取り出して縮小する。アルファには、元の絵の明るさ(背景より明るい分)を入れておく。
// 縮小の段を下りるとアルファも平均されるので、いちばん小さい段で画面全体の明るさの平均が取れる。
// 光の強さをかけてから取り出す(露出の測りの段は lightScale = 1 で取り出す)
float4 PrefilterPS(V i) : SV_Target {
    float3 raw = Box4(i.uv).rgb;
    float3 c = Lit(raw);
    float bright = max(c.r, max(c.g, c.b));
    float soft = clamp(bright - threshold + knee, 0, 2 * knee);
    soft = soft * soft / (4 * knee + 1e-5);
    float contribution = max(soft, bright - threshold) / max(bright, 1e-5);
    return float4(c * contribution, LumaAboveBackground(raw));
}

float4 DownsamplePS(V i) : SV_Target {
    return Box4(i.uv);
}

float4 UpsamplePS(V i) : SV_Target {
    float4 d = float4(texel.x, texel.y, -texel.x, 0);
    float3 s = src.Sample(linearClamp, i.uv - d.xy).rgb;
    s += src.Sample(linearClamp, i.uv - d.wy).rgb * 2;
    s += src.Sample(linearClamp, i.uv - d.zy).rgb;
    s += src.Sample(linearClamp, i.uv + d.zw).rgb * 2;
    s += src.Sample(linearClamp, i.uv).rgb * 4;
    s += src.Sample(linearClamp, i.uv + d.xw).rgb * 2;
    s += src.Sample(linearClamp, i.uv + d.zy).rgb;
    s += src.Sample(linearClamp, i.uv + d.wy).rgb * 2;
    s += src.Sample(linearClamp, i.uv + d.xy).rgb;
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

// 光の強さは、元の絵にかける(ブルームは、もうかけた絵から作っている)。レンズフレアは明るい効果だけから
// 作るので、ここで同じ倍率をかける(ふつうの文字はゴーストを作らない)
float4 CompositePS(V i) : SV_Target {
    float3 c = Lit(src.Sample(linearClamp, i.uv).rgb) + extra.Sample(linearClamp, i.uv).rgb * intensity
             + flare.Sample(linearClamp, i.uv).rgb * flareIntensity * lightScale;
    c = background + (c - background) * exposure;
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
};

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
    for(auto& f : fonts) {
        IDWriteTextFormat* format = nullptr;
        if(FAILED(dwrite_->CreateTextFormat(f.family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                EmSizeForHeight(dwrite_, f.family, f.height), L"ja-jp", &format))) return false;
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);         // セルの横の真ん中
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        formats_[f.kind] = format;
    }

    // 半角フォントのベースライン(セルの上端から)。全部の文字をこのベースラインにそろえる
    IDWriteTextLayout* probe = nullptr;
    if(FAILED(dwrite_->CreateTextLayout(L"M", 1, formats_[Narrow], (float)cell_.width,
                                        (float)cell_.height, &probe))) return false;
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    probe->GetLineMetrics(&line, 1, &lines);
    baseline_ = line.baseline;
    probe->Release();
    return true;
}

void Renderer::ReleaseFonts() {
    for(auto& kv : shapes_) SafeRelease(kv.second.layout);
    shapes_.clear();
    for(auto& kv : sprites_) SafeRelease(kv.second.bitmap);
    sprites_.clear();
    for(auto& f : formats_) SafeRelease(f);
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
    SafeRelease(upsamplePs_);
    SafeRelease(maxDownPs_);
    SafeRelease(flarePs_);
    SafeRelease(measurePs_);
    SafeRelease(compositePs_);
    SafeRelease(linear_);
    SafeRelease(additiveBlend_);
    SafeRelease(params_);
    SafeRelease(brush_);
    SafeRelease(colorMatrix_);
    SafeRelease(dc_);
    SafeRelease(d2dDevice_);
    if(frameWait_) CloseHandle(frameWait_);
    frameWait_ = nullptr;
    SafeRelease(swapChain_);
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
         pixel("CompositePS", &compositePs_);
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
    return SUCCEEDED(device_->CreateBuffer(&buffer, nullptr, &params_));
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
    SafeRelease(sceneBitmap_);
    for(auto& level : bloom_) ReleaseRenderTexture(level);
    for(auto& level : effect_) ReleaseRenderTexture(level);
    ReleaseRenderTexture(flare_);
    ReleaseRenderTexture(flareSource_);
    ReleaseRenderTexture(measure_);
    for(auto& r : readback_) SafeRelease(r);
    ReleaseRenderTexture(scene_);
    SafeRelease(backBuffer_);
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
const Renderer::GlyphShape& Renderer::Shape(char32_t ch, int cells) {
    FontKind kind = KindOf(ch, cells);
    uint64_t key = (uint64_t)ch | ((uint64_t)kind << 32) | ((uint64_t)cells << 40);
    auto it = shapes_.find(key);
    if(it != shapes_.end()) return it->second;

    GlyphShape shape;
    float boxW = (float)(cells * cell_.width), boxH = (float)cell_.height;
    shape.inkCX = boxW * 0.5f;
    shape.inkCY = boxH * 0.5f;
    wchar_t text[2];
    int length = ToUtf16(ch, text);
    if(SUCCEEDED(dwrite_->CreateTextLayout(text, length, formats_[kind], boxW, boxH, &shape.layout))) {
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
                if(inkW > boxW + 1.0f) shape.fit = boxW / inkW;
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
    dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc_->SetTransform(D2D1::Matrix3x2F::Scale(k, k));
    brush_->SetColor(ToColor(kDefaultFg));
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
// 描画
// ---------------------------------------------------------------------------
void Renderer::Draw(const TerminalScreen& screen, const VisualTerminal& visual,
                    const Selection& selection) {
    if(!swapChain_ || !sceneBitmap_) return;
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);

    // 描く文字を並べ、初めて出たカラーの絵文字の絵を作っておく(絵は描き始める前に作る)
    visual.CollectGlyphs(list_);
    for(const GlyphDraw& d : list_)
        if(d.cells == 2 && IsColorEmoji(d.ch)) Sprite(d.ch, d.cells);

    DrawScene(screen, visual, selection);

    LARGE_INTEGER beforeEnd;
    QueryPerformanceCounter(&beforeEnd);
    PostProcess();
    swapChain_->Present(1, 0);

    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    lastDrawMs = (end.QuadPart - start.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastEndDrawMs = (end.QuadPart - beforeEnd.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastGlyphs = (int)list_.size();
}

// Direct2D で HDR の絵(scene)を描く
void Renderer::DrawScene(const TerminalScreen& screen, const VisualTerminal& visual,
                         const Selection& selection) {
    dc_->SetTarget(sceneBitmap_);
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->Clear(ToColor(kDefaultBg));

    // セルの背景と選択(静的)
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            bool selected = selection.ContainsCell(screen, x, y);
            if(cell.bg == kDefaultBg && !selected) continue;
            brush_->SetColor(ToColor(selected ? kSelectionBg : cell.bg));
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
    QueryPerformanceCounter(&nowQ);
    float seconds = lastScene_.QuadPart
        ? (float)((nowQ.QuadPart - lastScene_.QuadPart) / (double)frequency_.QuadPart) : 0.0f;
    lastScene_ = nowQ;
    seconds = std::clamp(seconds, 0.0f, 0.05f);
    const int columns = screen.Columns();
    int shiftRowTop = 0, shiftRowBottom = -1;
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
        if(hasTarget && !hadTarget_) { targetStart_ = targetEnd_ = targetFrom; pulse_ = 0; }
        if(!hasTarget && hadTarget_) glint_ = 0;   // 変換をやめて読みに戻ったら、光は左端から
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
        if(!hasTarget) glint_ = std::fmod(glint_ + seconds / kGlintPeriod, 1.0f);
        else pulse_ = std::fmod(pulse_ + seconds, 1000.0f);
        compAnimating_ = true;   // 変換中は、走る光か明滅が常に動いている
        shiftRowTop = shiftRowBottom = startRow;
        while(shiftRowBottom + 1 < screen.Rows() && screen.RowWrapped(shiftRowBottom)) ++shiftRowBottom;
        shiftFrom = (float)(startRow * columns + startCol);
    } else {
        // 確定した文字がシェルから送り返されると、真実の側で後ろの文字がずれるので、押しのけはすぐやめる
        compShift_ = 0;
        compAnimating_ = false;
    }
    wasComposing_ = composing;
    hadTarget_ = composing && hasTarget;

    // 文字: インクの中心を支点に拡大し、不透明度つきで重ねる。明るさの倍率で 1.0 を超えてよい
    // (list_ は Draw が並べたもの)
    for(GlyphDraw d : list_) {
        if(d.look.alpha <= 0.0f) continue;
        const GlyphShape& shape = Shape(d.ch, d.cells);
        if(!shape.layout) continue;
        // 変換中は、カーソルより後ろの文字を押しのけて描く
        if(compShift_ > 0.0f) {
            float row = std::floor(d.y / cell_.height + 0.5f), col = std::floor(d.x / cell_.width + 0.5f);
            if(row >= shiftRowTop && row <= shiftRowBottom && row * columns + col >= shiftFrom) {
                float newCol, newRow;
                ShiftCell(col, row, compShift_, columns, newCol, newRow);
                d.x += (newCol - col) * cell_.width;
                d.y += (newRow - row) * cell_.height;
            }
        }
        brush_->SetColor(ToColor(d.look.color, d.look.intensity));
        brush_->SetOpacity(std::clamp(d.look.alpha, 0.0f, 1.0f));
        // スクロールで流れ去る・滑り込む文字は、スクロールした範囲で切り抜く(範囲の縁から出入りする)
        if(d.clipped) {
            dc_->SetTransform(D2D1::Matrix3x2F::Identity());
            dc_->PushAxisAlignedClip(D2D1::RectF(0, d.clipTop, (float)width_, d.clipBottom),
                                     D2D1_ANTIALIAS_MODE_ALIASED);
        }
        float scale = d.look.scale * shape.fit;
        D2D1::Matrix3x2F zoom = scale != 1.0f
            ? D2D1::Matrix3x2F::Scale(scale, scale, D2D1::Point2F(d.x + shape.inkCX, d.y + shape.inkCY))
            : D2D1::Matrix3x2F::Identity();
        EmojiSprite* sprite = (colorMatrix_ && d.cells == 2 && IsColorEmoji(d.ch)) ? Sprite(d.ch, d.cells) : nullptr;
        if(sprite) {
            // カラーの絵文字: 絵に、明るさ(HDR の倍率。1 を超えるとブルームとレンズフレアで光る)と
            // 不透明度(消去のフェードを含む)を色の行列でかけて描く。色は絵文字自身の色のまま
            float k = d.look.intensity;
            float a = std::clamp(d.look.alpha * d.look.fade, 0.0f, 1.0f);
            D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(k, 0, 0, 0,  0, k, 0, 0,  0, 0, k, 0,  0, 0, 0, a,  0, 0, 0, 0);
            colorMatrix_->SetInput(0, sprite->bitmap);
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
            dc_->DrawTextLayout(D2D1::Point2F(d.x, d.y + shape.originY), shape.layout, brush_,
                                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        }
        if(d.clipped) {
            dc_->SetTransform(D2D1::Matrix3x2F::Identity());
            dc_->PopAxisAlignedClip();
        }
    }
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());

    // パーティクル: 加算合成(重なるほど明るくなり、1.0 を超えて光る)。淡く大きな光と、明るい芯
    visual.CollectParticles(particles_);
    if(!particles_.empty()) {
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        for(const ParticleDraw& p : particles_) {
            if(p.alpha <= 0.0f || p.radius <= 0.0f) continue;
            D2D1_POINT_2F c = D2D1::Point2F(p.x, p.y);
            brush_->SetColor(ToColor(p.color, p.intensity));
            brush_->SetOpacity(std::clamp(p.alpha * 0.18f, 0.0f, 1.0f));
            dc_->FillEllipse(D2D1::Ellipse(c, p.radius * p.halo, p.radius * p.halo), brush_);
            brush_->SetOpacity(std::clamp(p.alpha, 0.0f, 1.0f));
            dc_->FillEllipse(D2D1::Ellipse(c, p.radius, p.radius), brush_);
        }
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }

    // ベル(すべて加算合成。HDR の明るさで描くので、ブルームで光る)
    BellDraw bell = visual.Bell();
    if(bell.active) {
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        float w = (float)width_, h = (float)height_;

        // 光漏れ: 暖色の大きな楕円を、外側ほど大きく薄い層として重ね、中心へなめらかに濃くなる光にする
        // (グラデーションのブラシを使わず、同心の楕円を足し合わせる)
        if(bell.leak > 0.0f) {
            const int layers = 16;
            for(const LeakBlob& b : bell.blobs) {
                if(b.rx <= 0.0f || b.ry <= 0.0f) continue;
                dc_->SetTransform(D2D1::Matrix3x2F::Rotation(b.angle, D2D1::Point2F(b.x, b.y)));
                brush_->SetColor(ToColor(b.color, 1.4f));
                brush_->SetOpacity(std::clamp(bell.leak * 0.06f, 0.0f, 1.0f));
                for(int i = 0; i < layers; ++i) {
                    float s = 1.0f - (float)i / layers;   // 外側の層から
                    dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.x, b.y), b.rx * s, b.ry * s), brush_);
                }
            }
            dc_->SetTransform(D2D1::Matrix3x2F::Identity());
        }

        // 画面の縁: 外側ほど濃い細い帯を重ねて、内側へなめらかに薄れる光にする
        if(bell.edge > 0.0f) {
            brush_->SetColor(ToColor(Rgb(170, 200, 255), 3.0f));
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
            brush_->SetColor(ToColor(Rgb(255, 255, 255), bell.intensity));
            D2D1_POINT_2F centers[] = {D2D1::Point2F(bell.cursorX, bell.cursorY), D2D1::Point2F(bell.cx, bell.cy)};
            for(const D2D1_POINT_2F& c : centers) {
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

    // スクロールバッファをさかのぼって見ている間は、右端に細いつまみで、全体の中の見ている位置を出す
    if(screen.ViewOffset() > 0) {
        float total = (float)(screen.HistorySize() + screen.Rows());
        float h = (float)height_;
        float top = h * (screen.HistorySize() - screen.ViewOffset()) / total;
        float bottom = top + std::max(8.0f, h * screen.Rows() / total);
        brush_->SetColor(ToColor(Rgb(150, 170, 220)));
        brush_->SetOpacity(0.15f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, 0, (float)width_, h), brush_);
        brush_->SetOpacity(0.7f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, top, (float)width_, std::min(h, bottom)), brush_);
    }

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
    const Color cursorColor = imeOn ? kImeCursorColor : kSelectionBg;

    // IME の変換中の文字列(on-the-spot): カーソルの位置から重ねる(後ろの端末の文字は押しのけてある)。
    // 変換中の文字列の全体に薄い青の背景を敷き、文節ごとに細い下線を引く(文節の境目は下線を 1px 空ける)。
    // 変換中の文節は、それより明るい青の背景にし、太い下線を引く。動きは上で計算したもの
    if(composing) {
        const size_t n = comp.text.size();
        const float cw = (float)cell_.width, ch = (float)cell_.height;
        brush_->SetOpacity(1.0f);
        brush_->SetColor(ToColor(kCompositionBg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = c.col * cw, y = c.row * ch;
            dc_->FillRectangle(D2D1::RectF(x, y, x + c.cells * cw, y + ch), brush_);
        }
        if(hasTarget) {
            brush_->SetColor(ToColor(kCompositionTargetBg));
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
            brush_->SetColor(ToColor(cursorColor, cursorIntensity));
            dc_->FillRectangle(D2D1::RectF(cx + insetX, cy + insetY, cx + w - insetX, cy + cursorH - insetY), brush_);
        }
        brush_->SetColor(ToColor(kDefaultFg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = (float)(c.col * cell_.width), y = (float)(c.row * cell_.height);
            const GlyphShape& shape = Shape(comp.text[i], c.cells);
            if(shape.layout) {
                if(shape.fit != 1.0f) {
                    dc_->SetTransform(D2D1::Matrix3x2F::Scale(shape.fit, shape.fit,
                        D2D1::Point2F(x + shape.inkCX, y + shape.inkCY)));
                }
                dc_->DrawTextLayout(D2D1::Point2F(x, y + shape.originY), shape.layout, brush_,
                                    D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                dc_->SetTransform(D2D1::Matrix3x2F::Identity());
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
                        brush_->SetColor(ToColor(kDefaultFg, 1.6f + 4.4f * std::exp(-d * d)));
                        dc_->FillRectangle(D2D1::RectF(x, top, std::min(x + slice, right), top + thinLine), brush_);
                    }
                    brush_->SetColor(ToColor(kDefaultFg));
                });
        }
        // 太い下線(変換中の文節): 全体が、明るさ 1〜2.6 倍の間をゆっくり(1.2 秒の周期で)明滅する。
        // 変換を始めた直後(pulse_ = 0)は暗い側から始める
        if(hasTarget) {
            const float kPulsePeriod = 1.2f;
            float wave = 0.5f - 0.5f * std::cos(pulse_ * 6.2831853f / kPulsePeriod);
            brush_->SetColor(ToColor(kDefaultFg, 1.0f + 1.6f * wave));
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    float top = row * ch + lineBottom - thickLine;
                    dc_->FillRectangle(D2D1::RectF(c0 * cw, top, c1 * cw, top + thickLine), brush_);
                });
            brush_->SetColor(ToColor(kDefaultFg));
        }
    }
    // カーソル(ブロック): 範囲選択の背景のような色の矩形を、文字の上に加算合成で重ねる。
    // 文字を反転させず、下の文字はそのまま透けて(明るくなって)見える。
    // 明滅は、セルいっぱいの大きな矩形と、少し小さな矩形の交互。
    // IME で文字を作るモード(ひらがななど)の間は、暖かい色にする。
    // 変換中は、上で文字の後ろに描いたので、ここでは描かない
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    float cursorW = (float)(visual.CursorCells() * cell_.width);
    // 影のカーソル: 落ち着き待ちの間、いまのカーソル位置に出す。本物のカーソルと同じ大きさ・明るさの枠と、
    // 暗い中身(kGhostFill)。押しっぱなしの矢印キーでは本物は止まっていて、位置を示すのは影だけなので、
    // 本物と同じくらい目立たせ、中身の暗さで本物と見分ける。濃さ(GhostAlpha)は、落ち着いたら薄れて消える分
    if(!composing && visual.GhostAlpha() > 0.0f) {
        const float kGhostFill = 0.3f;
        float k = std::clamp(visual.GhostAlpha(), 0.0f, 1.0f);
        float gx = std::floor(visual.GhostDrawX() + 0.5f), gy = std::floor(visual.GhostDrawY() + 0.5f);
        float gw = (float)cell_.width, gh = cursorH;
        float edge = std::max(1.0f, std::round(2.0f * cell_.Scale()));   // 枠の太さ(既定のセルで 2px)
        brush_->SetColor(ToColor(cursorColor, cursorIntensity));
        brush_->SetOpacity(k * kGhostFill);
        dc_->FillRectangle(D2D1::RectF(gx + edge, gy + edge, gx + gw - edge, gy + gh - edge), brush_);
        brush_->SetOpacity(k);
        dc_->FillRectangle(D2D1::RectF(gx, gy, gx + gw, gy + edge), brush_);                     // 上
        dc_->FillRectangle(D2D1::RectF(gx, gy + gh - edge, gx + gw, gy + gh), brush_);           // 下
        dc_->FillRectangle(D2D1::RectF(gx, gy + edge, gx + edge, gy + gh - edge), brush_);       // 左
        dc_->FillRectangle(D2D1::RectF(gx + gw - edge, gy + edge, gx + gw, gy + gh - edge), brush_);   // 右
    }
    // 明るさを測る「見ている所」の中心: カーソルの中心(変換中は変換中の文字列のカーソル)
    around_ = false;
    if(composing && !compCells_.empty()) {
        const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)comp.text.size())];
        around_ = true;
        aroundX_ = (c.col + c.cells * 0.5f) * cell_.width;
        aroundY_ = (c.row + 0.5f) * cell_.height;
    } else if(!composing && visual.CursorDrawn()) {
        around_ = true;
        aroundX_ = visual.CursorDrawX() + cursorW * 0.5f;
        aroundY_ = visual.CursorDrawY() + cell_.height * 0.5f;
    }
    if(!composing && visual.CursorDrawn()) {
        float cx = std::floor(visual.CursorDrawX() + 0.5f), cy = std::floor(visual.CursorDrawY() + 0.5f);
        float insetX = visual.CursorLarge() ? 0.0f : smallInsetX;
        float insetY = visual.CursorLarge() ? 0.0f : smallInsetY;
        brush_->SetColor(ToColor(cursorColor, cursorIntensity));
        brush_->SetOpacity(1.0f);
        dc_->FillRectangle(D2D1::RectF(cx + insetX, cy + insetY, cx + cursorW - insetX, cy + cursorH - insetY),
                           brush_);
    }
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);

    dc_->EndDraw();
    dc_->SetTarget(nullptr);   // 後処理で scene をシェーダーから読むので、描画先から外す
}

// 画面いっぱいの1回の描画。src を読んで target に描く(additive なら描き先に足す)
void Renderer::FullscreenPass(ID3D11PixelShader* ps, ID3D11RenderTargetView* target, int width, int height,
                              ID3D11ShaderResourceView* src, int srcWidth, int srcHeight,
                              ID3D11ShaderResourceView* src2, bool additive,
                              ID3D11ShaderResourceView* src3) {
    PostParams p{};
    p.texelX = 1.0f / srcWidth;
    p.texelY = 1.0f / srcHeight;
    p.threshold = bloomThreshold;
    p.knee = bloomKnee;
    p.intensity = bloomIntensity;
    // ゴーストは明るい部分を拡大・縮小して写したものなので、光の量は光源の面積に比例する。
    // 光源(カーソル・花火・ベルの玉)は文字の大きさに比例するので、倍率 s の 2 乗で割って光の量を保つ
    // (ゴーストは大きく、そのぶん薄くなる)
    p.flareIntensity = flareIntensity * std::pow(cell_.Scale(), -flareAreaExponent);
    p.ghostDispersal = flareGhostDispersal;
    p.haloWidth = flareHaloWidth;
    p.chroma = flareChroma;
    p.aspect = (float)width_ / (float)height_;
    // 画面の明るさの設定は光の強さとして、ブルームの元を取り出す前と合成でかける。
    // 露出の測りの段を作るときだけ 1(passLightScale_)。目の慣れ(露出)とは別に効く
    p.exposure = exposure_ * gain_;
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
    ID3D11ShaderResourceView* views[3] = {src, src2, src3};
    d3d_->PSSetShaderResources(0, 3, views);
    d3d_->Draw(3, 0);
    // 次の描画で、いま描いたテクスチャを読めるように外しておく
    ID3D11ShaderResourceView* none[3] = {nullptr, nullptr, nullptr};
    d3d_->PSSetShaderResources(0, 3, none);
    ID3D11RenderTargetView* noTarget = nullptr;
    d3d_->OMSetRenderTargets(1, &noTarget, nullptr);
}

// 露出(目の慣れ): 明るい部分の量を測り、明るい効果が出ている間は全体を暗くする。
// 測りは GPU で 1×1 に縮め、数フレーム前の値を待たずに読む(読める写しが無ければ前の値のまま)。
// 暗くなるのは一瞬、戻るのは 0.2 秒ほど(kRecoverSeconds)。時間はアニメーションの時間
// (exposureTimeScale。スローの間は目の慣れもゆっくり)
void Renderer::MeasureExposure() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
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
    exposureTarget_ = std::max(kMinExposure, 1.0f / (1.0f + exposureStrength * std::sqrt(measured_)));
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
    extract(bloom_);
    effectChain_ = bloom_;
    if(toneBrightness != 1.0f) {
        passLightScale_ = 1.0f;
        extract(effect_);
        passLightScale_ = -1.0f;
        effectChain_ = effect_;
    }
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
    FullscreenPass(compositePs_, backBuffer_, width_, height_,
                   scene_.srv, scene_.width, scene_.height, bloom_[0].srv, false,
                   flareIntensity > 0.0f ? flare_.srv : nullptr);
}

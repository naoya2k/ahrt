#include "renderer.h"
#include "unicode.h"
#include <d3dcompiler.h>

template<class T> static void SafeRelease(T*& p) {
    if(p) p->Release();
    p = nullptr;
}

// COLORREF に明るさの倍率をかけた色。倍率が 1 を超えると HDR の明るさ(1.0 超え)になる
static D2D1_COLOR_F ToColor(COLORREF c, float intensity = 1.0f) {
    return D2D1::ColorF(GetRValue(c) / 255.0f * intensity, GetGValue(c) / 255.0f * intensity,
                        GetBValue(c) / 255.0f * intensity, 1.0f);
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
    float2 pad;
};

struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

V FullscreenVS(uint id : SV_VertexID) {
    V o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2 - 1, 1 - uv.y * 2, 0, 1);
    return o;
}

float3 Box4(float2 uv) {
    float3 s = src.Sample(linearClamp, uv + float2(-texel.x, -texel.y)).rgb
             + src.Sample(linearClamp, uv + float2( texel.x, -texel.y)).rgb
             + src.Sample(linearClamp, uv + float2(-texel.x,  texel.y)).rgb
             + src.Sample(linearClamp, uv + float2( texel.x,  texel.y)).rgb;
    return s * 0.25;
}

float4 PrefilterPS(V i) : SV_Target {
    float3 c = Box4(i.uv);
    float bright = max(c.r, max(c.g, c.b));
    float soft = clamp(bright - threshold + knee, 0, 2 * knee);
    soft = soft * soft / (4 * knee + 1e-5);
    float contribution = max(soft, bright - threshold) / max(bright, 1e-5);
    return float4(c * contribution, 1);
}

float4 DownsamplePS(V i) : SV_Target {
    return float4(Box4(i.uv), 1);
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

float4 CompositePS(V i) : SV_Target {
    float3 c = src.Sample(linearClamp, i.uv).rgb + extra.Sample(linearClamp, i.uv).rgb * intensity
             + flare.Sample(linearClamp, i.uv).rgb * flareIntensity;
    return float4(SoftClip(max(c, 0)), 1);
}
)";

// 後処理のシェーダーへ渡す値(16バイト単位にそろえる)
struct PostParams {
    float texelX, texelY, threshold, knee;
    float intensity, flareIntensity, ghostDispersal, haloWidth;
    float chroma, aspect, pad0, pad1;
};

// ---------------------------------------------------------------------------
// 準備・後始末
// ---------------------------------------------------------------------------
bool Renderer::Init(HWND hwnd) {
    hwnd_ = hwnd;
    QueryPerformanceFrequency(&frequency_);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    width_ = std::max(1L, rc.right);
    height_ = std::max(1L, rc.bottom);

    if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                                reinterpret_cast<void**>(&factory_)))) return false;
    if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(&dwrite_)))) return false;

    // GDI 版と同じ行の高さ(px)になる大きさで、フォントの種類ごとに書式を作る。
    // 半角は kFontHeight、全角・記号は2セル幅に収まる kWideFontHeight
    struct { FontKind kind; const wchar_t* family; float height; } fonts[] = {
        {Narrow, kNarrowFontName, (float)kFontHeight},
        {Wide,   kWideFontName,   (float)kWideFontHeight},
        {Symbol, kSymbolFontName, (float)kWideFontHeight},
    };
    for(auto& f : fonts) {
        IDWriteTextFormat* format = nullptr;
        if(FAILED(dwrite_->CreateTextFormat(f.family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                EmSizeForHeight(f.family, f.height), L"ja-jp", &format))) return false;
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);         // セルの横の真ん中
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        formats_[f.kind] = format;
    }

    // 半角フォントのベースライン(セルの上端から)。全部の文字をこのベースラインにそろえる
    IDWriteTextLayout* probe = nullptr;
    if(FAILED(dwrite_->CreateTextLayout(L"M", 1, formats_[Narrow], (float)kCellWidth,
                                        (float)kCellHeight, &probe))) return false;
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    probe->GetLineMetrics(&line, 1, &lines);
    baseline_ = line.baseline;
    probe->Release();

    return CreateDevice() && CompileShaders() && CreateSizeDependent();
}

void Renderer::Release() {
    for(auto& kv : shapes_) SafeRelease(kv.second.layout);
    shapes_.clear();
    ReleaseSizeDependent();
    SafeRelease(fullscreenVs_);
    SafeRelease(prefilterPs_);
    SafeRelease(downsamplePs_);
    SafeRelease(upsamplePs_);
    SafeRelease(maxDownPs_);
    SafeRelease(flarePs_);
    SafeRelease(compositePs_);
    SafeRelease(linear_);
    SafeRelease(additiveBlend_);
    SafeRelease(params_);
    SafeRelease(brush_);
    SafeRelease(dc_);
    SafeRelease(d2dDevice_);
    if(frameWait_) CloseHandle(frameWait_);
    frameWait_ = nullptr;
    SafeRelease(swapChain_);
    if(d3d_) d3d_->ClearState();
    SafeRelease(d3d_);
    SafeRelease(device_);
    for(auto& f : formats_) SafeRelease(f);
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
         pixel("FlarePS", &flarePs_) &&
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
        if(!CreateRenderTexture(bloom_[i], w, h)) return false;
    }
    // レンズフレアは 1/4 の大きさで描く(ぼやけていてよい)。その元は 1/8(明るさの山を残した縮小)
    return CreateRenderTexture(flareSource_, bloom_[2].width, bloom_[2].height) &&
           CreateRenderTexture(flare_, bloom_[1].width, bloom_[1].height);
}

void Renderer::ReleaseSizeDependent() {
    if(dc_) dc_->SetTarget(nullptr);
    SafeRelease(sceneBitmap_);
    for(auto& level : bloom_) ReleaseRenderTexture(level);
    ReleaseRenderTexture(flare_);
    ReleaseRenderTexture(flareSource_);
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
float Renderer::EmSizeForHeight(const wchar_t* family, float height) {
    IDWriteFontCollection* collection = nullptr;
    float em = height * 0.8f;   // フォントが見つからないときのおおよその値
    if(SUCCEEDED(dwrite_->GetSystemFontCollection(&collection))) {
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

// 全角は2セル幅に収まるフォントで描く。絵文字・記号は記号のフォント
Renderer::FontKind Renderer::KindOf(char32_t ch, int cells) {
    if(cells != 2) return Narrow;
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
    float boxW = (float)(cells * kCellWidth), boxH = (float)kCellHeight;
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

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void Renderer::Draw(const TerminalScreen& screen, const VisualTerminal& visual,
                    const Selection& selection) {
    if(!swapChain_ || !sceneBitmap_) return;
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);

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
            dc_->FillRectangle(D2D1::RectF((float)(x * kCellWidth), (float)(y * kCellHeight),
                (float)((x + 1) * kCellWidth), (float)((y + 1) * kCellHeight)), brush_);
        }
    }

    // IME の変換中の文字列の並びと、その動き。動きは実時間でなめらかに追いかける
    //   ・カーソルより後ろの端末の文字(同じ論理行)を、変換中の文字列のぶんだけ押しのける
    //   ・細い下線は、文字が増えると右へ伸び、減ると縮む
    //   ・変換中の文節の背景と太い下線は、別の文節へ移るとき滑って移る(初めは文節の頭から広がる)
    //   ・太い下線の上を、ときどき光が左から右へ走る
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
        if(!wasComposing_) { compShift_ = 0; underlineEnd_ = 0; lastTotalCells_ = 0; fusePulse_ = 0; }
        if(hasTarget && !hadTarget_) { targetStart_ = targetEnd_ = targetFrom; glint_ = 0; }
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
        if(hasTarget) glint_ = std::fmod(glint_ + seconds / kGlintPeriod, 1.0f);
        // 読みの下線の先端(導火線の火): 文字が増えたら強く光り、時定数 0.15 秒で落ち着く。
        // 落ち着いた後も、ゆっくり(約 1.6 秒の周期で)明滅し続ける
        if(totalCells > lastTotalCells_) fuseKick_ = 1.0f;
        lastTotalCells_ = totalCells;
        fuseKick_ *= std::exp(-seconds / 0.15f);
        fusePulse_ = std::fmod(fusePulse_ + seconds, 1000.0f);
        compAnimating_ = true;   // 変換中は、先端の明滅か走る光が常に動いている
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
    visual.CollectGlyphs(list_);
    for(GlyphDraw d : list_) {
        if(d.look.alpha <= 0.0f) continue;
        const GlyphShape& shape = Shape(d.ch, d.cells);
        if(!shape.layout) continue;
        // 変換中は、カーソルより後ろの文字を押しのけて描く
        if(compShift_ > 0.0f) {
            float row = std::floor(d.y / kCellHeight + 0.5f), col = std::floor(d.x / kCellWidth + 0.5f);
            if(row >= shiftRowTop && row <= shiftRowBottom && row * columns + col >= shiftFrom) {
                float newCol, newRow;
                ShiftCell(col, row, compShift_, columns, newCol, newRow);
                d.x += (newCol - col) * kCellWidth;
                d.y += (newRow - row) * kCellHeight;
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
        if(scale != 1.0f) {
            dc_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale,
                D2D1::Point2F(d.x + shape.inkCX, d.y + shape.inkCY)));
        } else {
            dc_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        dc_->DrawTextLayout(D2D1::Point2F(d.x, d.y + shape.originY), shape.layout, brush_,
                            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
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
            dc_->FillEllipse(D2D1::Ellipse(c, p.radius * 3.0f, p.radius * 3.0f), brush_);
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
            brush_->SetColor(ToColor(RGB(170, 200, 255), 3.0f));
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
            brush_->SetColor(ToColor(RGB(255, 255, 255), bell.intensity));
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
        brush_->SetColor(ToColor(RGB(150, 170, 220)));
        brush_->SetOpacity(0.15f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, 0, (float)width_, h), brush_);
        brush_->SetOpacity(0.7f);
        dc_->FillRectangle(D2D1::RectF((float)width_ - 5, top, (float)width_, std::min(h, bottom)), brush_);
    }

    // カーソルの大きさ。縦はセルの上端から、下の kCursorBottomCut px を削る(行間のぶん下へはみ出して見えないように)
    const float kCursorBottomCut = 2.0f;   // 8×22 のセルで 8×20
    const float cursorH = kCellHeight - kCursorBottomCut;
    const COLORREF cursorColor = imeOn ? kImeCursorColor : kSelectionBg;

    // IME の変換中の文字列(on-the-spot): カーソルの位置から重ねる(後ろの端末の文字は押しのけてある)。
    // 文節ごとに細い下線を引き、文節の境目は下線を 1px 空ける。変換中の文節は背景を範囲選択の色にし、
    // 太い下線を引く。動きは上で計算したもの
    if(composing) {
        const size_t n = comp.text.size();
        const float cw = (float)kCellWidth, ch = (float)kCellHeight;
        brush_->SetOpacity(1.0f);
        brush_->SetColor(ToColor(kDefaultBg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = c.col * cw, y = c.row * ch;
            dc_->FillRectangle(D2D1::RectF(x, y, x + c.cells * cw, y + ch), brush_);
        }
        if(hasTarget) {
            brush_->SetColor(ToColor(kSelectionBg));
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float, float) {
                    dc_->FillRectangle(D2D1::RectF(c0 * cw, row * ch, c1 * cw, (row + 1) * ch), brush_);
                });
        } else {
            // 変換前(読みを打っている間)のカーソル: 文字の後ろに背景として敷く(加算で重ねると、
            // 白い文字が明るくなりすぎて読めなくなる)。変換中は文節の背景が位置を示すので出さない
            const CompositionCell& c = compCells_[std::clamp(comp.caret, 0, (int)n)];
            float cx = c.col * cw, cy = c.row * ch, w = c.cells * cw;
            float insetX = visual.CursorLarge() ? 0.0f : 1.0f, insetY = visual.CursorLarge() ? 0.0f : 3.0f;
            brush_->SetColor(ToColor(cursorColor, cursorIntensity));
            dc_->FillRectangle(D2D1::RectF(cx + insetX, cy + insetY, cx + w - insetX, cy + cursorH - insetY), brush_);
        }
        brush_->SetColor(ToColor(kDefaultFg));
        for(size_t i = 0; i < n; ++i) {
            const CompositionCell& c = compCells_[i];
            float x = (float)(c.col * kCellWidth), y = (float)(c.row * kCellHeight);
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
        // 読みを打っている間(変換前)は、下線を導火線に見立て、先端に火を灯す: 先端ほど明るく(HDR)、
        // 後ろへ尾を引いて薄れる。文字を打つと強く光り、伸びる先端について走る
        const float lineBottom = ch - 2.0f;
        const float headPx = underlineEnd_ * cw;
        const float fuseGlow = hasTarget ? 0.0f
            : 0.9f + 0.5f * std::sin(fusePulse_ * 6.2831853f / 1.6f) + 3.5f * fuseKick_;
        const float fuseTail = 10.0f + 14.0f * fuseKick_;   // 尾の長さ(px)。打った直後は長い
        float clauseFrom = 0, u = 0;
        for(size_t i = 0; i < n; ++i) {
            u += compCells_[i].cells;
            if(i + 1 < n && !comp.clauseStart[i + 1]) continue;
            float a = clauseFrom, b = u;   // 文節 [a, b)
            clauseFrom = u;
            ForEachCompositionPiece(compCells_, n, a, std::min(b, underlineEnd_),
                [&](float c0, float c1, int row, float s, float e) {
                    float left = c0 * cw + (s <= a ? 1.0f : 0.0f);
                    float right = c1 * cw - (e >= b ? 1.0f : 0.0f);
                    if(right <= left) return;
                    float top = row * ch + lineBottom - 1.0f;
                    if(fuseGlow <= 0.0f) {
                        dc_->FillRectangle(D2D1::RectF(left, top, right, top + 1.0f), brush_);
                        return;
                    }
                    // 先端からの距離で明るさを変えるため、2px の細切れで描く
                    for(float x = left; x < right; x += 2.0f) {
                        float along = s * cw + (x - c0 * cw) + 1.0f;
                        float behind = std::max(0.0f, headPx - along);
                        float glow = fuseGlow * std::exp(-behind / fuseTail);
                        brush_->SetColor(ToColor(kDefaultFg, 1.0f + glow));
                        dc_->FillRectangle(D2D1::RectF(x, top, std::min(x + 2.0f, right), top + 1.0f), brush_);
                    }
                });
        }
        brush_->SetColor(ToColor(kDefaultFg));
        // 火の芯: 先端に小さな明るい点を加算で重ね、ブルームで丸い光にする
        if(fuseGlow > 0.0f && underlineEnd_ > 0.0f) {
            float headCol = 0, headRow = 0;
            bool found = false;
            ForEachCompositionPiece(compCells_, n, std::max(0.0f, underlineEnd_ - 0.01f), underlineEnd_,
                [&](float, float c1, int row, float, float) { headCol = c1; headRow = (float)row; found = true; });
            if(found) {
                float hx = headCol * cw - 1.0f, hy = headRow * ch + lineBottom - 0.5f;
                dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
                brush_->SetColor(ToColor(RGB(255, 200, 140), 1.2f + 2.0f * fuseGlow));
                brush_->SetOpacity(0.35f);
                dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(hx, hy), 3.0f, 2.0f), brush_);
                brush_->SetOpacity(1.0f);
                dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(hx, hy), 1.2f, 1.0f), brush_);
                dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
                brush_->SetColor(ToColor(kDefaultFg));
            }
        }
        // 太い下線(変換中の文節): 2px の細切れで描き、走る光のところだけ明るく(HDR で少し光る)する。
        // 光は周期の前半 60% で左から右へ抜け、残りは休む
        if(hasTarget) {
            const float glintWidth = 10.0f;
            float spanPx = (targetEnd_ - targetStart_) * cw;
            float phase = glint_ / 0.6f;
            float glintAt = phase < 1.0f ? -glintWidth + phase * (spanPx + 2 * glintWidth) : -1e6f;
            ForEachCompositionPiece(compCells_, n, targetStart_, targetEnd_,
                [&](float c0, float c1, int row, float s, float) {
                    float x0 = c0 * cw, x1 = c1 * cw, top = row * ch + lineBottom - 2.0f;
                    for(float x = x0; x < x1; x += 2.0f) {
                        float along = (s - targetStart_) * cw + (x - x0) + 1.0f;
                        float d = (along - glintAt) / glintWidth;
                        brush_->SetColor(ToColor(kDefaultFg, 1.0f + 2.2f * std::exp(-d * d)));
                        dc_->FillRectangle(D2D1::RectF(x, top, std::min(x + 2.0f, x1), top + 2.0f), brush_);
                    }
                });
        }
    }

    // カーソル(ブロック): 範囲選択の背景のような色の矩形を、文字の上に加算合成で重ねる。
    // 文字を反転させず、下の文字はそのまま透けて(明るくなって)見える。
    // 明滅は、セルいっぱいの大きな矩形と、少し小さな矩形の交互。
    // IME で文字を作るモード(ひらがななど)の間は、暖かい色にする。
    // 変換中は、上で文字の後ろに描いたので、ここでは描かない
    dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    float cursorW = (float)(visual.CursorCells() * kCellWidth);
    // 影のカーソル: 落ち着き待ちの間、いまのカーソル位置に薄く出す
    if(!composing && visual.GhostAlpha() > 0.0f) {
        float gx = std::floor(visual.GhostDrawX() + 0.5f), gy = std::floor(visual.GhostDrawY() + 0.5f);
        brush_->SetColor(ToColor(cursorColor, cursorIntensity));
        brush_->SetOpacity(std::clamp(visual.GhostAlpha(), 0.0f, 1.0f));
        dc_->FillRectangle(D2D1::RectF(gx, gy, gx + kCellWidth, gy + cursorH), brush_);
    }
    if(!composing && visual.CursorDrawn()) {
        float cx = std::floor(visual.CursorDrawX() + 0.5f), cy = std::floor(visual.CursorDrawY() + 0.5f);
        // 小さな矩形: 大きな矩形より左右 1px、上下 3px 内側
        float insetX = visual.CursorLarge() ? 0.0f : 1.0f, insetY = visual.CursorLarge() ? 0.0f : 3.0f;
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
    p.flareIntensity = flareIntensity;
    p.ghostDispersal = flareGhostDispersal;
    p.haloWidth = flareHaloWidth;
    p.chroma = flareChroma;
    p.aspect = (float)width_ / (float)height_;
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

// ブルーム: 明るい部分を取り出して縮小を重ね、テントで拡大しながら足し戻し、元の絵に足す
void Renderer::PostProcess() {
    d3d_->IASetInputLayout(nullptr);
    d3d_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d3d_->VSSetShader(fullscreenVs_, nullptr, 0);
    d3d_->PSSetSamplers(0, 1, &linear_);
    d3d_->PSSetConstantBuffers(0, 1, &params_);

    FullscreenPass(prefilterPs_, bloom_[0].rtv, bloom_[0].width, bloom_[0].height,
                   scene_.srv, scene_.width, scene_.height);
    for(int i = 1; i < kBloomLevels; ++i)
        FullscreenPass(downsamplePs_, bloom_[i].rtv, bloom_[i].width, bloom_[i].height,
                       bloom_[i - 1].srv, bloom_[i - 1].width, bloom_[i - 1].height);
    // レンズフレア: 1/2 の明るい部分(足し戻す前)から明るさの山を残して 1/8 に縮め、それから作る
    if(flareIntensity > 0.0f) {
        FullscreenPass(maxDownPs_, flareSource_.rtv, flareSource_.width, flareSource_.height,
                       bloom_[0].srv, bloom_[0].width, bloom_[0].height);
        FullscreenPass(flarePs_, flare_.rtv, flare_.width, flare_.height,
                       flareSource_.srv, flareSource_.width, flareSource_.height);
    }
    for(int i = kBloomLevels - 2; i >= 0; --i)
        FullscreenPass(upsamplePs_, bloom_[i].rtv, bloom_[i].width, bloom_[i].height,
                       bloom_[i + 1].srv, bloom_[i + 1].width, bloom_[i + 1].height, nullptr, true);
    FullscreenPass(compositePs_, backBuffer_, width_, height_,
                   scene_.srv, scene_.width, scene_.height, bloom_[0].srv, false,
                   flareIntensity > 0.0f ? flare_.srv : nullptr);
}

// SPDX-License-Identifier: Apache-2.0
// hdrprobe.cpp — 画面の明るさを nit で測る(HDR の確かめ用。AHRT の本体には入らない)
//
// Windows のデスクトップ複製(IDXGIOutput5::DuplicateOutput1)で、画面を FP16(scRGB: 光の量。1.0 = 80 nit)の
// まま読み取り、指定した範囲の明るさを数える。ふつうのキャプチャは HDR を SDR に落として白で頭打ちにするが、
// これは画面に出ている値そのものを読む。
//
//   hdrprobe <x> <y> <幅> <高さ> [--bmp 出力.bmp] [--scale nit]
//   hdrprobe --window <タイトルの一部> [--bmp 出力.bmp] [--scale nit]   窓の中身(クライアント領域)を測る
//   hdrprobe --file <画像.jxr> [<x> <y> <幅> <高さ>] [--bmp ...]        HDR の画像(Xbox Game Bar の Win+Alt+PrtScn)を測る
//
// 出力: 範囲の明るさ(輝度)の最大・分位、色ごとの最大、白(--white、既定は 240 nit)を超えた画素の数、
// 行ごとの最大の明るさ。--bmp を付けると、明るさを色で表した絵を書く(白までは灰色の濃淡、白より明るい所は
// 黄 → 赤 → 紫。--scale の nit で紫になる)
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

template <class T> static void SafeRelease(T*& p) { if(p) { p->Release(); p = nullptr; } }

static float HalfToFloat(uint16_t h) {
    uint32_t sign = (h & 0x8000u) << 16, exp = (h >> 10) & 0x1f, mant = h & 0x3ff;
    uint32_t bits;
    if(exp == 0) {
        if(mant == 0) bits = sign;
        else {   // 非正規化数
            exp = 127 - 15 + 1;
            while(!(mant & 0x400)) { mant <<= 1; --exp; }
            mant &= 0x3ff;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if(exp == 31) bits = sign | 0x7f800000u | (mant << 13);
    else bits = sign | ((exp - 15 + 127) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

struct FindWindowData { std::wstring part; HWND found = nullptr; };
static BOOL CALLBACK FindByTitle(HWND hwnd, LPARAM lp) {
    auto* d = reinterpret_cast<FindWindowData*>(lp);
    if(!IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[512];
    GetWindowTextW(hwnd, title, 512);
    if(wcsstr(title, d->part.c_str())) { d->found = hwnd; return FALSE; }
    return TRUE;
}

static void WriteBmp(const char* path, int w, int h, const std::vector<uint8_t>& rgb) {
    FILE* f = std::fopen(path, "wb");
    if(!f) { std::fprintf(stderr, "書けません: %s\n", path); return; }
    int stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    fh.bfType = 0x4d42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + stride * h;
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = -h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    std::fwrite(&fh, sizeof(fh), 1, f);
    std::fwrite(&ih, sizeof(ih), 1, f);
    std::vector<uint8_t> row(stride, 0);
    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {   // BMP は BGR の順
            row[x * 3 + 0] = rgb[(y * w + x) * 3 + 2];
            row[x * 3 + 1] = rgb[(y * w + x) * 3 + 1];
            row[x * 3 + 2] = rgb[(y * w + x) * 3 + 0];
        }
        std::fwrite(row.data(), stride, 1, f);
    }
    std::fclose(f);
}

// 明るさ(nit。R, G, B の順に並べたもの)を数えて書き出す。bmp が空でなければ、明るさを色で表した絵も書く
static void Analyze(const std::vector<float>& px, int w, int h, float white, float scale, const std::string& bmp) {
    std::vector<float> lum((size_t)w * h);
    float maxR = 0, maxG = 0, maxB = 0, maxL = 0;
    int maxX = 0, maxY = 0, over = 0;
    std::vector<float> rowMax(h, 0.0f);
    std::vector<uint8_t> rgb(bmp.empty() ? 0 : (size_t)w * h * 3);
    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {
            const float* c = &px[((size_t)y * w + x) * 3];
            float r = c[0], g = c[1], b = c[2];
            float l = std::max(0.0f, 0.2126f * r + 0.7152f * g + 0.0722f * b);
            lum[(size_t)y * w + x] = l;
            maxR = std::max(maxR, r);
            maxG = std::max(maxG, g);
            maxB = std::max(maxB, b);
            if(l > maxL) { maxL = l; maxX = x; maxY = y; }
            if(std::max({r, g, b}) > white) ++over;
            rowMax[y] = std::max(rowMax[y], l);
            if(!rgb.empty()) {
                uint8_t* p = &rgb[((size_t)y * w + x) * 3];
                float m = std::max({r, g, b});
                if(m <= white) {   // 白まで: 明るさの灰色(ガンマをかけて見やすく)
                    uint8_t v = (uint8_t)(200.0f * std::pow(std::max(0.0f, l) / white, 1 / 2.2f));
                    p[0] = p[1] = p[2] = v;
                } else {           // 白より明るい: 黄 → 赤 → 紫
                    float t = std::clamp((m - white) / std::max(1.0f, scale - white), 0.0f, 1.0f);
                    if(t < 0.5f) { p[0] = 255; p[1] = (uint8_t)(255 * (1 - t * 2)); p[2] = 0; }
                    else { p[0] = 255; p[1] = 0; p[2] = (uint8_t)(255 * (t * 2 - 1)); }
                }
            }
        }
    }
    std::vector<float> sorted = lum;
    std::sort(sorted.begin(), sorted.end());
    auto pct = [&](double q) { return sorted[std::min(sorted.size() - 1, (size_t)(q * (sorted.size() - 1)))]; };
    std::printf("輝度 nit: 最大 %.0f(%d,%d) 99.9%% %.0f 99%% %.0f 90%% %.0f 中央 %.1f\n", maxL, maxX, maxY, pct(0.999),
                pct(0.99), pct(0.9), pct(0.5));
    std::printf("色ごとの最大 nit: R %.0f G %.0f B %.0f\n", maxR, maxG, maxB);
    std::printf("白(%.0f nit)を超えた画素: %d / %d\n", white, over, w * h);
    std::printf("行ごとの最大の輝度 nit(16 行ずつ):\n");
    for(int y = 0; y < h; y += 16) {
        float m = 0;
        for(int k = y; k < std::min(h, y + 16); ++k) m = std::max(m, rowMax[k]);
        std::printf("  %4d: %6.0f\n", y, m);
    }
    if(!bmp.empty()) WriteBmp(bmp.c_str(), w, h, rgb);
}

// HDR の画像ファイル(Xbox Game Bar の .jxr など)を、光の量(scRGB の FP16)で読む。nit の R, G, B を返す
static bool LoadImageNits(const wchar_t* path, std::vector<float>& px, int& w, int& h) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* wic = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* converted = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         __uuidof(IWICImagingFactory), (void**)&wic)) &&
              SUCCEEDED(wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                       &decoder)) &&
              SUCCEEDED(decoder->GetFrame(0, &frame)) &&
              SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat64bppRGBAHalf, frame, &converted));
    if(ok) {
        WICPixelFormatGUID original{};
        frame->GetPixelFormat(&original);
        UINT uw = 0, uh = 0;
        converted->GetSize(&uw, &uh);
        w = (int)uw;
        h = (int)uh;
        std::vector<uint16_t> raw((size_t)w * h * 4);
        ok = SUCCEEDED(converted->CopyPixels(nullptr, w * 8, (UINT)(raw.size() * 2), (BYTE*)raw.data()));
        px.resize((size_t)w * h * 3);
        for(size_t i = 0; i < (size_t)w * h; ++i)
            for(int k = 0; k < 3; ++k) px[i * 3 + k] = HalfToFloat(raw[i * 4 + k]) * 80.0f;
        std::printf("画像: %ls  %dx%d  %s\n", path, w, h,
                    IsEqualGUID(original, GUID_WICPixelFormat64bppRGBAHalf) ||
                    IsEqualGUID(original, GUID_WICPixelFormat64bppRGBHalf) ? "FP16(scRGB)" : "FP16 以外から直した");
    }
    SafeRelease(converted);
    SafeRelease(frame);
    SafeRelease(decoder);
    SafeRelease(wic);
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RECT area{};
    bool haveArea = false;
    std::string bmp;
    std::wstring file;
    float scale = 1000.0f, white = 240.0f;
    for(int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if(a == L"--window" && i + 1 < argc) {
            FindWindowData d;
            d.part = argv[++i];
            EnumWindows(FindByTitle, (LPARAM)&d);
            if(!d.found) { std::fprintf(stderr, "窓が見つかりません\n"); return 1; }
            RECT c;
            GetClientRect(d.found, &c);
            POINT tl{0, 0};
            ClientToScreen(d.found, &tl);
            area = {tl.x, tl.y, tl.x + c.right, tl.y + c.bottom};
            haveArea = true;
        } else if(a == L"--file" && i + 1 < argc) {
            file = argv[++i];
        } else if(a == L"--bmp" && i + 1 < argc) {
            std::wstring p = argv[++i];
            bmp.assign(p.begin(), p.end());
        } else if(a == L"--scale" && i + 1 < argc) scale = (float)_wtof(argv[++i]);
        else if(a == L"--white" && i + 1 < argc) white = (float)_wtof(argv[++i]);
        else if(i + 3 < argc && iswdigit(a[0])) {
            int x = _wtoi(argv[i]), y = _wtoi(argv[i + 1]), w = _wtoi(argv[i + 2]), h = _wtoi(argv[i + 3]);
            area = {x, y, x + w, y + h};
            haveArea = true;
            i += 3;
        }
    }
    if(!file.empty()) {   // 画像ファイルを測る。範囲を付けたら、その部分だけ
        std::vector<float> px;
        int w = 0, h = 0;
        if(!LoadImageNits(file.c_str(), px, w, h)) { std::fprintf(stderr, "画像を読めません\n"); return 1; }
        if(haveArea) {
            int x0 = std::clamp((int)area.left, 0, w), y0 = std::clamp((int)area.top, 0, h);
            int x1 = std::clamp((int)area.right, x0, w), y1 = std::clamp((int)area.bottom, y0, h);
            std::vector<float> cut((size_t)(x1 - x0) * (y1 - y0) * 3);
            for(int y = y0; y < y1; ++y)
                std::copy(&px[((size_t)y * w + x0) * 3], &px[((size_t)y * w + x1) * 3], &cut[((size_t)(y - y0) * (x1 - x0)) * 3]);
            px.swap(cut);
            w = x1 - x0;
            h = y1 - y0;
            std::printf("範囲: %d,%d %dx%d\n", x0, y0, w, h);
        }
        Analyze(px, w, h, white, scale, bmp);
        return 0;
    }
    if(!haveArea) {
        std::fprintf(stderr, "使い方: hdrprobe <x> <y> <幅> <高さ> | --window <タイトルの一部> | --file <画像.jxr> [<x> <y> <幅> <高さ>]  [--bmp 出力.bmp] [--scale nit] [--white nit]\n");
        return 1;
    }

    // 範囲の中心がある画面と、その GPU を探す
    IDXGIFactory1* factory = nullptr;
    if(FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory))) return 1;
    POINT center{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput* output = nullptr;
    DXGI_OUTPUT_DESC1 desc{};
    for(UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        IDXGIOutput* o = nullptr;
        for(UINT k = 0; adapter->EnumOutputs(k, &o) != DXGI_ERROR_NOT_FOUND; ++k) {
            IDXGIOutput6* o6 = nullptr;
            if(SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput6), (void**)&o6)) && SUCCEEDED(o6->GetDesc1(&desc)) &&
               PtInRect(&desc.DesktopCoordinates, center)) {
                output = o;
                o6->Release();
                break;
            }
            SafeRelease(o6);
            o->Release();
        }
        if(!output) SafeRelease(adapter);
    }
    if(!output) { std::fprintf(stderr, "画面が見つかりません\n"); return 1; }
    const bool hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    std::printf("画面: %ls  %s  最大 %.0f nit(申告)\n", desc.DeviceName, hdr ? "HDR" : "SDR", desc.MaxLuminance);

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    if(FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                nullptr, &context))) { std::fprintf(stderr, "D3D11 を作れません\n"); return 1; }
    IDXGIOutput5* output5 = nullptr;
    IDXGIOutputDuplication* dup = nullptr;
    DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT};
    if(FAILED(output->QueryInterface(__uuidof(IDXGIOutput5), (void**)&output5)) ||
       FAILED(output5->DuplicateOutput1(device, 0, 1, formats, &dup))) {
        std::fprintf(stderr, "デスクトップ複製を始められません\n");
        return 1;
    }
    DXGI_OUTDUPL_FRAME_INFO info{};
    IDXGIResource* resource = nullptr;
    HRESULT hr = E_FAIL;
    // 絵の入ったフレーム(LastPresentTime が 0 でないもの)が来るまで待つ。最初のフレームは、
    // マウスの動きだけで絵が空のことがある。画面のどこかが描き変わると来る(最大 10 秒)
    for(int tries = 0; tries < 40; ++tries) {
        hr = dup->AcquireNextFrame(250, &info, &resource);
        if(hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if(FAILED(hr)) break;
        if(info.LastPresentTime.QuadPart != 0) break;
        SafeRelease(resource);
        dup->ReleaseFrame();
        hr = E_PENDING;
    }
    if(FAILED(hr)) { std::fprintf(stderr, "画面を読めません (0x%08lx)\n", (unsigned long)hr); return 1; }
    ID3D11Texture2D* frame = nullptr;
    resource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&frame);
    D3D11_TEXTURE2D_DESC fd;
    frame->GetDesc(&fd);
    // 範囲を、画面の中の座標に直して切り取る
    int x0 = std::max(0L, area.left - desc.DesktopCoordinates.left);
    int y0 = std::max(0L, area.top - desc.DesktopCoordinates.top);
    int x1 = std::min((long)fd.Width, area.right - desc.DesktopCoordinates.left);
    int y1 = std::min((long)fd.Height, area.bottom - desc.DesktopCoordinates.top);
    int w = x1 - x0, h = y1 - y0;
    if(w <= 0 || h <= 0) { std::fprintf(stderr, "範囲が画面の外です\n"); return 1; }
    D3D11_TEXTURE2D_DESC sd = fd;
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    device->CreateTexture2D(&sd, nullptr, &staging);
    D3D11_BOX box{(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
    context->CopySubresourceRegion(staging, 0, 0, 0, 0, frame, 0, &box);
    dup->ReleaseFrame();
    D3D11_MAPPED_SUBRESOURCE map;
    if(FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) { std::fprintf(stderr, "読めません\n"); return 1; }

    std::vector<float> px((size_t)w * h * 3);
    for(int y = 0; y < h; ++y) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(map.pData) + y * map.RowPitch);
        for(int x = 0; x < w; ++x)
            for(int k = 0; k < 3; ++k) px[((size_t)y * w + x) * 3 + k] = HalfToFloat(row[x * 4 + k]) * 80.0f;
    }
    context->Unmap(staging, 0);
    std::printf("範囲: %d,%d %dx%d(画面の中 %d,%d)\n", (int)area.left, (int)area.top, w, h, x0, y0);
    Analyze(px, w, h, white, scale, bmp);
    return 0;
}
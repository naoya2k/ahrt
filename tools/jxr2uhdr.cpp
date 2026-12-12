// SPDX-License-Identifier: Apache-2.0
// jxr2uhdr.cpp — HDR の JPEG XR(.jxr)を Ultra HDR JPEG(ゲインマップ付きの JPEG)に直す
//
// Windows の HDR のスクリーンショット(Xbox Game Bar の Win+Alt+PrtScn や、AHRT の Ctrl+Shift+F12)は .jxr で、
// 開けるソフトが少ない。Ultra HDR JPEG にすると、HDR に対応した表示(Chrome・Edge など)では HDR のまま、
// ほかでは SDR のふつうの JPEG として見える(GitHub の README などにそのまま貼れる)。
//
//   jxr2uhdr <入力.jxr> [出力.jpg | 出力.jxr] [--white <nit>] [--crop <x>,<y>,<幅>,<高さ>]
//
// 出力を省くと、入力の拡張子を -ultrahdr.jpg に替えた名前。出力の名前が .jxr で終われば、HDR のまま JPEG XR で書く
// (切り抜いた .jxr を作るとき)。
// --crop: 左上 (x, y) から 幅×高さ の画素だけを切り抜く(はみ出した分は絵の端で切る)。
// --white: SDR の白の明るさ(これより明るい所が HDR の部分になる)。省くと、主の画面の
// 「SDR コンテンツの明るさ」(撮った画面と違えば --white で渡す)
#include "../src/win32/win32.h"
#include "../src/win32/capture.h"
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// 主の画面の「SDR コンテンツの明るさ」(nit)。分からなければ 80
static float PrimarySdrWhiteNits() {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if(!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &info)) return 80.0f;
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
        if(wcscmp(source.viewGdiDeviceName, info.szDevice) != 0) continue;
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

// .jxr などを、scRGB の float の RGB に読む
static bool LoadLinear(const std::wstring& path, UINT& w, UINT& h, std::vector<float>& lin) {
    IWICImagingFactory* wic = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* converted = nullptr;
    std::vector<float> rgba;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         __uuidof(IWICImagingFactory), (void**)&wic)) &&
              SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                       WICDecodeMetadataCacheOnDemand, &decoder)) &&
              SUCCEEDED(decoder->GetFrame(0, &frame)) &&
              SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat128bppRGBAFloat, frame, &converted)) &&
              SUCCEEDED(converted->GetSize(&w, &h));
    if(ok) {
        rgba.resize((size_t)w * h * 4);
        ok = SUCCEEDED(converted->CopyPixels(nullptr, w * 16, (UINT)(rgba.size() * 4), (BYTE*)rgba.data()));
    }
    if(ok) {
        lin.resize((size_t)w * h * 3);
        for(size_t i = 0; i < (size_t)w * h; ++i)
            for(int k = 0; k < 3; ++k) lin[i * 3 + k] = std::max(0.0f, rgba[i * 4 + k]);
    }
    if(converted) converted->Release();
    if(frame) frame->Release();
    if(decoder) decoder->Release();
    if(wic) wic->Release();
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    std::wstring in, out;
    float whiteNits = 0;
    int cx = 0, cy = 0, cw = 0, ch = 0;
    bool crop = false;
    for(int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if(a == L"--white" && i + 1 < argc) whiteNits = (float)_wtof(argv[++i]);
        else if(a == L"--crop" && i + 1 < argc) {
            if(swscanf(argv[++i], L"%d,%d,%d,%d", &cx, &cy, &cw, &ch) != 4 || cw <= 0 || ch <= 0) {
                fprintf(stderr, "--crop needs x,y,width,height (for example --crop 100,50,640,480)\n");
                return 2;
            }
            crop = true;
        }
        else if(in.empty()) in = a;
        else if(out.empty()) out = a;
    }
    if(in.empty()) {
        fprintf(stderr, "usage: jxr2uhdr <input.jxr> [output.jpg | output.jxr] [--white <nit>] [--crop x,y,w,h]\n"
                        "  Converts an HDR JPEG XR (Game Bar / AHRT screenshot) to an Ultra HDR JPEG (gain map).\n"
                        "  An output name ending in .jxr writes HDR JPEG XR instead (e.g. to crop and keep it HDR).\n"
                        "  --white: SDR white level in nits (default: the primary display's SDR content brightness)\n"
                        "  --crop:  keep only the w x h pixels from (x, y)\n");
        return 2;
    }
    if(out.empty()) {
        size_t dot = in.find_last_of(L'.');
        size_t slash = in.find_last_of(L"\\/");
        out = (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) ? in.substr(0, dot) : in) +
              L"-ultrahdr.jpg";
    }
    const bool guessed = whiteNits <= 0;
    if(guessed) whiteNits = PrimarySdrWhiteNits();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    UINT w = 0, h = 0;
    std::vector<float> lin;
    if(!LoadLinear(in, w, h, lin)) {
        fwprintf(stderr, L"cannot read: %ls\n", in.c_str());
        return 1;
    }
    if(crop) {
        int x0 = std::clamp(cx, 0, (int)w), y0 = std::clamp(cy, 0, (int)h);
        int x1 = std::clamp(cx + cw, 0, (int)w), y1 = std::clamp(cy + ch, 0, (int)h);
        if(x1 <= x0 || y1 <= y0) {
            fprintf(stderr, "--crop is outside the image (%u x %u)\n", w, h);
            return 2;
        }
        std::vector<float> part((size_t)(x1 - x0) * (y1 - y0) * 3);
        for(int y = y0; y < y1; ++y)
            std::copy(&lin[((size_t)y * w + x0) * 3], &lin[((size_t)y * w + x1) * 3],
                      &part[(size_t)(y - y0) * (x1 - x0) * 3]);
        lin.swap(part);
        w = x1 - x0;
        h = y1 - y0;
    }
    float maxNits = 0;
    for(size_t i = 0; i < (size_t)w * h; ++i)
        maxNits = std::max(maxNits, (0.2126f * lin[i * 3] + 0.7152f * lin[i * 3 + 1] + 0.0722f * lin[i * 3 + 2]) * 80.0f);
    const bool jxr = out.size() >= 4 && _wcsicmp(out.c_str() + out.size() - 4, L".jxr") == 0;
    if(jxr ? !SaveJxrFromLinear(out, w, h, lin.data()) : !SaveUltraHdrFromLinear(out, w, h, lin.data(), whiteNits / 80.0f, 1.0f)) {
        fwprintf(stderr, L"cannot write: %ls\n", out.c_str());
        return 1;
    }
    fwprintf(stdout, L"%ls\n  %u x %u, SDR white %.0f nit%ls, brightest %.0f nit (%.2fx white)\n", out.c_str(), w, h,
             whiteNits, guessed ? L" (primary display; use --white to change)" : L"", maxNits,
             maxNits / whiteNits);
    CoUninitialize();
    return 0;
}

// SPDX-License-Identifier: Apache-2.0
// capture.cpp — 窓の絵(バックバッファ)をファイルに保存する
#include "win32.h"
#include "capture.h"
#include <wincodec.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

float HalfBitsToFloat(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000) << 16;
    uint32_t exp = (h >> 10) & 0x1f, mant = h & 0x3ff;
    uint32_t bits;
    if(exp == 0) {
        if(mant == 0) bits = sign;
        else {   // 非正規化数
            exp = 127 - 15 + 1;
            while(!(mant & 0x400)) { mant <<= 1; --exp; }
            bits = sign | (exp << 23) | ((mant & 0x3ff) << 13);
        }
    } else if(exp == 31) bits = sign | 0x7f800000 | (mant << 13);
    else bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

uint8_t EncodeSrgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)std::lround(s * 255.0f);
}

// WIC で 1 枚の絵を書く
bool SaveWic(const std::wstring& path, REFGUID container, WICPixelFormatGUID format, UINT w, UINT h, UINT stride,
             const void* data) {
    IWICImagingFactory* wic = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    WICPixelFormatGUID asked = format;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         __uuidof(IWICImagingFactory), (void**)&wic)) &&
              SUCCEEDED(wic->CreateStream(&stream)) &&
              SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(container, nullptr, &encoder)) &&
              SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) &&
              SUCCEEDED(frame->Initialize(props)) &&
              SUCCEEDED(frame->SetSize(w, h)) &&
              SUCCEEDED(frame->SetPixelFormat(&format)) &&
              IsEqualGUID(format, asked) &&   // 書き手がその形を受け付けなかった
              SUCCEEDED(frame->WritePixels(h, stride, stride * h, (BYTE*)data)) &&
              SUCCEEDED(frame->Commit()) &&
              SUCCEEDED(encoder->Commit());
    if(props) props->Release();
    if(frame) frame->Release();
    if(encoder) encoder->Release();
    if(stream) stream->Release();
    if(wic) wic->Release();
    if(!ok) DeleteFileW(path.c_str());
    return ok;
}

// WIC で JPEG をメモリに書く(画質 quality、色差は間引かない。gray なら 8 ビットの灰色)
bool EncodeJpeg(UINT w, UINT h, bool gray, UINT stride, const void* data, float quality, std::vector<uint8_t>& out) {
    IWICImagingFactory* wic = nullptr;
    IStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    WICPixelFormatGUID format = gray ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat24bppBGR;
    WICPixelFormatGUID asked = format;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         __uuidof(IWICImagingFactory), (void**)&wic)) &&
              SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
              SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(encoder->CreateNewFrame(&frame, &props));
    if(ok) {
        PROPBAG2 opt[2] = {};
        VARIANT val[2];
        VariantInit(&val[0]);
        VariantInit(&val[1]);
        opt[0].pstrName = (LPOLESTR)L"ImageQuality";
        val[0].vt = VT_R4;
        val[0].fltVal = quality;
        opt[1].pstrName = (LPOLESTR)L"JpegYCrCbSubsampling";
        val[1].vt = VT_UI1;
        val[1].bVal = WICJpegYCrCbSubsampling444;   // 色のついた細い文字がにじまないよう、色差を間引かない
        props->Write(gray ? 1 : 2, opt, val);
    }
    ok = ok && SUCCEEDED(frame->Initialize(props)) &&
         SUCCEEDED(frame->SetSize(w, h)) &&
         SUCCEEDED(frame->SetPixelFormat(&format)) &&
         IsEqualGUID(format, asked) &&
         SUCCEEDED(frame->WritePixels(h, stride, stride * h, (BYTE*)data)) &&
         SUCCEEDED(frame->Commit()) &&
         SUCCEEDED(encoder->Commit());
    if(ok) {
        HGLOBAL mem = nullptr;
        STATSTG st{};
        ok = SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) && SUCCEEDED(GetHGlobalFromStream(stream, &mem));
        if(ok) {
            const uint8_t* p = (const uint8_t*)GlobalLock(mem);
            out.assign(p, p + (size_t)st.cbSize.QuadPart);
            GlobalUnlock(mem);
        }
    }
    if(props) props->Release();
    if(frame) frame->Release();
    if(encoder) encoder->Release();
    if(stream) stream->Release();
    if(wic) wic->Release();
    return ok && out.size() > 4 && out[0] == 0xff && out[1] == 0xd8;
}

// JPEG の SOI(と、あれば JFIF の APP0)の後ろに、印(segments)を差し込む
std::vector<uint8_t> InsertSegments(const std::vector<uint8_t>& jpeg, const std::vector<uint8_t>& segments) {
    size_t at = 2;
    if(jpeg.size() > 6 && jpeg[2] == 0xff && jpeg[3] == 0xe0) at = 4 + ((size_t)jpeg[4] << 8 | jpeg[5]);
    std::vector<uint8_t> out(jpeg.begin(), jpeg.begin() + at);
    out.insert(out.end(), segments.begin(), segments.end());
    out.insert(out.end(), jpeg.begin() + at, jpeg.end());
    return out;
}

// APPn の印 1 つ(marker: 0xe1 など)
std::vector<uint8_t> Segment(uint8_t marker, const std::string& payload) {
    size_t len = payload.size() + 2;
    std::vector<uint8_t> s{0xff, marker, (uint8_t)(len >> 8), (uint8_t)len};
    s.insert(s.end(), payload.begin(), payload.end());
    return s;
}

std::string XmpPayload(const std::string& description) {
    return std::string("http://ns.adobe.com/xap/1.0/", 29) +   // 末尾の \0 も含める
           "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"AHRT\">"
           "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">" + description +
           "</rdf:RDF></x:xmpmeta>";
}

// Ultra HDR JPEG(ゲインマップ付きの JPEG。Adobe のゲインマップの XMP と、MPF で 2 枚をつなぐ)を書く。
// sdr: 基本の絵(sRGB の BGR)。gain: ゲインマップ(8 ビットの灰色。0〜255 が log2 で 0〜maxLog2 倍)
bool SaveUltraHdr(const std::wstring& path, UINT w, UINT h, const std::vector<uint8_t>& sdr,
                  const std::vector<uint8_t>& gain, float maxLog2) {
    std::vector<uint8_t> primary, map;
    if(!EncodeJpeg(w, h, false, w * 3, sdr.data(), 0.95f, primary) ||
       !EncodeJpeg(w, h, true, w, gain.data(), 0.9f, map)) return false;
    char buf[160];
    snprintf(buf, sizeof(buf), "%.5f", maxLog2);
    const std::string mx = buf;
    // ゲインマップの絵: 戻し方の値(オフセットは 0。基本の絵は色合いを保って縮めたものなので、倍率だけで戻る)
    std::vector<uint8_t> gainJpeg = InsertSegments(map, Segment(0xe1, XmpPayload(
        "<rdf:Description xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\" "
        "hdrgm:GainMapMin=\"0\" hdrgm:GainMapMax=\"" + mx + "\" hdrgm:Gamma=\"1\" "
        "hdrgm:OffsetSDR=\"0\" hdrgm:OffsetHDR=\"0\" hdrgm:HDRCapacityMin=\"0\" "
        "hdrgm:HDRCapacityMax=\"" + mx + "\" hdrgm:BaseRenditionIsHDR=\"False\"/>")));
    // 基本の絵: ゲインマップがあることと、その長さ
    std::vector<uint8_t> xmp = Segment(0xe1, XmpPayload(
        "<rdf:Description xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
        "xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" "
        "xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\">"
        "<Container:Directory><rdf:Seq>"
        "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li>"
        "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" "
        "Item:Length=\"" + std::to_string(gainJpeg.size()) + "\"/></rdf:li>"
        "</rdf:Seq></Container:Directory></rdf:Description>"));
    // MPF(APP2): 2 枚の絵の大きさと位置。位置は MPF の TIFF の頭からの距離(大きい方の端から書く)
    const size_t mpfLen = 4 + 8 + 2 + 3 * 12 + 4 + 32;
    size_t app0 = (primary.size() > 6 && primary[2] == 0xff && primary[3] == 0xe0) ? 2 + ((size_t)primary[4] << 8 | primary[5]) : 0;
    const size_t primarySize = primary.size() + xmp.size() + 4 + mpfLen;
    const size_t tiffAt = 2 + app0 + xmp.size() + 4 + 4;
    std::string mpf("MPF\0", 4);
    auto u16 = [&](uint32_t v) { mpf += (char)(v >> 8); mpf += (char)v; };
    auto u32 = [&](uint32_t v) { u16(v >> 16); u16(v & 0xffff); };
    mpf += "MM"; u16(0x2a); u32(8);
    u16(3);
    u16(0xb000); u16(7); u32(4); mpf += "0100";
    u16(0xb001); u16(4); u32(1); u32(2);
    u16(0xb002); u16(7); u32(32); u32(8 + 2 + 36 + 4);
    u32(0);
    u32(0x030000); u32((uint32_t)primarySize); u32(0); u16(0); u16(0);
    u32(0); u32((uint32_t)gainJpeg.size()); u32((uint32_t)(primarySize - tiffAt)); u16(0); u16(0);
    std::vector<uint8_t> segs = xmp;
    std::vector<uint8_t> app2 = Segment(0xe2, mpf);
    segs.insert(segs.end(), app2.begin(), app2.end());
    std::vector<uint8_t> file = InsertSegments(primary, segs);
    if(file.size() != primarySize) return false;
    file.insert(file.end(), gainJpeg.begin(), gainJpeg.end());
    FILE* f = _wfopen(path.c_str(), L"wb");
    if(!f) return false;
    bool ok = fwrite(file.data(), 1, file.size(), f) == file.size();
    fclose(f);
    return ok;
}

}  // namespace

bool SaveJxrFromLinear(const std::wstring& path, UINT w, UINT h, const float* lin) {
    // float を FP16 に(丸めは切り捨て。HDR の値の確かめには十分)
    auto toHalf = [](float f) -> uint16_t {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        uint16_t sign = (uint16_t)((bits >> 16) & 0x8000);
        int exp = (int)((bits >> 23) & 0xff) - 127 + 15;
        uint32_t mant = bits & 0x7fffff;
        if(exp <= 0) return sign;                        // 小さすぎる値は 0
        if(exp >= 31) return (uint16_t)(sign | 0x7bff);  // 大きすぎる値は FP16 の最大
        return (uint16_t)(sign | (exp << 10) | (mant >> 13));
    };
    std::vector<uint16_t> half((size_t)w * h * 4);
    for(size_t i = 0; i < (size_t)w * h; ++i) {
        for(int k = 0; k < 3; ++k) half[i * 4 + k] = toHalf(lin[i * 3 + k]);
        half[i * 4 + 3] = 0x3c00;
    }
    return SaveWic(path, GUID_ContainerFormatWmp, GUID_WICPixelFormat64bppRGBAHalf, w, h, w * 8, half.data());
}

bool SaveUltraHdrFromLinear(const std::wstring& path, UINT w, UINT h, const float* lin, float white, float headroom) {
    // 基本の絵は、SDR の白で割って、1 を超える所は色合いを保ったまま縮めたもの。
    // ゲインマップは、その縮めた倍率(log2)。HDR に対応した表示(Chrome など)では元の明るさに戻る
    float maxK = 1.0f;
    for(size_t i = 0; i < (size_t)w * h * 3; ++i) maxK = std::max(maxK, lin[i] / white);
    const float maxLog2 = std::max(0.01f, std::log2(std::max(headroom, maxK)));
    std::vector<uint8_t> rgb((size_t)w * h * 3), gain((size_t)w * h);
    for(size_t i = 0; i < (size_t)w * h; ++i) {
        float r = std::max(0.0f, lin[i * 3]) / white, g = std::max(0.0f, lin[i * 3 + 1]) / white,
              b = std::max(0.0f, lin[i * 3 + 2]) / white;
        float k = std::max({1.0f, r, g, b});
        rgb[i * 3 + 2] = EncodeSrgb(r / k);
        rgb[i * 3 + 1] = EncodeSrgb(g / k);
        rgb[i * 3 + 0] = EncodeSrgb(b / k);
        gain[i] = (uint8_t)std::lround(std::clamp(std::log2(k) / maxLog2, 0.0f, 1.0f) * 255.0f);
    }
    return SaveUltraHdr(path, w, h, rgb, gain, maxLog2);
}

namespace {

std::wstring FileName(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace

std::wstring DefaultCaptureBase(const std::wstring& dirIn) {
    std::wstring dir = dirIn;
    if(dir.empty()) {
        PWSTR pictures = nullptr;
        if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_CREATE, nullptr, &pictures))) {
            dir = std::wstring(pictures) + L"\\AHRT";
            CoTaskMemFree(pictures);
        } else {
            dir = L".";
        }
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\ahrt-%04d%02d%02d-%02d%02d%02d-%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond, t.wMilliseconds);
    return dir + name;
}

bool SaveCapture(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* back, bool hdr,
                 float white, float peak, const std::wstring& base, std::wstring& summary) {
    D3D11_TEXTURE2D_DESC desc;
    back->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC sd = desc;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    sd.SampleDesc = {1, 0};
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    ID3D11Texture2D* staging = nullptr;
    if(FAILED(device->CreateTexture2D(&sd, nullptr, &staging))) return false;
    context->CopyResource(staging, back);
    D3D11_MAPPED_SUBRESOURCE map;
    if(FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
        staging->Release();
        return false;
    }
    const UINT w = desc.Width, h = desc.Height;
    const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = true;
    std::vector<uint8_t> rgb((size_t)w * h * 3);   // 24bppBGR

    if(!fp16 || !hdr) {
        // SDR: 8 ビットの BGRA をそのまま(アルファは捨てる)
        for(UINT y = 0; y < h; ++y) {
            const uint8_t* src = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
            for(UINT x = 0; x < w; ++x)
                for(int k = 0; k < 3; ++k) rgb[((size_t)y * w + x) * 3 + k] = src[x * 4 + k];
        }
        ok = SaveWic(base + L".png", GUID_ContainerFormatPng, GUID_WICPixelFormat24bppBGR, w, h, w * 3, rgb.data());
        summary = FileName(base) + L".png";
    } else {
        // HDR: FP16 の scRGB を読み、アルファを 1 にしたもの(JPEG XR 用)と、明るさを数える
        std::vector<uint16_t> half((size_t)w * h * 4);
        std::vector<float> lin((size_t)w * h * 3);
        const uint16_t one = 0x3c00;
        const int kBins = 20000;   // 0.5 nit きざみで 10000 nit まで
        std::vector<uint32_t> hist(kBins + 1, 0);
        float maxNits = 0;
        UINT maxX = 0, maxY = 0;
        size_t above = 0;
        const float whiteNits = white * 80.0f, peakNits = peak * 80.0f;
        for(UINT y = 0; y < h; ++y) {
            const uint16_t* src = (const uint16_t*)((const uint8_t*)map.pData + (size_t)y * map.RowPitch);
            for(UINT x = 0; x < w; ++x) {
                size_t i = (size_t)y * w + x;
                for(int k = 0; k < 3; ++k) {
                    half[i * 4 + k] = src[x * 4 + k];
                    lin[i * 3 + k] = std::max(0.0f, HalfBitsToFloat(src[x * 4 + k]));
                }
                half[i * 4 + 3] = one;
                float nits = (0.2126f * lin[i * 3] + 0.7152f * lin[i * 3 + 1] + 0.0722f * lin[i * 3 + 2]) * 80.0f;
                if(nits > maxNits) { maxNits = nits; maxX = x; maxY = y; }
                if(nits > whiteNits * 1.01f) ++above;
                hist[std::min(kBins, (int)(nits * 2.0f))]++;
            }
        }
        auto percentile = [&](double p) {
            size_t want = (size_t)(p * w * h), seen = 0;
            for(int b = 0; b <= kBins; ++b) { seen += hist[b]; if(seen >= want) return b * 0.5f; }
            return kBins * 0.5f;
        };
        ok = SaveWic(base + L".jxr", GUID_ContainerFormatWmp, GUID_WICPixelFormat64bppRGBAHalf, w, h, w * 8,
                     half.data());
        // 絵 3 枚(BGR の順)
        auto writeScaled = [&](const wchar_t* suffix, float scale) {
            for(size_t i = 0; i < (size_t)w * h; ++i)
                for(int k = 0; k < 3; ++k) rgb[i * 3 + (2 - k)] = EncodeSrgb(lin[i * 3 + k] / scale);
            return SaveWic(base + suffix, GUID_ContainerFormatPng, GUID_WICPixelFormat24bppBGR, w, h, w * 3,
                           rgb.data());
        };
        ok = writeScaled(L"-white.png", white) && ok;
        // Ultra HDR JPEG(表示機の最大の明るさまでの余裕を、ゲインマップの幅にする)
        ok = SaveUltraHdrFromLinear(base + L"-ultrahdr.jpg", w, h, lin.data(), white, std::max(peak / white, 1.0f)) && ok;
        ok = writeScaled(L"-peak.png", peak) && ok;
        // 明るさの地図: SDR の白までは、その明るさの灰色(白で 60%)。白より上は、白→最大を 黄→赤→紫→白 で
        for(size_t i = 0; i < (size_t)w * h; ++i) {
            float nits = (0.2126f * lin[i * 3] + 0.7152f * lin[i * 3 + 1] + 0.0722f * lin[i * 3 + 2]) * 80.0f;
            float r, g, b;
            if(nits <= whiteNits * 1.01f) {
                r = g = b = 0.6f * std::sqrt(std::clamp(nits / whiteNits, 0.0f, 1.0f));
            } else {
                float t = std::clamp((nits - whiteNits) / std::max(1.0f, peakNits - whiteNits), 0.0f, 1.0f);
                if(t < 1.0f / 3) { float u = t * 3; r = 1; g = 1 - u; b = 0; }                 // 黄 → 赤
                else if(t < 2.0f / 3) { float u = t * 3 - 1; r = 1; g = 0; b = u; }            // 赤 → 紫
                else { float u = t * 3 - 2; r = 1; g = u; b = 1; }                              // 紫 → 白
            }
            rgb[i * 3 + 2] = (uint8_t)std::lround(r * 255);
            rgb[i * 3 + 1] = (uint8_t)std::lround(g * 255);
            rgb[i * 3 + 0] = (uint8_t)std::lround(b * 255);
        }
        ok = SaveWic(base + L"-nits.png", GUID_ContainerFormatPng, GUID_WICPixelFormat24bppBGR, w, h, w * 3,
                     rgb.data()) && ok;
        // 数字
        if(FILE* f = _wfopen((base + L".txt").c_str(), L"w")) {
            fprintf(f, "mode: HDR (scRGB FP16, 1.0 = 80 nit)\nsize: %u x %u\n", w, h);
            fprintf(f, "sdr white: %.0f nit\ndisplay peak: %.0f nit\n", whiteNits, peakNits);
            fprintf(f, "max: %.0f nit at (%u, %u)\n", maxNits, maxX, maxY);
            fprintf(f, "above sdr white: %.3f %% of pixels\n", 100.0 * above / ((double)w * h));
            fprintf(f, "percentile nit: p50 %.0f  p90 %.0f  p99 %.0f  p99.9 %.0f\n", percentile(0.5),
                    percentile(0.9), percentile(0.99), percentile(0.999));
            fprintf(f, "files: .jxr (HDR), -ultrahdr.jpg (gain-map JPEG: HDR in Chrome etc., SDR elsewhere),\n"
                       "       -white.png (sdr white = white), -peak.png (display peak = white),\n"
                       "       -nits.png (gray up to sdr white; yellow-red-purple-white from sdr white to peak)\n");
            fclose(f);
        }
        wchar_t tail[128];
        swprintf(tail, 128, L"  (max %.0f nit, white %.0f nit)", maxNits, whiteNits);
        summary = FileName(base) + L".jxr / -ultrahdr.jpg / -white / -peak / -nits.png" + tail;
    }
    context->Unmap(staging, 0);
    staging->Release();
    if(SUCCEEDED(co)) CoUninitialize();
    return ok;
}

bool SaveFramePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* back, bool hdr, float white,
                  const std::wstring& path) {
    D3D11_TEXTURE2D_DESC desc;
    back->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC sd = desc;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    sd.SampleDesc = {1, 0};
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    ID3D11Texture2D* staging = nullptr;
    if(FAILED(device->CreateTexture2D(&sd, nullptr, &staging))) return false;
    context->CopyResource(staging, back);
    D3D11_MAPPED_SUBRESOURCE map;
    if(FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
        staging->Release();
        return false;
    }
    const UINT w = desc.Width, h = desc.Height;
    const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    std::vector<uint8_t> rgb((size_t)w * h * 3);   // 24bppBGR
    for(UINT y = 0; y < h; ++y) {
        const uint8_t* row = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
        uint8_t* dst = rgb.data() + (size_t)y * w * 3;
        if(fp16 && hdr) {   // scRGB の光の量を、SDR の白で割って sRGB に
            const uint16_t* src = (const uint16_t*)row;
            for(UINT x = 0; x < w; ++x)
                for(int k = 0; k < 3; ++k)
                    dst[x * 3 + (2 - k)] = EncodeSrgb(std::max(0.0f, HalfBitsToFloat(src[x * 4 + k])) / white);
        } else {            // 8 ビットの BGRA をそのまま(アルファは捨てる)
            for(UINT x = 0; x < w; ++x)
                for(int k = 0; k < 3; ++k) dst[x * 3 + k] = row[x * 4 + k];
        }
    }
    context->Unmap(staging, 0);
    staging->Release();
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = SaveWic(path, GUID_ContainerFormatPng, GUID_WICPixelFormat24bppBGR, w, h, w * 3, rgb.data());
    if(SUCCEEDED(co)) CoUninitialize();
    return ok;
}
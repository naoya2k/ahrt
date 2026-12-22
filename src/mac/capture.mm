// SPDX-License-Identifier: Apache-2.0
// capture.mm — 窓の絵をファイルに保存する(capture.h)。ImageIO で PNG と OpenEXR を書く
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "capture.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

float HalfToFloat(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000) << 16;
    uint32_t exp = (h >> 10) & 0x1f, mant = h & 0x3ff;
    uint32_t bits;
    if(exp == 0) {
        if(mant == 0) bits = sign;
        else {
            exp = 127 - 15 + 1;
            while(!(mant & 0x400)) { mant <<= 1; --exp; }
            bits = sign | (exp << 23) | ((mant & 0x3ff) << 13);
        }
    } else if(exp == 31) bits = sign | 0x7f800000 | (mant << 13);
    else bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    float f;
    memcpy(&f, &bits, 4);
    return std::isfinite(f) ? f : 0.0f;
}

uint8_t EncodeSrgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)std::lround(s * 255.0f);
}

std::string FileName(const std::string& path) {
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// 1 枚の絵を書く。type は UTType の識別子
bool WriteImage(const std::string& path, CFStringRef type, CGImageRef image) {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    CGImageDestinationRef dest = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, type, 1, nullptr);
    if(!dest) return false;
    CGImageDestinationAddImage(dest, image, nullptr);
    bool ok = CGImageDestinationFinalize(dest);
    CFRelease(dest);
    return ok;
}

// 8 ビットの RGB(並びは R, G, B)を PNG に
bool WritePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb) {
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CFDataRef data = CFDataCreate(nullptr, rgb.data(), (CFIndex)rgb.size());
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGImageRef image = CGImageCreate(w, h, 8, 24, (size_t)w * 3, srgb, kCGImageAlphaNone, provider, nullptr, false,
                                     kCGRenderingIntentDefault);
    bool ok = image && WriteImage(path, (__bridge CFStringRef)UTTypePNG.identifier, image);
    if(image) CGImageRelease(image);
    CGDataProviderRelease(provider);
    CFRelease(data);
    CGColorSpaceRelease(srgb);
    return ok;
}

// リニアの光の量(RGB の float)を OpenEXR に(色空間は extended linear sRGB)
bool WriteExr(const std::string& path, int w, int h, const std::vector<float>& lin) {
    std::vector<float> rgba((size_t)w * h * 4);
    for(size_t i = 0; i < (size_t)w * h; ++i) {
        for(int k = 0; k < 3; ++k) rgba[i * 4 + k] = lin[i * 3 + k];
        rgba[i * 4 + 3] = 1.0f;
    }
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    CFDataRef data = CFDataCreate(nullptr, (const UInt8*)rgba.data(), (CFIndex)(rgba.size() * sizeof(float)));
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGImageRef image = CGImageCreate(w, h, 32, 128, (size_t)w * 16, space,
                                     (CGBitmapInfo)kCGBitmapFloatComponents | (CGBitmapInfo)kCGBitmapByteOrder32Little |
                                         (CGBitmapInfo)kCGImageAlphaLast,
                                     provider, nullptr, false, kCGRenderingIntentDefault);
    bool ok = image && WriteImage(path, CFSTR("com.ilm.openexr-image"), image);
    if(image) CGImageRelease(image);
    CGDataProviderRelease(provider);
    CFRelease(data);
    CGColorSpaceRelease(space);
    return ok;
}

// 画面の絵を、リニアの光の量(RGB の float)にする
std::vector<float> ReadLinear(const void* pixels, size_t rowBytes, int w, int h) {
    std::vector<float> lin((size_t)w * h * 3);
    for(int y = 0; y < h; ++y) {
        const uint16_t* src = (const uint16_t*)((const uint8_t*)pixels + (size_t)y * rowBytes);
        for(int x = 0; x < w; ++x)
            for(int k = 0; k < 3; ++k) lin[((size_t)y * w + x) * 3 + k] = std::max(0.0f, HalfToFloat(src[x * 4 + k]));
    }
    return lin;
}

// 8 ビットの BGRA を RGB に
std::vector<uint8_t> ReadSdr(const void* pixels, size_t rowBytes, int w, int h) {
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for(int y = 0; y < h; ++y) {
        const uint8_t* src = (const uint8_t*)pixels + (size_t)y * rowBytes;
        for(int x = 0; x < w; ++x)
            for(int k = 0; k < 3; ++k) rgb[((size_t)y * w + x) * 3 + k] = src[x * 4 + (2 - k)];
    }
    return rgb;
}

float Luma(const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

}  // namespace

std::string DefaultCaptureBase(const std::string& dirIn) {
    NSString* dir = dirIn.empty() ? [NSHomeDirectory() stringByAppendingPathComponent:@"Pictures/AHRT"]
                                  : [NSString stringWithUTF8String:dirIn.c_str()];
    [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    NSDateFormatter* f = [NSDateFormatter new];
    f.dateFormat = @"yyyyMMdd-HHmmss-SSS";
    NSString* name = [NSString stringWithFormat:@"ahrt-%@", [f stringFromDate:[NSDate date]]];
    return std::string([[dir stringByAppendingPathComponent:name] UTF8String]);
}

bool SaveFramePng(const void* pixels, size_t rowBytes, int w, int h, bool hdr, float white, const std::string& path) {
    if(!hdr) return WritePng(path, w, h, ReadSdr(pixels, rowBytes, w, h));
    std::vector<float> lin = ReadLinear(pixels, rowBytes, w, h);
    std::vector<uint8_t> rgb(lin.size());
    for(size_t i = 0; i < lin.size(); ++i) rgb[i] = EncodeSrgb(lin[i] / white);
    return WritePng(path, w, h, rgb);
}

bool SaveCapture(const void* pixels, size_t rowBytes, int w, int h, bool hdr, float white, float peak,
                 const std::string& base, std::string& summary) {
    if(!hdr) {
        bool ok = WritePng(base + ".png", w, h, ReadSdr(pixels, rowBytes, w, h));
        summary = FileName(base) + ".png";
        return ok;
    }
    std::vector<float> lin = ReadLinear(pixels, rowBytes, w, h);
    // 明るさ(SDR の白に対する倍率)を数える
    const int kBins = 16000;   // 0.001 きざみで 16 倍まで
    std::vector<uint32_t> hist(kBins + 1, 0);
    float maxLuma = 0;
    int maxX = 0, maxY = 0;
    size_t above = 0;
    for(int y = 0; y < h; ++y)
        for(int x = 0; x < w; ++x) {
            float l = Luma(&lin[((size_t)y * w + x) * 3]);
            if(l > maxLuma) { maxLuma = l; maxX = x; maxY = y; }
            if(l > white * 1.01f) ++above;
            hist[std::min(kBins, (int)(l * 1000.0f))]++;
        }
    auto percentile = [&](double p) {
        size_t want = (size_t)(p * w * h), seen = 0;
        for(int b = 0; b <= kBins; ++b) { seen += hist[b]; if(seen >= want) return b / 1000.0f; }
        return kBins / 1000.0f;
    };
    bool ok = WriteExr(base + ".exr", w, h, lin);
    std::vector<uint8_t> rgb(lin.size());
    auto writeScaled = [&](const char* suffix, float scale) {
        for(size_t i = 0; i < lin.size(); ++i) rgb[i] = EncodeSrgb(lin[i] / scale);
        return WritePng(base + suffix, w, h, rgb);
    };
    ok = writeScaled("-white.png", white) && ok;
    ok = writeScaled("-peak.png", peak) && ok;
    // 明るさの地図(win32/capture.cpp と同じ色づけ)
    for(size_t i = 0; i < (size_t)w * h; ++i) {
        float l = Luma(&lin[i * 3]);
        float r, g, b;
        if(l <= white * 1.01f) {
            r = g = b = 0.6f * std::sqrt(std::clamp(l / white, 0.0f, 1.0f));
        } else {
            float t = std::clamp((l - white) / std::max(1e-4f, peak - white), 0.0f, 1.0f);
            if(t < 1.0f / 3) { float u = t * 3; r = 1; g = 1 - u; b = 0; }
            else if(t < 2.0f / 3) { float u = t * 3 - 1; r = 1; g = 0; b = u; }
            else { float u = t * 3 - 2; r = 1; g = u; b = 1; }
        }
        rgb[i * 3] = (uint8_t)std::lround(r * 255);
        rgb[i * 3 + 1] = (uint8_t)std::lround(g * 255);
        rgb[i * 3 + 2] = (uint8_t)std::lround(b * 255);
    }
    ok = WritePng(base + "-nits.png", w, h, rgb) && ok;
    if(FILE* f = fopen((base + ".txt").c_str(), "w")) {
        fprintf(f, "mode: HDR (EDR, FP16 linear sRGB, 1.0 = SDR white)\nsize: %d x %d\n", w, h);
        fprintf(f, "white: %.2f x sdr white\npeak: %.2f x sdr white\n", white, peak);
        fprintf(f, "max: %.2f x sdr white at (%d, %d)\n", maxLuma, maxX, maxY);
        fprintf(f, "above white: %.3f %% of pixels\n", 100.0 * above / ((double)w * h));
        fprintf(f, "percentile (x sdr white): p50 %.3f  p90 %.3f  p99 %.3f  p99.9 %.3f\n", percentile(0.5),
                percentile(0.9), percentile(0.99), percentile(0.999));
        fprintf(f, "files: .exr (HDR), -white.png (white = white), -peak.png (peak = white),\n"
                   "       -nits.png (gray up to white; yellow-red-purple-white from white to peak)\n");
        fclose(f);
    }
    char tail[96];
    snprintf(tail, sizeof(tail), "  (max %.2fx, white %.2fx)", maxLuma, white);
    summary = FileName(base) + ".exr / -white / -peak / -nits.png" + tail;
    return ok;
}

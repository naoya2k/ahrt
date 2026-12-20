// SPDX-License-Identifier: Apache-2.0
// capture.h — 窓の絵(バックバッファ)をファイルに保存する(Ctrl+Shift+F12)
#pragma once
#include <string>
#include <d3d11.h>

// back: スワップチェーンのバックバッファ(HDR なら FP16 の scRGB、SDR なら 8 ビットの sRGB の BGRA)。
// white / peak: HDR のときの SDR の白と表示機の最大の明るさ(scRGB の値。1.0 = 80 nit)。
// base: 拡張子の前までのパス。HDR なら次を書く:
//   base.jxr        HDR のまま(FP16 の scRGB。Windows のフォトや hdrprobe で開ける)
//   base-ultrahdr.jpg  Ultra HDR JPEG(ゲインマップ付き。HDR に対応した表示では HDR、ほかではふつうの JPEG)
//   base-white.png  SDR の白を白にした絵(ふつうのスクリーンショットの見え方。白より明るい所は白に飛ぶ)
//   base-peak.png   表示機の最大の明るさを白にした絵(白より明るい所の差が見える)
//   base-nits.png   明るさの地図(SDR の白まではそのままの明るさの灰色、白より上は黄→赤→紫で、最大で白)
//   base.txt        明るさの数字(最大、白を超えた所の割合など)
// SDR なら base.png だけ。書いたファイルの説明を summary に入れる
bool SaveCapture(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* back, bool hdr,
                 float white, float peak, const std::wstring& base, std::wstring& summary);

// 書き出しの 1 フレーム: back を PNG(24 ビット)にして path に書く。HDR なら SDR の白(white)を白にする
// (白より明るい所は白に飛ぶ。SaveCapture の -white.png と同じ)
bool SaveFramePng(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* back, bool hdr, float white,
                  const std::wstring& path);

// Ultra HDR JPEG を書く。lin: scRGB の光の量(RGB の float を w*h 個)。white: SDR の白(同じ単位)。
// headroom: ゲインマップで戻せる最大の倍率の下限(絵の中の最大がそれより明るければ、そこまで広げる)
bool SaveUltraHdrFromLinear(const std::wstring& path, UINT w, UINT h, const float* lin, float white, float headroom);

// HDR の JPEG XR(FP16 の scRGB)を書く。lin は SaveUltraHdrFromLinear と同じ
bool SaveJxrFromLinear(const std::wstring& path, UINT w, UINT h, const float* lin);

// 保存先の既定: ピクチャ\AHRT(無ければ作る)。ファイル名の元(日時)を付けて返す
std::wstring DefaultCaptureBase(const std::wstring& dir);

// SPDX-License-Identifier: Apache-2.0
// capture.h — 窓の絵(画面に出すのと同じ絵)をファイルに保存する(macOS。Windows の win32/capture.* に当たる)
#pragma once
#include <cstddef>
#include <string>

// pixels: 画面に出す絵。SDR なら 8 ビットの BGRA(sRGB)、HDR なら FP16 の RGBA(EDR の光の量。1.0 = SDR の白)。
// white / peak: HDR のときの、ふつうの白と、いちばん明るい光の上限(EDR の値。1.0 = SDR の白)。
// base: 拡張子の前までのパス。HDR なら次を書く:
//   base.exr        HDR のまま(32 ビットの浮動小数、リニアの sRGB の原色。プレビューなどで HDR のまま開ける)
//   base-white.png  SDR の白を白にした絵(ふつうのスクリーンショットの見え方。白より明るい所は白に飛ぶ)
//   base-peak.png   上限の明るさを白にした絵(白より明るい所の差が見える)
//   base-nits.png   明るさの地図(SDR の白まではその明るさの灰色、白より上は黄→赤→紫で、上限で白)
//   base.txt        明るさの数字(最大、白を超えた所の割合など。SDR の白に対する倍率)
// SDR なら base.png だけ。書いたファイルの説明を summary に入れる
bool SaveCapture(const void* pixels, size_t rowBytes, int width, int height, bool hdr, float white, float peak,
                 const std::string& base, std::string& summary);

// 書き出しの 1 フレーム: PNG(24 ビット)にして path に書く。HDR なら SDR の白(white)を白にする
bool SaveFramePng(const void* pixels, size_t rowBytes, int width, int height, bool hdr, float white,
                  const std::string& path);

// 保存先の既定: dir(空ならピクチャ/AHRT。無ければ作る)に、日時のファイル名の元を付けて返す
std::string DefaultCaptureBase(const std::string& dir);

// SPDX-License-Identifier: Apache-2.0
// tuning.h — 効果の細かい調整の値(設定画面には出さない。settings.ini の [tuning] の節で変える)
//
// 値の表(TuningEntries)が、ただ一つの元になる。読み込み・既定の値・doc/TUNING.md の一覧は、どれもこの表に合わせる
// (表に足したキーが doc/TUNING.md に無ければ、テストが落ちる)。
//
// settings.ini での書き方:
//   [tuning]          どちらの描き方でも使う値
//   [tuning.linear]   光の量(リニア)で描くときだけ使う値。[tuning] より優先
//   [tuning.srgb]     ガンマのかかった値(sRGB)のまま描くときだけ使う値。[tuning] より優先
// 書かなかったキーは既定の値(描き方ごとに違うものもある)。時間は ms で書き、中では tick(1/240 秒)などに直す。
// Ctrl+Shift+F5 で settings.ini を読み直すと、すぐ反映する
#pragma once
#include <map>
#include <string>
#include <vector>

struct Tuning {
    // ---- 花火の火花(animation.cpp) ----
    float sparkCount;           // 1つの花火の火花の数
    float sparkSpeedMin;        // 初速の下限(px/tick。既定のセルの大きさのとき)
    float sparkSpeedRange;      // 初速の幅(下限にこの範囲の乱数を足す)
    float sparkLifeMin;         // 寿命の下限(tick)
    float sparkLifeRange;       // 寿命の幅(tick)
    float sparkSize;            // 芯の半径の下限(px)
    float sparkSizeRange;       // 芯の半径の幅(px)
    float sparkDrag;            // 空気抵抗(1tick ごとに速さが減る割合)
    float sparkStretch;         // 飛ぶ向きへの伸び(寿命の終わりで何倍の長さか)
    float sparkArea;            // 粒の面積(丸かった頃の何倍か)。小さくした分、明るさは割り戻す
    float sparkDecay;           // 光の減り方(光の量 = exp(-これ × 寿命の進み))
    float sparkBurnOut;         // 寿命の最後のこの割合で、燃え尽きて 0 になる
    float sparkHueRange;        // 1つの花火の色相の幅(度)
    float sparkWarmWhite;       // 暖かい白の火花の割合
    float sparkWhitenMin;       // 色の火花を生まれたときに白へ寄せる割合の下限
    float sparkWhitenRange;     // その幅
    float sparkHot;             // 生まれた直後に白く熱く光る時間(tick)
    float sparkBase;            // 火花のふつうの明るさ(HDR の倍率)
    float sparkInterval;        // 花火を間引く間隔(tick)
    float sparkBrightness;      // 設定の「花火の明るさ」100% のときの倍率
    float sparkFlash;           // 設定の「花火の白い玉の明るさ」100% のときの倍率
    float sparkBoost;           // 描くときの火花の明るさの倍率
    float sparkHalo;            // 淡い光の半径の倍率
    float sparkGlow;            // 淡い光の濃さの倍率
    // ---- ベル ----
    float bellPeak;             // 白い玉の明るさの山(HDR の倍率)
    float bellRadius;           // 白い玉の半径(px)
    float bellBoost;            // 玉と縁の光の倍率
    float bellLeak;             // 光漏れの芯の明るさ
    float bellShock;            // 爆風で、画面の中心が手前へ膨らむ量(0.45 で 1.45 倍。0 で無し)
    float bellShockSize;        // 爆風のゆがみのむらの大きさ(px)
    float bellDaze;             // 爆風の後、二重に見える離れ(片側。px。0 で無し)
    // ---- 光のにじみ(ブルーム)とレンズフレア、目の慣れ ----
    float glowPeak;             // 粒や玉のまわりの淡い光の、芯の縁での濃さ
    float bloomThreshold;       // これより明るい所がにじむ
    float bloomKnee;            // しきい値の手前から、なめらかににじみ始める幅
    float bloomIntensity;       // にじみの強さ
    float flareScale;           // レンズフレアの強さにかける倍率
    float flareGhostDispersal;  // ゴーストの間隔
    float flareHaloWidth;       // ハローの輪の半径(UV)
    float flareChroma;          // 色収差
    float flareAreaExponent;    // 文字の大きさの倍率 s のとき、フレアを s^-これ 倍にする
    float exposureScale;        // 目の慣れ(明るい時に暗く)の強さにかける倍率
    // ---- 太字 ----
    float boldContrast;         // 背景との明るさの差を何倍にするか
    float boldDarkBleed;        // 闇のにじみの強さ(にじみの強さにかける)
    // ---- カーソル ----
    float ghostBright;          // 影のカーソルの枠の明るさ(本物の何倍か)
    float ghostFill;            // 影のカーソルの中身の濃さ
    // ---- IME ----
    float imeOverlapDim;        // 押しのけた文字と重なる次の行の文字の濃さ
    float imeOverlapTintR, imeOverlapTintG, imeOverlapTintB;   // その色(光の量にかける)
    float imeIdleStop;          // 変換中の文字列が変わらないまま、走る光と明滅を止めるまで(秒)
    float imePulsePeriod;       // 変換中の文節の下線の明滅の周期(秒)
    // ---- ミニマップ ----
    float minimapEnable;        // 1: スクロールバッファをさかのぼって見ている間、右端に全体の縮小を出す。0: 細いつまみだけ
    float minimapLines;        // ミニマップが一度に見せる行数。残りは、さかのぼるとずれて見える
    float minimapColumnPx;      // 1 桁の幅(px。既定のセルの大きさのとき)
    float minimapLinePx;        // 1 行の高さの上限(px。行が少ないときにこの高さまで広げる)
    float minimapOpacity;       // 下地の濃さ
    float minimapInSec;         // さかのぼり始めたとき、ふわっと出てくるまでの秒数
    float minimapOutSec;        // いまの画面に戻ったとき、消えるまでの秒数
    float minimapGlow;          // 色のついた文字の点に足す光(ブルームでにじむ。露出の測りには入れない)
    float minimapBand;          // 見ている範囲の光の帯の明るさ(ふだん)
    float minimapBandDrag;      // 同じく、ドラッグしている間
    float minimapBandFlash;     // 同じく、出てきた瞬間(ここから、ふだんの明るさへ落ち着く)
    float minimapSelection;     // 選択した範囲の濃さと光
    float selectHandle;         // 選択の端にマウスを近づけたとき・つかんだときの光の明るさ
    // ---- HDR ----
    float hdrEnable;            // 1: Windows の HDR が入っている画面では HDR で出す。0: いつも SDR で出す
    float hdrMaxNits;           // HDR で出すときの、いちばん明るい光の上限(nit)。画面の最大の明るさの方が低ければ、そちら
    float hdrWhiteScale;        // HDR で出すときの、ふつうの白の明るさ(Windows の「SDR コンテンツの明るさ」の何倍か)
    // ---- 出現・消去・移動(AnimationConfig へ写す) ----
    float typedPop;             // 1文字の出現: 等倍へ戻るまで(tick)
    float typedPopScale;        // 最大の拡大(1 で 2 倍)
    float typedGlow;            // 発光が終わるまで(tick)
    float typedHueSpeed;        // 色相の回転(度/tick)
    float burstFlash;           // 数文字の出現: 光が引くまで(tick)
    float burstFlashIntensity;  // 出た瞬間の明るさの上乗せ
    float burstStartDelay;      // 書かれてから効果が始まるまで(tick)
    float recolorHold;          // キーワードの色の付け直し: 虹色のままの時間(tick)
    float recolorFade;          // 新しい色へ戻るまで(tick)
    float recolorHueSpeed;      // 色相の回転(度/tick)
    float bulkHold;             // 2行以上の出現: 白いまま、光が引くまで(tick)
    float bulkFade;             // そのあと、白から元の色へ戻るまで(tick)
    float bulkIntensity;        // 出た瞬間の明るさの上乗せ
    float bulkWhite;            // どれだけ白くするか(0 = 元の色のまま、1 = 真っ白)
    float revealFadeIn;         // 再表示: 元の色になるまで(tick)
    float ligaturePop;          // 合字の形の変化: ふくらんで戻るまで(tick)
    float ligaturePopScale;     // 最大の拡大(0.6 で 1.6 倍)
    float ligatureGlow;         // 光が引くまで(tick)
    float ligatureHueSpeed;     // 色相の回転(度/tick)
    float ligatureIntensity;    // 光った瞬間の明るさの上乗せ
    float ligatureSparks;       // 継ぎ目1つあたりの火花の数
    float ligatureRainbow;      // 光と火花の虹色の混ぜ具合(0 = 文字の色、1 = 虹色)
    float ligatureSeparate;     // つながるとき、くっつく前に文字どうしを離しておく隙間(セルの幅の何倍)
    float ligatureHold;         // つながるとき、つながる前の形のまま待つ時間(tick)
    float ligatureHoldScale;    // 待つ間の拡大(0.5 で 1.5 倍)
    float ligatureSnap;         // そこから寄せてくっつくまで(tick)
    // 合字が切れた(離れた)とき
    float ligatureSplitPopScale;
    float ligatureSplitGlow;
    float ligatureSplitIntensity;
    float ligatureSplitRainbow;
    float ligatureSplitSparks;
    float ligatureSplitSeparate;   // 切れた瞬間に開く隙間(セルの幅の何倍)
    float ligatureSplitSettle;     // そこからもとの位置へ戻るまで(tick)
    float eraseFade;            // 消去のフェードアウト(tick)
    float eraseStartLight;      // 消え始めた瞬間の光の量(リニア)
    float follow;               // 移動の追従率(4tick あたり)
    float cursorSettle;         // カーソルが落ち着いたとみなすまで(tick)
    float cursorHideGrace;      // カーソルの非表示がこの時間続いたら消す(tick)

    Tuning();   // 光の量で描くときの既定の値
};

// 表の1行。値は settings.ini に書く単位(unit)で持ち、scale を掛けて Tuning に入れる
struct TuningEntry {
    const char* key;            // settings.ini のキー
    float Tuning::*field;
    float linear;               // 既定の値(光の量で描くとき)
    float srgb;                 // 既定の値(sRGB のまま描くとき)
    float min, max;             // この範囲に収める
    const char* unit;           // 書く単位(ms、px、倍 など)
    double scale;               // 書いた値に掛けて、Tuning の単位にする(ms → tick なら 0.24。丸めの誤差を避けて double)
};

constexpr double kMsToTicks = 0.24;   // 240 tick/秒
constexpr double kMsToSeconds = 0.001;
constexpr double kPerSecondToPerTick = 1.0 / 240.0;

inline const std::vector<TuningEntry>& TuningEntries() {
    using T = Tuning;
    static const std::vector<TuningEntry> entries = {
        // 花火の火花
        {"spark.count", &T::sparkCount, 28, 28, 0, 200, "", 1},
        {"spark.speedMin", &T::sparkSpeedMin, 0.6f, 0.6f, 0, 10, "px/tick", 1},
        {"spark.speedRange", &T::sparkSpeedRange, 1.2f, 1.2f, 0, 10, "px/tick", 1},
        {"spark.lifeMinMs", &T::sparkLifeMin, float(50 / kMsToTicks), float(50 / kMsToTicks), 10, 5000, "ms", kMsToTicks},
        {"spark.lifeRangeMs", &T::sparkLifeRange, float(40 / kMsToTicks), float(40 / kMsToTicks), 0, 5000, "ms", kMsToTicks},
        {"spark.size", &T::sparkSize, 0.9f, 0.9f, 0.1f, 20, "px", 1},
        {"spark.sizeRange", &T::sparkSizeRange, 0.9f, 0.9f, 0, 20, "px", 1},
        {"spark.drag", &T::sparkDrag, 0.035f, 0.035f, 0.001f, 1, "/tick", 1},
        {"spark.stretch", &T::sparkStretch, 2, 2, 1, 20, "x", 1},
        {"spark.area", &T::sparkArea, 0.5f, 0.5f, 0.05f, 4, "x", 1},
        {"spark.decay", &T::sparkDecay, 4, 4, 0, 20, "", 1},
        {"spark.burnOut", &T::sparkBurnOut, 0.1f, 0.1f, 0.01f, 1, "", 1},
        {"spark.hueRange", &T::sparkHueRange, 20, 20, 0, 360, "deg", 1},
        {"spark.warmWhite", &T::sparkWarmWhite, 0.25f, 0.25f, 0, 1, "", 1},
        {"spark.whitenMin", &T::sparkWhitenMin, 0.4f, 0.4f, 0, 1, "", 1},
        {"spark.whitenRange", &T::sparkWhitenRange, 0.3f, 0.3f, 0, 1, "", 1},
        {"spark.hotMs", &T::sparkHot, float(12 / kMsToTicks), float(12 / kMsToTicks), 0.1f, 1000, "ms", kMsToTicks},
        {"spark.base", &T::sparkBase, 1.8f, 1.8f, 0, 20, "x", 1},
        {"spark.intervalMs", &T::sparkInterval, float(12 / kMsToTicks), float(12 / kMsToTicks), 0, 2000, "ms", kMsToTicks},
        {"spark.brightness", &T::sparkBrightness, 0.25f, 0.5f, 0, 10, "x", 1},
        {"spark.flash", &T::sparkFlash, 0.03125f, 0.125f, 0, 10, "x", 1},
        {"spark.boost", &T::sparkBoost, 1.25f, 1, 0, 10, "x", 1},
        {"spark.halo", &T::sparkHalo, 1.3f, 1, 0, 10, "x", 1},
        {"spark.glow", &T::sparkGlow, 2, 0.3f, 0, 10, "x", 1},
        // ベル
        {"bell.peak", &T::bellPeak, 12, 12, 0, 100, "x", 1},
        {"bell.radius", &T::bellRadius, 9, 9, 0, 200, "px", 1},
        {"bell.boost", &T::bellBoost, 4, 1, 0, 50, "x", 1},
        {"bell.leak", &T::bellLeak, 2.7f, 2.7f, 0, 50, "x", 1},
        {"bell.shock", &T::bellShock, 0.45f, 0.45f, 0, 3, "x", 1},
        {"bell.shockSize", &T::bellShockSize, 100, 100, 1, 2000, "px", 1},
        {"bell.daze", &T::bellDaze, 8, 8, 0, 200, "px", 1},
        // ブルーム・レンズフレア・目の慣れ
        {"glow.peak", &T::glowPeak, 0.6f, 0.6f, 0, 1, "", 1},
        {"bloom.threshold", &T::bloomThreshold, 1, 1, 0, 10, "", 1},
        {"bloom.knee", &T::bloomKnee, 0.12f, 0.15f, 0, 2, "", 1},
        {"bloom.intensity", &T::bloomIntensity, 0.5f, 1.8f, 0, 10, "x", 1},
        {"flare.scale", &T::flareScale, 0.5f, 1, 0, 10, "x", 1},
        {"flare.ghostDispersal", &T::flareGhostDispersal, 0.35f, 0.35f, 0, 2, "", 1},
        {"flare.haloWidth", &T::flareHaloWidth, 0.45f, 0.45f, 0, 1, "UV", 1},
        {"flare.chroma", &T::flareChroma, 1.5f, 1.5f, 0, 10, "px", 1},
        {"flare.areaExponent", &T::flareAreaExponent, 2, 2, 0, 4, "", 1},
        {"exposure.scale", &T::exposureScale, 1, 1, 0, 10, "x", 1},
        // 太字
        {"bold.contrast", &T::boldContrast, 3, 3, 1, 10, "x", 1},
        {"bold.darkBleed", &T::boldDarkBleed, 1, 1, 0, 10, "x", 1},
        // カーソル
        {"ghost.bright", &T::ghostBright, 1.3f, 1.3f, 0, 10, "x", 1},
        {"ghost.fill", &T::ghostFill, 0.8f, 0.8f, 0, 1, "", 1},
        // IME
        {"ime.overlapDim", &T::imeOverlapDim, 0.22f, 0.22f, 0, 1, "", 1},
        {"ime.overlapTintR", &T::imeOverlapTintR, 0.45f, 0.45f, 0, 1, "", 1},
        {"ime.overlapTintG", &T::imeOverlapTintG, 0.6f, 0.6f, 0, 1, "", 1},
        {"ime.overlapTintB", &T::imeOverlapTintB, 1, 1, 0, 1, "", 1},
        {"ime.idleStopMs", &T::imeIdleStop, 10000, 10000, 100, 3600000, "ms", kMsToSeconds},
        {"ime.pulsePeriodMs", &T::imePulsePeriod, 1200, 1200, 100, 10000, "ms", kMsToSeconds},
        // ミニマップ
        {"minimap.enable", &T::minimapEnable, 1, 1, 0, 1, "", 1},
        {"minimap.lines", &T::minimapLines, 2000, 2000, 100, 1000000, "", 1},
        {"minimap.columnPx", &T::minimapColumnPx, 1, 1, 0.25f, 4, "px", 1},
        {"minimap.linePx", &T::minimapLinePx, 3, 3, 1, 8, "px", 1},
        {"minimap.opacity", &T::minimapOpacity, 0.85f, 0.85f, 0, 1, "", 1},
        {"minimap.inSec", &T::minimapInSec, 0.22f, 0.22f, 0, 2, "s", 1},
        {"minimap.outSec", &T::minimapOutSec, 0.35f, 0.35f, 0, 2, "s", 1},
        {"minimap.glow", &T::minimapGlow, 2.5f, 2.5f, 0, 16, "", 1},
        {"minimap.band", &T::minimapBand, 1.5f, 1.5f, 0, 8, "", 1},
        {"minimap.bandDrag", &T::minimapBandDrag, 3, 3, 0, 16, "", 1},
        {"minimap.bandFlash", &T::minimapBandFlash, 6, 6, 0, 16, "", 1},
        {"minimap.selection", &T::minimapSelection, 1, 1, 0, 4, "", 1},
        {"select.handle", &T::selectHandle, 3, 3, 0, 16, "", 1},
        // HDR
        {"hdr.enable", &T::hdrEnable, 1, 1, 0, 1, "", 1},
        {"hdr.maxNits", &T::hdrMaxNits, 1000, 1000, 80, 10000, "nit", 1},
        {"hdr.whiteScale", &T::hdrWhiteScale, 1, 1, 0.25f, 4, "x", 1},
        // 出現・消去・移動
        {"typed.popMs", &T::typedPop, 300, 300, 0, 5000, "ms", kMsToTicks},
        {"typed.popScale", &T::typedPopScale, 1, 1, 0, 10, "", 1},
        {"typed.glowMs", &T::typedGlow, 600, 600, 0, 5000, "ms", kMsToTicks},
        {"typed.hueSpeed", &T::typedHueSpeed, 1200, 1200, 0, 10000, "deg/s", kPerSecondToPerTick},
        {"burst.flashMs", &T::burstFlash, 250, 250, 0, 5000, "ms", kMsToTicks},
        {"burst.flashIntensity", &T::burstFlashIntensity, 2, 2, 0, 20, "", 1},
        {"burst.startDelayMs", &T::burstStartDelay, 125, 125, 0, 2000, "ms", kMsToTicks},
        {"recolor.holdMs", &T::recolorHold, 500, 500, 0, 5000, "ms", kMsToTicks},
        {"recolor.fadeMs", &T::recolorFade, float(80 / kMsToTicks), float(80 / kMsToTicks), 0, 5000, "ms", kMsToTicks},
        {"recolor.hueSpeed", &T::recolorHueSpeed, 720, 720, 0, 10000, "deg/s", kPerSecondToPerTick},
        {"bulk.holdMs", &T::bulkHold, float(40 / kMsToTicks), float(40 / kMsToTicks), 0, 5000, "ms", kMsToTicks},
        {"bulk.fadeMs", &T::bulkFade, float(80 / kMsToTicks), float(80 / kMsToTicks), 0, 5000, "ms", kMsToTicks},
        {"bulk.intensity", &T::bulkIntensity, 2, 2, 0, 20, "", 1},
        {"bulk.white", &T::bulkWhite, 1, 1, 0, 1, "", 1},
        {"reveal.fadeInMs", &T::revealFadeIn, 100, 100, 0, 5000, "ms", kMsToTicks},
        {"ligature.popMs", &T::ligaturePop, 166.6667f, 166.6667f, 0, 5000, "ms", kMsToTicks},   // 40 tick(60fps で 10 フレーム)
        {"ligature.popScale", &T::ligaturePopScale, 0.7f, 0.7f, 0, 10, "", 1},
        {"ligature.glowMs", &T::ligatureGlow, 500, 500, 0, 5000, "ms", kMsToTicks},
        {"ligature.hueSpeed", &T::ligatureHueSpeed, 960, 960, 0, 10000, "deg/s", kPerSecondToPerTick},
        {"ligature.intensity", &T::ligatureIntensity, 3, 3, 0, 20, "", 1},
        {"ligature.sparks", &T::ligatureSparks, 24, 24, 0, 200, "", 1},
        {"ligature.rainbow", &T::ligatureRainbow, 1, 1, 0, 1, "", 1},
        {"ligature.separate", &T::ligatureSeparate, 0.3f, 0.3f, 0, 3, "", 1},
        {"ligature.holdMs", &T::ligatureHold, 200, 200, 0, 5000, "ms", kMsToTicks},
        {"ligature.holdScale", &T::ligatureHoldScale, 0.5f, 0.5f, 0, 10, "", 1},
        {"ligature.snapMs", &T::ligatureSnap, 16, 16, 0, 5000, "ms", kMsToTicks},   // 3.84 tick(60fps でほぼ 1 フレーム)
        {"ligature.split.popScale", &T::ligatureSplitPopScale, 0.7f, 0.7f, 0, 10, "", 1},
        {"ligature.split.glowMs", &T::ligatureSplitGlow, 200, 200, 0, 5000, "ms", kMsToTicks},
        {"ligature.split.intensity", &T::ligatureSplitIntensity, 1, 1, 0, 20, "", 1},
        {"ligature.split.rainbow", &T::ligatureSplitRainbow, 0, 0, 0, 1, "", 1},
        {"ligature.split.sparks", &T::ligatureSplitSparks, 5, 5, 0, 200, "", 1},
        {"ligature.split.separate", &T::ligatureSplitSeparate, 1, 1, 0, 3, "", 1},
        {"ligature.split.settleMs", &T::ligatureSplitSettle, 166, 166, 0, 5000, "ms", kMsToTicks},
        {"erase.fadeMs", &T::eraseFade, float(20 / kMsToTicks), float(20 / kMsToTicks), 0, 5000, "ms", kMsToTicks},
        {"erase.startLight", &T::eraseStartLight, 0.5f, 0.5f, 0, 1, "", 1},
        {"move.follow", &T::follow, 0.4f, 0.4f, 0.01f, 1, "", 1},
        {"cursor.settleMs", &T::cursorSettle, float(10 / kMsToTicks), float(10 / kMsToTicks), 0, 1000, "ms", kMsToTicks},
        {"cursor.hideGraceMs", &T::cursorHideGrace, 250, 250, 0, 5000, "ms", kMsToTicks},
    };
    return entries;
}

// settings.ini の [tuning]・[tuning.linear]・[tuning.srgb] に書かれた値(書いた単位のまま)
struct TuningValues {
    std::map<std::string, float> common, linear, srgb;
    std::vector<std::string> unknown;   // 表に無いキー(書き間違い)。読み直したときに知らせる
    bool operator==(const TuningValues&) const = default;
};

// 描き方(光の量か)に合わせて、既定の値に [tuning]、その描き方の節の順に重ねる。範囲の外の値は収める
inline Tuning ResolveTuning(const TuningValues& values, bool linear) {
    Tuning t;
    for(const TuningEntry& e : TuningEntries()) {
        float v = linear ? e.linear : e.srgb;
        const auto& mode = linear ? values.linear : values.srgb;
        if(auto it = values.common.find(e.key); it != values.common.end()) v = it->second;
        if(auto it = mode.find(e.key); it != mode.end()) v = it->second;
        v = v < e.min ? e.min : (v > e.max ? e.max : v);
        t.*e.field = (float)(v * e.scale);
    }
    return t;
}

inline Tuning::Tuning() {
    for(const TuningEntry& e : TuningEntries()) this->*e.field = (float)(e.linear * e.scale);
}

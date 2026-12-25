// SPDX-License-Identifier: Apache-2.0
// display.h — 描画の層がコアロジック(App)に見せる顔。
// コアロジックは「何を描くか」(端末の真実・表示の状態・選択・変換中の文字列)を渡すだけで、
// どう描くか(Windows では Direct2D / DirectWrite / Direct3D 11。win32/renderer.*)は知らない
#pragma once
#include "tuning.h"
#include "animation.h"
#include "ime.h"
#include "screen.h"
#include "selection.h"

// 設定画面の値から決まる、描き方の強さ
struct DisplayLook {
    float flareIntensity = 0.6f;     // レンズフレアの強さ(0 で無効)
    float cursorIntensity = 1.0f;    // カーソルの明るさ(HDR の倍率)
    float exposureStrength = 2.6f;   // 目の慣れ(明るい時に暗く。0 で無効)
    float brightenStrength = 0.3f;   // 目の慣れ(暗い時に明るく。0 で無効)
    // 画面の明るさ: トーンマッピングの前に、背景色を基準にかける倍率(背景の黒は持ち上げない)。
    // 1 を超えると、文字は明るく、光る効果はトーンカーブの肩でなめらかに飽和する(HDR の中間値を使う)
    float toneBrightness = 1.0f;
    // 光をリニア(光の量)で計算するか。外すと、ガンマのかかった値のまま計算する(見比べ用)
    bool linearLight = true;
    BoldStyle boldStyle = BoldStyle::Light;   // 太字の表し方
    Tuning tune;   // 細かい調整の値(settings.ini の [tuning]。描き方に合わせて決めたもの)
};

// 調査用の集計(AHRT_ANIMLOG で記録する)
struct DisplayStats {
    double drawMs = 0;          // 直前のフレームの描画全体
    double endDrawMs = 0;       // そのうち GPU への送り出し
    int glyphs = 0;             // 描いた文字の数
    float exposure = 1;         // いまの露出
    float bright = 0;           // 明るい部分の平均
    float luma = 0;             // 画面全体の明るさの平均
    float around = -1;          // カーソルのまわりの明るさの平均(カーソルが無ければ -1)
};

class Display {
public:
    virtual ~Display() = default;
    // 1フレーム描いて画面に出す
    virtual void Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection) = 0;
    // 次のフレームを描いてよくなるまで待つ(合図を待たずに描くと、表示の遅れが溜まる)
    virtual void WaitForFrame() = 0;
    // 画面の中身が変わるフレームを描く前に呼ぶ(露出の測りが追いつくまで描き続けさせる)
    virtual void ExpectChange() = 0;
    // 目の慣れの時間の進み方(アニメーションの速さ・スローに合わせる)
    virtual void SetTimeScale(float scale) = 0;
    // 変換中の文字列の動きが続いているか / 露出が動いているか(どちらも、描き続ける理由)
    virtual bool CompositionAnimating() const = 0;
    virtual bool ExposureAdapting() const = 0;
    // IME の変換中の文字列(または、確定してシェルへ送った文字列)。空なら描かない
    virtual void SetComposition(const CompositionView& composition) = 0;
    // 画面の持ち上げ(VisualTerminal::LiftPx)に合わせて描けるか。false なら、App は持ち上げない
    virtual bool SupportsLift() const { return false; }
    // IME で文字を作るモード(ひらがななど)か。カーソルの色を変える
    virtual void SetImeOn(bool on) = 0;
    virtual bool ImeOn() const = 0;
    virtual bool SetCellMetrics(const CellMetrics& cell) = 0;
    virtual void SetLook(const DisplayLook& look) = 0;
    // 文字のインクの中心(花火を出す位置)と、カラーの絵文字の主な色(花火の色)
    virtual void InkCenter(char32_t ch, int cells, float& cx, float& cy) = 0;
    virtual int Palette(char32_t ch, Color* colors, int max) = 0;
    // 合字: 半角の文字の並びの、文字ごとの形(VisualTerminal::shapeRun)。合字の無い描き方では何もしない(全部 0)
    virtual void ShapeRun(const char32_t* text, int n, int style, uint16_t* forms) {
        (void)text; (void)style;
        for(int i = 0; i < n; ++i) forms[i] = 0;
    }
    virtual DisplayStats Stats() const = 0;
    // このフレームで表示の状態を進めるのにかかった時間(ms)。フレームのグラフの処理時間に足す
    virtual void NoteTickMs(double) {}
    // 書き出し中: 描画の動き(ミニマップの出入り、IME の文字列の動き、目の慣れなど)を、実際の時刻の代わりに
    // この時刻(秒。App::Now)で進める。呼ばれなければ実際の時刻のまま
    virtual void SetVirtualTime(double) {}
};

// renderer.h — Direct2D / DirectWrite による描画
//
// Visual層(animation.h)が並べた「描く文字の一覧」と、端末の真実(セルの背景、選択、カーソル)を描く。
// アニメーションの計算はしない。
//
//   * 文字は、文字とフォントの種類ごとに DirectWrite のレイアウトを1回だけ作ってキャッシュする。
//     そのとき、実際にインクが乗る範囲(GetOverhangMetrics)も測り、その中心を拡大の支点にする。
//   * 色は不透明度つきで描く(下の文字や背景と重なる)。
//   * 座標は px(描画先の DPI を 96 に固定し、DIP = px にしている)。
#pragma once
#include "common.h"
#include "animation.h"
#include "screen.h"
#include "selection.h"
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <unordered_map>
#include <vector>

class Renderer {
public:
    // ファクトリとフォントを用意する。描画先(ウィンドウ)は最初の Draw で作る
    bool Init(HWND hwnd);
    void Resize(int width, int height);
    void Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection);
    void Release();
    ~Renderer() { Release(); }

    // 文字のインクの中心(セルの左上から)。Visual層が花火を文字の中心から出すのに使う
    void InkCenter(char32_t ch, int cells, float& cx, float& cy);

    // 直前の Draw の集計。調査用(VTTERM_ANIMLOG で記録できる)
    double lastDrawMs = 0;          // Draw 全体
    double lastEndDrawMs = 0;       // そのうち EndDraw(GPU への送り出しと、垂直同期の待ち)
    int lastGlyphs = 0;

private:
    enum FontKind { Narrow, Wide, Symbol, FontKindCount };

    // 1文字ぶんの形。セルの左上を原点にした値
    struct GlyphShape {
        IDWriteTextLayout* layout = nullptr;
        float originY = 0;          // レイアウトの上端(ベースラインを半角フォントにそろえる)
        float inkCX = 0, inkCY = 0; // インクの範囲の中心(拡大の支点)
        // セルに収めるための縮小率(1 = そのまま)。半角の ★ など、フォントに無い字を
        // DirectWrite が別のフォントで代わりに描くと、セルからはみ出すことがあるため
        float fit = 1.0f;
    };

    bool CreateTarget();
    void DiscardTarget();
    const GlyphShape& Shape(char32_t ch, int cells);
    static FontKind KindOf(char32_t ch, int cells);
    float EmSizeForHeight(const wchar_t* family, float height);

    HWND hwnd_ = nullptr;
    ID2D1Factory* factory_ = nullptr;
    ID2D1HwndRenderTarget* target_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    // 加算合成に使う(Windows 8 以降)。取れなければ、パーティクルはふつうの重ね方で描く
    ID2D1DeviceContext* context_ = nullptr;
    std::vector<ParticleDraw> particles_;   // 毎フレーム使い回す
    IDWriteFactory* dwrite_ = nullptr;
    IDWriteTextFormat* formats_[FontKindCount] = {};
    float baseline_ = 0;            // セルの上端から、半角フォントのベースラインまで
    std::unordered_map<uint64_t, GlyphShape> shapes_;   // key = ch | kind << 32
    std::vector<GlyphDraw> list_;   // 毎フレーム使い回す
    LARGE_INTEGER frequency_{};
};

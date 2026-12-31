// SPDX-License-Identifier: Apache-2.0
// renderer.h — macOS の描画: CoreText で文字の形を作り、Metal で HDR(FP16)の絵に描いて、後処理で光らせる
//
// Windows の win32/renderer.*(Direct2D / DirectWrite / Direct3D 11)と同じ流れを、Metal で行う。
//   1. 描くもの(セルの背景・文字・火花・ベル・カーソル・IME の文字列など)を、四角形の並び(Quad)にする。
//      文字は CoreText で一度だけ白黒の濃さの絵(アトラス)にし、色と明るさの倍率をかけて描く。
//      カラーの絵文字は、色のある絵(RGBA8、sRGB)を別のアトラスに置く。
//      FP16 の絵(scene)に描く。色は 1.0 を超えてよい(HDR)。
//   2. 後処理(win32/renderer.cpp の HLSL を MSL に書き直したもの): ベルの光漏れ → 明るい部分の取り出しと縮小 →
//      レンズフレア → 露出の測り → 拡大しながら足し戻す(ブルーム) → 合成とトーンマッピング。
//   3. 窓の CAMetalLayer に出す(SDR。BGRA8、sRGB)。
//
//   * 座標は px(ポイントではない)。Retina では、CellMetrics に拡大率を掛けた px が入っている。
//   * アニメーションの計算はしない(animation.h の VisualTerminal が並べたものを描くだけ)。
#pragma once
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <CoreText/CoreText.h>
#include "../display.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class MetalRenderer : public Display {
public:
    ~MetalRenderer() override;
    // デバイス・シェーダー・フォントを用意する。layer は窓の描き先(nil なら、画面に出さずに描く: 書き出し用)
    bool Init(CAMetalLayer* layer, const CellMetrics& cell, int width, int height);
    void Resize(int width, int height);
    int Width() const { return width_; }
    int Height() const { return height_; }

    // フォントの名前・文字の高さ・行間(px)から、セルの大きさを測る。入っていないフォントは既定のフォントにする
    static CellMetrics MeasureCell(const std::wstring& narrowFont, const std::wstring& wideFont,
                                   int fontHeight, int lineGap);
    // macOS の既定のフォント(半角・全角)
    static const wchar_t* DefaultNarrowFont();
    static const wchar_t* DefaultWideFont();

    // Display
    void Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection) override;
    void WaitForFrame() override {}
    void ExpectChange() override { settleFrames_ = kReadbackCount + 1; }
    bool SupportsLift() const override { return true; }
    void SetTimeScale(float scale) override { exposureTimeScale_ = scale; }
    bool CompositionAnimating() const override { return compAnimating_; }
    bool ExposureAdapting() const override {
        return exposure_ != exposureTarget_ || gain_ != gainTarget_ || settleFrames_ > 0 ||
               (minimapWant_ ? minimapFade_ < 1.0f : minimapFade_ > 0.0f) ||
               (minimapFade_ > 0.0f && std::fabs(minimapBandLevel_ - MinimapBandTarget()) > 0.005f) || badgeT_ >= 0.0f ||
               handleMoving_;   // 選択の端の光が動いている
    }
    void SetComposition(const CompositionView& c) override { composition_ = c; }
    void SetImeOn(bool on) override { imeOn_ = on; }
    bool ImeOn() const override { return imeOn_; }
    bool SetCellMetrics(const CellMetrics& cell) override;
    void SetLook(const DisplayLook& look) override;
    void InkCenter(char32_t ch, int cells, float& cx, float& cy) override;
    int Palette(char32_t ch, Color* colors, int max) override;
    // 合字: 半角の文字の並びを CoreText で並べ(フォントの calt・liga がかかる)、文字ごとの形
    // (字形の番号。その文字だけのときと同じなら 0。前の文字とまとめて 1 つの字形になったら kHiddenForm)を返す
    void ShapeRun(const char32_t* text, int n, int style, uint16_t* forms) override;
    DisplayStats Stats() const override;
    void NoteTickMs(double ms) override { tickMs_ = ms; }
    void SetVirtualTime(double seconds) override { virtualTime_ = true; virtualSeconds_ = seconds; }

    // 書き出し: 次に描くフレームを PNG に保存する。保存できたかは LastFrameSaved()
    void RequestFramePng(const std::string& path) { framePath_ = path; }
    bool LastFrameSaved() const { return frameSaved_; }
    // 書き出し中は、画面に出さない(描けるだけ速く進める)
    bool exportMode = false;

    // HDR(EDR)。potential: 窓のある画面が出せる白の何倍までの光か(NSScreen の maximumPotential…)、
    // current: いまの明るさで出せる倍率(maximumExtended…。画面の明るさで変わる)。1 なら SDR の画面。
    // HDR で出すかを決め直し、HDR と SDR が切り替わったら札を出す。毎フレーム呼んでよい。
    // 切り替わったか、上限の明るさが目に見えて変わったら true(タイトルの {hdr} を付け直す)
    bool RefreshHdr(double potential, double current);
    bool HdrActive() const { return hdr_; }
    bool DisplayHdr() const { return displayHdr_; }
    float HdrWhite() const { return hdrWhite_; }   // ふつうの白(EDR の値。1 = SDR の白)
    float HdrPeak() const { return hdrPeak_; }     // いちばん明るい光の上限(同じ単位)
    // HDR か SDR かの札を、窓の右上に数秒出す
    void ShowHdrBadge() { badgeT_ = 0.0f; badgeLast_ = -1; }

    // 窓の絵の保存(capture.h)。次に描くフレームを base(拡張子の前までのパス)に保存し、終わったら captured を呼ぶ
    void RequestCapture(const std::string& base) { captureBase_ = base; }
    std::function<void(bool ok, const std::string& summary)> captured;

    // ミニマップ(スクロールバッファをさかのぼって見ている間、右端に出る全体の縮小)
    void SetMinimapDragging(bool dragging) { minimapDragging_ = dragging; }
    bool MinimapLineAt(int x, int y, bool clampY, int& line) const;

private:
    // --- 描くものの並び -----------------------------------------------------------------
    // 1 つの四角形の頂点(シェーダーの QuadVertex と同じ並び)
    struct Vertex {
        float x, y, u, v;
        float r, g, b, a;
        float kind, param, clipTop, clipBottom;
        float e0, e1, e2, e3;
    };
    enum Kind { kRect = 0, kGlyph = 1, kEmoji = 2, kDisc = 3, kGlow = 4, kRoundRect = 5, kImage = 6 };
    enum Blend { kOver = 0, kAdd = 1 };
    enum Image { kNoImage = 0, kMinimapImage = 1, kMinimapGlowImage = 2 };
    struct Batch { Blend blend; Image image; size_t first, count; };
    struct Layer {
        std::vector<Vertex> vertices;
        std::vector<Batch> batches;
        void Clear() { vertices.clear(); batches.clear(); }
        bool Empty() const { return vertices.empty(); }
    };
    struct Rgb3 { float r, g, b; };
    // 四角形の 4 隅(左上・右上・左下・右下の順)と、その uv
    struct Corners { float x[4], y[4]; };
    struct Clip { float top, bottom; };
    // 画面の持ち上げ(VisualTerminal::LiftPx)。PushQuad が四角形と切り抜きの範囲を、この px だけ上へずらす。
    // 画面に付いたもの(ベル、ミニマップ)と、シーン以外(HDR の札)を描く間は 0
    float lift_ = 0;
    static constexpr Clip kNoClip{-1e9f, 1e9f};
    void PushQuad(Layer& layer, const Corners& p, const float uv[4][2], Rgb3 color, float alpha, Kind kind,
                  Blend blend, Image image = kNoImage, float param = 0, Clip clip = kNoClip,
                  float e0 = 0, float e1 = 0, float e2 = 0, float e3 = 0);
    void FillRect(Layer& layer, float x0, float y0, float x1, float y1, Rgb3 color, float alpha, Blend blend);
    // 中心 (cx, cy)、半径 r の円(芯)と淡い光。stretch / thin / angle は飛ぶ向きに伸ばした形(度)
    void FillDisc(Layer& layer, float cx, float cy, float r, Rgb3 color, float alpha,
                  float stretch = 1, float thin = 1, float angle = 0);
    void FillGlow(Layer& layer, float cx, float cy, float inner, float outer, Rgb3 color, float peak,
                  float stretch = 1, float thin = 1, float angle = 0);
    static Corners Transformed(float x0, float y0, float x1, float y1, float cx, float cy,
                               float sx, float sy, float angleDeg);

    // --- 文字の形 ----------------------------------------------------------------------
    enum FontKind { Narrow, Wide, Symbol, Emoji, FontKindCount };
    static constexpr int kStyleHeavy = 1, kStyleItalic = 2, kStyleCount = 4;
    static constexpr float kEmojiSupersample = 2.0f;
    struct GlyphShape {
        bool empty = true;          // 描く絵が無い(空白、見た目の無い文字)
        bool emoji = false;         // 色のある絵(絵文字のアトラス)
        int ax = 0, ay = 0, aw = 0, ah = 0;   // アトラスの中の位置と大きさ(画素)
        float ox = 0, oy = 0;       // 絵の左上の、セルの左上からの位置(px)
        float scale = 1;            // 絵の 1 画素が何 px か(絵文字は 1 / kEmojiSupersample)
        float inkCX = 0, inkCY = 0; // インクの範囲の中心(拡大の支点)
        float fit = 1.0f;           // セルに収めるための縮小率
        int colorCount = 0;         // 絵文字の主な色(花火の色)
        Color colors[4] = {};
        float shares[4] = {};
    };
    static FontKind KindOf(char32_t ch, int cells);
    const GlyphShape& Shape(char32_t ch, int cells, int style = 0);
    // 合字の形(半角フォントの字形の番号)。送り幅をセルの真ん中に置く
    static constexpr uint16_t kHiddenForm = 0xFFFF;   // 何も描かない(前の文字の字形にまとめられた)
    const GlyphShape& FormShape(uint16_t glyph, int style);
    // 描く文字の形(合字の形なら、その字形)と書体
    const GlyphShape& ShapeOf(const GlyphDraw& d, int style);
    int StyleOfBits(int bits) const;   // VisualTerminal::shapeRun の style(1 = 太字、2 = 斜体)から
    // 形の絵を作ってアトラスに置く。left〜bottom: インクの範囲(セルの左上から px)。penX: ベースラインの左端の x。
    // draw(ctx, pen): CoreGraphics の座標の pen(ベースラインの左端)に描く。アトラスが埋まったら false
    bool Raster(GlyphShape& shape, bool emoji, float left, float top, float right, float bottom, float pad, float penX,
                const std::function<void(CGContextRef ctx, CGPoint pen)>& draw);
    bool CreateFonts();
    void ReleaseFonts();
    // アトラス(棚に左から詰める)
    struct Atlas {
        id<MTLTexture> texture = nil;
        int width = 0, height = 0, x = 0, y = 0, rowHeight = 0;
        bool Alloc(int w, int h, int& ox, int& oy);
        void Reset() { x = y = rowHeight = 0; }
    };
    bool CreateAtlases();
    Atlas glyphAtlas_, emojiAtlas_;
    bool atlasFull_ = false;   // 足りなくなった。次のフレームの初めに、覚えた形を捨てて詰め直す
    CTFontRef fonts_[kStyleCount][FontKindCount] = {};
    bool synthBold_[FontKindCount] = {};   // 太字の書体が無い(線を太らせて描く)
    float baseline_ = 0;
    float underlineTop_ = 0, underlineThickness_ = 1;
    std::unordered_map<uint64_t, GlyphShape> shapes_;

    // --- 描画(DrawScene の中身) ------------------------------------------------------
    void BuildScene(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection);
    void DrawGlyph(Layer& layer, const GlyphShape& shape, float x, float y, float scale, Rgb3 color, float alpha,
                   Blend blend, Clip clip = kNoClip);
    // 端末の文字を描く: セルに収める縮小(shape.fit)はインクの中心を支点に、効果の拡大(d.look.scale)は
    // d.pivot なら合字の全体の真ん中を支点にする(セルごとの支点だと、つながった形がばらける)
    void DrawTerminalGlyph(Layer& layer, const GlyphShape& shape, const GlyphDraw& d, Rgb3 color, float alpha,
                           Blend blend, Clip clip);
    void DrawUnderlines(const TerminalScreen& screen);
    void StepMinimapFade(bool want);
    void DrawMinimap(const TerminalScreen& screen, const Selection& selection, bool active);
    void DrawMinimapGlow();
    // 選択の端: マウスが近づくと細い縦の光が現れ、つかむと伸びて明るくなる(win32/renderer.cpp と同じ)
    void DrawSelectionHandle(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection);
    Rgb3 Col(Color c, float intensity = 1.0f) const;
    float MinimapBandTarget() const { return minimapDragging_ ? tune_.minimapBandDrag : tune_.minimapBand; }
    double NowSeconds() const;

    Layer scene_, dark_, bold_;   // HDR の絵、太字の闇の絵、太字の光(とミニマップの光)の絵
    std::vector<GlyphDraw> list_;
    std::vector<ParticleDraw> particles_;
    std::vector<CompositionCell> compCells_;

    // --- Metal ---------------------------------------------------------------------------
    struct RenderTexture {
        id<MTLTexture> texture = nil;
        int width = 0, height = 0;
    };
    bool CreatePipelines();
    bool CreateSizeDependent();
    RenderTexture MakeTarget(int width, int height, MTLPixelFormat format = MTLPixelFormatRGBA16Float);
    void EncodeLayer(id<MTLCommandBuffer> cb, Layer& layer, const RenderTexture& target, bool clear,
                     MTLClearColor clearColor, bool overlay = false);
    void FullscreenPass(id<MTLCommandBuffer> cb, id<MTLRenderPipelineState> pipeline, const RenderTexture& target,
                        const RenderTexture* src, const RenderTexture* src2 = nullptr,
                        const RenderTexture* src3 = nullptr, const RenderTexture* src4 = nullptr);
    void PostProcess(id<MTLCommandBuffer> cb);
    void MeasureExposure(id<MTLCommandBuffer> cb);
    // HDR
    bool SetBackFormat(bool hdr);
    MTLPixelFormat OutputFormat() const { return hdr_ ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm; }
    void DrawHdrBadge();
    bool hdr_ = false, displayHdr_ = false;
    float hdrWhite_ = 1.0f, hdrPeak_ = 1.0f;
    float badgeT_ = -1.0f;      // 札が出てからの秒数(負なら出ていない)
    double badgeLast_ = -1;
    Layer overlay_;             // 後処理の後の絵に、じかに重ねるもの(札)
    std::string captureBase_;

    CAMetalLayer* layer_ = nil;
    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLLibrary> library_ = nil;
    id<MTLRenderPipelineState> quadPipelines_[2] = {};   // [Blend]
    id<MTLRenderPipelineState> prefilterPs_ = nil, downsamplePs_ = nil, upsamplePs_ = nil, maxDownPs_ = nil,
                               flarePs_ = nil, measurePs_ = nil, compositePs_ = nil;
    id<MTLRenderPipelineState> upsampleAddPs_ = nil, leakAddPs_ = nil, copyAddPs_ = nil, compositeHdrPs_ = nil;
    id<MTLRenderPipelineState> overlayPipelines_[2] = {};   // 後処理の後の絵に重ねる [0: SDR(BGRA8) 1: HDR(FP16)]
    id<MTLSamplerState> linear_ = nil;
    id<MTLTexture> dummy_ = nil;    // 読まないスロットに入れる 1×1 の黒
    id<MTLTexture> minimapTexture_ = nil, minimapGlowTexture_ = nil;
    int width_ = 1, height_ = 1;
    CellMetrics cell_;

    RenderTexture sceneRt_, darkRt_, boldRt_, output_;
    static constexpr int kBloomLevels = 6;
    RenderTexture bloom_[kBloomLevels], effect_[kBloomLevels], darkChain_[kBloomLevels];
    RenderTexture* effectChain_ = bloom_;
    RenderTexture flareSource_, flare_, measure_;
    float passLightScale_ = -1.0f;
    float passDark_ = 0;
    bool hasDark_ = false, hasBold_ = false;

    // ベルの光漏れ(シェーダーの Leak と同じ並び)
    struct LeakParams {
        float shape[2][4] = {};
        float misc[2][4] = {};
        float color[2][4] = {};
        float time = 0;
        float active = 0;
        float pad[2] = {};
    };
    static_assert(sizeof(LeakParams) == 112, "LeakParams must match the shader");
    LeakParams leak_;
    ShockWave shock_;       // ベルの爆風(合成のときに絵をずらす)

    // 露出(目の慣れ)。win32/renderer.h と同じ考え方
    static constexpr int kReadbackCount = 3;
    id<MTLBuffer> readback_[kReadbackCount] = {};
    std::shared_ptr<std::atomic<int>> readbackState_[kReadbackCount];   // 0: 空 1: GPU が書いている 2: 読める
    int readbackNext_ = 0;
    static constexpr float kMinExposure = 0.2f;
    static constexpr float kRecoverSeconds = 0.067f;
    static constexpr float kBrightenReference = 0.04f;
    static constexpr float kAroundCols = 20.0f, kAroundRows = 2.5f;
    static constexpr int kAroundLevel = 2;
    static constexpr float kBrightenAroundReference = 0.08f;
    static constexpr float kGainSeconds = 1.0f;
    float measured_ = 0, measuredLuma_ = 0, measuredAround_ = -1;
    bool around_ = false;
    float aroundX_ = 0, aroundY_ = 0;
    float gain_ = 1.0f, gainTarget_ = 1.0f;
    float exposure_ = 1.0f, exposureTarget_ = 1.0f;
    int settleFrames_ = 0;
    double lastExposure_ = -1;
    float exposureTimeScale_ = 1.0f;

    // 見た目の設定(DisplayLook)
    float flareIntensity_ = 0.6f, cursorIntensity_ = 1.0f, exposureStrength_ = 2.6f, brightenStrength_ = 0.3f;
    float toneBrightness_ = 1.0f;
    bool linearLight_ = true;
    BoldStyle boldStyle_ = BoldStyle::Light;
    Tuning tune_;

    // IME
    bool imeOn_ = false;
    CompositionView composition_;
    double lastScene_ = -1;
    bool wasComposing_ = false, hadTarget_ = false, compAnimating_ = false;
    float compShift_ = 0, underlineEnd_ = 0, targetStart_ = 0, targetEnd_ = 0, glint_ = 0, pulse_ = 0;
    CompositionView lastComp_;
    float compIdle_ = 0;

    // ミニマップ
    std::vector<uint16_t> minimapPixels_, minimapGlowPixels_;
    int minimapW_ = 0, minimapH_ = 0;
    bool minimapShown_ = false;
    float minimapRect_[4] = {};   // left, top, right, bottom
    int minimapTotal_ = 0;
    bool minimapWant_ = false;
    float minimapFade_ = 0.0f;
    double minimapLast_ = -1;
    bool minimapDragging_ = false;
    float minimapBandLevel_ = 0.0f, minimapDt_ = 0.0f;
    bool minimapGlowPending_ = false, minimapGlowAny_ = false;
    float minimapGlowRect_[4] = {}, minimapBandRect_[4] = {};
    float minimapSelectionRect_[4] = {};   // 選択した範囲(無ければ高さ 0)
    float minimapEase_ = 0.0f;

    // 選択の端の光
    float handleLevel_ = 0.0f;               // 0: 消えている、kHandleHover: 近づいた、1: つかんでいる
    float handleX_ = 0.0f, handleY_ = 0.0f;  // その位置(px。端を追いかける)
    int handleEnd_ = 0;                      // どちらの端か
    bool handleMoving_ = false;
    double handleLast_ = -1;

    // 時刻と集計
    bool virtualTime_ = false;
    double virtualSeconds_ = 0;
    double tickMs_ = 0;
    double lastDrawMs_ = 0;
    int lastGlyphs_ = 0;
    std::string framePath_;
    bool frameSaved_ = false;
};

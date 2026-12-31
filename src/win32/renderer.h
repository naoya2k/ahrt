// SPDX-License-Identifier: Apache-2.0
// renderer.h — Direct2D / DirectWrite で HDR に描き、Direct3D 11 でブルームをかけて表示する
//
// Visual層(animation.h)が並べた「描く文字の一覧」と、端末の真実(セルの背景、選択、カーソル)を描く。
// アニメーションの計算はしない。
//
// 流れ(1フレーム):
//   1. Direct2D で、浮動小数(FP16)のテクスチャ(scene)に描く。色は 1.0 を超えてよい(HDR)。
//      文字や火花の明るさの倍率(GlyphLook::intensity など)で、1.0 を超える明るさを出す。
//      加算合成の火花は、重なるほど 1.0 を超えて明るくなる。
//   2. Direct3D 11 の後処理(ブルーム):
//      明るい部分(1.0 前後から上)だけを取り出して縮小 → 6段まで縮小を重ねる →
//      テント状のフィルタで拡大しながら1段ずつ足し戻す → 元の絵に足す。
//      レンズフレア: 縮小した明るい部分を、画面の中心を挟んだ反対側にゴーストとして映し、
//      ハローの輪と色収差をつけて足す。
//   3. トーンマッピング: 0.8 以下はそのまま、それより明るい所はなめらかに 1.0 へ収める。
//      ふつうの文字の色は変わらず、明るすぎる所だけが光のにじみになる。
//   4. フリップ方式のスワップチェーンへ出す。溜めるフレームは1枚(遅延を増やさない)。
//
//   * 文字は、文字とフォントの種類ごとに DirectWrite のレイアウトを1回だけ作ってキャッシュする。
//     そのとき、実際にインクが乗る範囲(GetOverhangMetrics)も測り、その中心を拡大の支点にする。
//   * 描画先が浮動小数なので、文字のアンチエイリアスは ClearType ではなくグレースケール。
//   * 座標は px(Direct2D の DPI を 96 に固定し、DIP = px にしている)。
#pragma once
#include "win32.h"
#include <algorithm>
#include "../display.h"
#include "../minimap.h"
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_6.h>
#include <unordered_map>
#include <vector>

class Renderer : public Display {
public:
    // デバイス、スワップチェーン、シェーダー、フォントを用意する。フォントとセルの大きさは cell のもの
    bool Init(HWND hwnd, const CellMetrics& cell);
    const CellMetrics& Cell() const { return cell_; }
    // セルの大きさ・フォントを変える(フォントの書式と、文字の形の覚えを作り直す)
    bool SetCellMetrics(const CellMetrics& cell) override;
    // フォントの名前・文字の高さ・行間から、セルの大きさを測る(窓を作る前にも使えるよう、単独で測る)。
    // 入っていないフォントは既定のフォントにする。セルの幅は半角フォントの送り幅、高さは文字の高さ + 行間
    static CellMetrics MeasureCell(const std::wstring& narrowFont, const std::wstring& wideFont,
                                   int fontHeight, int lineGap);
    // 入っているフォントのファミリー名(英語の名前。無ければ最初の名前)を、名前の順に並べる。
    // mono: 等幅のフォント。japanese: 「あ」と「漢」を持つフォント(縦書き用の @ で始まる名前は除く)
    static void ListFonts(std::vector<std::wstring>& mono, std::vector<std::wstring>& japanese);
    void Resize(int width, int height);
    // 1フレーム描いて画面に出す(垂直同期に合わせて出す)
    void Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection) override;
    void Release();
    ~Renderer() { Release(); }

    // 次のフレームを描いてよくなったら合図になるハンドル(溜めるフレームを1枚にするため)。
    // メッセージループはこれを待ってから描く
    HANDLE FrameWaitHandle() const { return frameWait_; }

    // 合図を待つ(メッセージループ以外から描くとき用。ドラッグ中の WM_PAINT など)。
    // 待たずに描いて画面に出すと、合図の数がずれて増えていき、その後のフレームが画面の更新を
    // 待たずに先へ溜まって、入力から表示までが遅れたままになる
    void WaitForFrame() override {
        if(frameWait_) WaitForSingleObjectEx(frameWait_, 100, TRUE);
    }

    // 文字のインクの中心(セルの左上から)。Visual層が花火を文字の中心から出すのに使う
    void InkCenter(char32_t ch, int cells, float& cx, float& cy) override;
    // カラーの絵文字の主な色(最大 max 個)。ふつうの文字なら 0。Visual層が花火の色に使う。
    // 描いている途中(Draw の中)では呼ばない(絵文字の絵を作るのに、自分で描き始めるため)
    int Palette(char32_t ch, Color* colors, int max) override;
    // 合字: 半角の文字の並びを、フォントの前後の文字による形の置き換えをかけて並べ、文字ごとの形
    // (字形の番号。その文字だけのときと同じなら 0)を返す。style は 1 = 太字、2 = 斜体
    void ShapeRun(const char32_t* text, int n, int style, uint16_t* forms) override;

    // ブルーム(しきい値・幅・強さ)とレンズフレア(ゴーストの間隔・ハロー・色収差・大きさによる弱め)の細かい値は
    // tune(tuning.h)にある。光の量で描くときは、にじみの薄い裾がガンマで明るく見える(光の量の 0.05 は、
    // ガンマで約 0.25)ので、にじみの強さとフレアを下げた値が既定になっている
    // レンズフレアの強さ(設定の「レンズフレアの強さ」から。0 で無効)
    float flareIntensity = 0.6f;

    // 露出(目の慣れ)。明るい効果(花火・ベルなど、しきい値を超えて光る所)の量に応じて全体を暗くする。
    // 強さ 0 で無効。露出 = 1 / (1 + 強さ × √明るい部分の平均)、ただし kMinExposure より下げない
    float exposureStrength = 2.6f;
    // 全体が暗いときに明るくする強さ(画面が真っ暗に近いとき、1 + これ 倍)。0 で無効
    float brightenStrength = 0.3f;
    float exposureTimeScale = 1.0f;     // 目の慣れの時間の進み方(アニメーションの速さ・スローに合わせる)
    float Exposure() const { return exposure_ * gain_; }
    float ExposureMeasured() const { return measured_; }
    float BrightnessMeasured() const { return measuredLuma_; }
    float BrightnessAroundCursor() const { return measuredAround_; }
    // 露出が動いている(または、測りの読み出しが追いつくのを待っている)間は描き続ける
    bool ExposureAdapting() const override {
        return exposure_ != exposureTarget_ || gain_ != gainTarget_ || settleFrames_ > 0 || badgeT_ >= 0.0f ||
               (minimapWant_ ? minimapFade_ < 1.0f : minimapFade_ > 0.0f) ||   // ミニマップが出入りしている
               (minimapFade_ > 0.0f && std::fabs(minimapBandLevel_ - MinimapBandTarget()) > 0.005f) ||   // 帯が落ち着いていない
               handleMoving_;   // 選択の端の光が動いている
    }
    // 画面の中身が変わるフレームを描く前に呼ぶ。測りは数フレーム遅れて読めるので、そのぶん描き続けさせる
    void ExpectChange() override { settleFrames_ = kReadbackCount + 1; }

    // カーソルの明るさ(HDR の倍率。1 を超えるとブルームで光る。設定画面で変える)
    float cursorIntensity = 1.0f;
    // IME で文字を作るモード(ひらがななど)か。カーソルの色を変える
    bool imeOn = false;
    // IME の変換中の文字列(on-the-spot)。カーソルの位置から、端末の文字の上に重ねて描く
    CompositionView composition;
    // 変換中の動き(後ろの文字の押しのけ、下線の伸び、変換中の文節の移り、光の走り)が続いているか。
    // 続いている間は、端末の内容が変わらなくても描き続ける
    bool CompositionAnimating() const override { return compAnimating_; }
    bool SupportsLift() const override { return true; }

    // Display の残り(コアロジックから値を受け取る)
    void SetTimeScale(float scale) override { exposureTimeScale = scale; }
    void SetComposition(const CompositionView& c) override { composition = c; }
    void SetImeOn(bool on) override { imeOn = on; }
    bool ImeOn() const override { return imeOn; }
    void SetLook(const DisplayLook& look) override {
        flareIntensity = look.flareIntensity;
        cursorIntensity = look.cursorIntensity;
        exposureStrength = look.exposureStrength;
        brightenStrength = look.brightenStrength;
        toneBrightness = look.toneBrightness;
        linearLight = look.linearLight;
        boldStyle = look.boldStyle;
        if(look.tune.hdrEnable != tune.hdrEnable || look.tune.hdrMaxNits != tune.hdrMaxNits ||
           look.tune.hdrWhiteScale != tune.hdrWhiteScale) hdrDirty_ = true;
        tune = look.tune;
    }
    // HDR で出すかを決め直す(窓のある画面が Windows の HDR か、SDR の白と最大の明るさ、hdr.enable)。
    // HDR と SDR が切り替わったら、スワップチェーンの絵の形と色空間を作り直して true。
    // 窓を別の画面へ動かしたとき・画面の設定が変わったときに呼ぶ(描くときにも、画面の構成が変わっていれば呼ぶ)
    bool RefreshHdr();
    bool HdrActive() const { return hdr_; }
    // ミニマップをドラッグしているか(光の帯を明るくする)
    void SetMinimapDragging(bool dragging) { minimapDragging_ = dragging; }
    // 次に描くフレームを保存する(base: 拡張子の前までのパス)。描き終えたら窓へ WM_AHRT_CAPTURED を送る
    void RequestCapture(const std::wstring& base) { captureBase_ = base; }
    const std::wstring& CaptureSummary() const { return captureSummary_; }
    // 書き出し: 次に描くフレームを、この PNG に保存する(HDR なら SDR の白を白にした絵。capture.h の SaveFramePng)。
    // 保存できたかは LastFrameSaved()
    void RequestFramePng(const std::wstring& path) { framePath_ = path; }
    bool LastFrameSaved() const { return frameSaved_; }
    // 書き出し中: HDR の札を出さず、垂直同期を待たずに出す(描けるだけ速く進める)
    bool exportMode = false;
    // 書き出し中: 描画の動きの時刻(Display::SetVirtualTime)
    void SetVirtualTime(double seconds) override {
        virtualTime_ = true;
        virtualNow_.QuadPart = (LONGLONG)(seconds * (double)frequency_.QuadPart);
    }
    // ミニマップが見せる範囲(App::minimap)。描くたびに、見ている所が入るように合わせる
    MinimapWindow* minimap = nullptr;
    // 窓の中の点 (x, y) が、直前のフレームで描いたミニマップの上か。横のバーは、窓の右端まで当たりにする
    enum MinimapPart { kNoMinimap, kMinimapMap, kMinimapBar };
    MinimapPart MinimapAt(int x, int y) const {
        if(!minimapShown_ || x < minimapRect_.left || y < minimapRect_.top || y > minimapRect_.bottom) return kNoMinimap;
        if(x <= minimapRect_.right) return kMinimapMap;
        return minimapBar_ ? kMinimapBar : kNoMinimap;
    }
    float MinimapTop() const { return minimapRect_.top; }
    float MinimapHeight() const { return std::max(1.0f, minimapRect_.bottom - minimapRect_.top); }
    // HDR か SDR かの札を、窓の右上に数秒出す(起動したとき・設定を読み直したとき。切り替わったときは RefreshHdr が出す)
    void ShowHdrBadge() { badgeT_ = 0.0f; Now(badgeLast_); }
    float HdrWhiteNits() const { return hdrWhite_ * 80.0f; }   // ふつうの白の明るさ(nit)
    float HdrPeakNits() const { return hdrPeak_ * 80.0f; }     // いちばん明るい光の上限(nit)
    Tuning tune;   // 細かい調整の値(tuning.h。settings.ini の [tuning])
    // 光をリニア(光の量)で計算するか(DisplayLook::linearLight)。描く色を光の量に直して描き、
    // 後処理も光の量で行い、最後に sRGB のガンマをかけて出す。外すと、ガンマのかかった値のまま計算する
    bool linearLight = true;
    BoldStyle boldStyle = BoldStyle::Light;   // 太字の表し方(DisplayLook::boldStyle)
    // 画面の明るさ(光そのものの強さ。背景色を基準に、ブルームの元を取り出す前にかける倍率。
    // 明るくすると、ふつうの文字もしきい値を超えてにじむ。DisplayLook::toneBrightness)
    float toneBrightness = 1.0f;
    DisplayStats Stats() const override {
        DisplayStats s;
        s.drawMs = lastDrawMs;
        s.endDrawMs = lastEndDrawMs;
        s.glyphs = lastGlyphs;
        s.exposure = Exposure();
        s.bright = measured_;
        s.luma = measuredLuma_;
        s.around = measuredAround_;
        return s;
    }

    // フレームのグラフ(Ctrl+Shift+F11 で出し入れ)。フレームの間隔と、そのフレームの処理時間(表示の状態を進める +
    // 描く。表示の待ちは含まない)を、窓の右下に流れるグラフにして加算合成で重ねる。描くフレームが無い間
    // (アニメーションが止まっている間)はグラフも止まる
    void SetFrameGraph(bool on);
    bool FrameGraph() const { return frameGraph_; }
    void NoteTickMs(double ms) override { tickMs_ = ms; }

    // 直前の Draw の集計。調査用(AHRT_ANIMLOG で記録できる)
    double lastDrawMs = 0;          // Draw 全体
    double lastEndDrawMs = 0;       // そのうち Direct2D の EndDraw から Present まで(GPU への送り出し)
    int lastGlyphs = 0;
    // GPU のデバイスを失って(ドライバーのリセット、画面の構成の変更など)、描画を作り直した回数。
    // 作り直さないと、窓は動くのに画面が二度と更新されなくなる
    int deviceRecoveries = 0;
    HRESULT lastLostReason = S_OK;   // 失ったときの理由(Present か GetDeviceRemovedReason の値)

private:
    enum FontKind { Narrow, Wide, Symbol, Emoji, FontKindCount };

    // カラーの絵文字の絵。絵文字はフォント自身の色で描かれ、ブラシの色・不透明度が効かないので、
    // 一度だけ画像に描いておき、色の行列のエフェクトで明るさ(HDR の倍率)と不透明度をかけて描く。
    // 打った瞬間の2倍の拡大でもぼやけないよう、kEmojiSupersample 倍の解像度で描く
    struct EmojiSprite {
        ID2D1Bitmap1* bitmap = nullptr;          // ガンマのかかった値(B8G8R8A8)
        ID2D1Bitmap1* linearBitmap = nullptr;    // 光の量(リニア、FP16)に直した絵
        float margin = 0;           // 絵の、セルの外側の余白(px。インクのはみ出しのため)
        int colorCount = 0;         // 主な色(花火の色)
        Color colors[4] = {};
        float shares[4] = {};       // それぞれの色が絵文字の中で占める割合
    };
    static constexpr float kEmojiSupersample = 2.0f;
    EmojiSprite* Sprite(char32_t ch, int cells);   // 無ければ作る(描いている途中では呼ばない)

    // 1文字ぶんの形。セルの左上を原点にした値。
    // ふつうは layout(1文字のレイアウト)で描く。合字の形(字形の番号)は face と glyph で描く
    struct GlyphShape {
        IDWriteTextLayout* layout = nullptr;
        IDWriteFontFace* face = nullptr;   // 合字の形のとき(face は primaryFaces_ のもの。ここでは解放しない)
        UINT16 glyph = 0;
        float emSize = 0;
        float originX = 0;          // 字形の原点(ベースラインの左端)のセルの左端からの位置
        bool Drawable() const { return layout || face; }
        float originY = 0;          // レイアウトの上端(ベースラインを半角フォントにそろえる)
        float inkCX = 0, inkCY = 0; // インクの範囲の中心(拡大の支点)
        // セルに収めるための縮小率(1 = そのまま)。半角の ★ など、フォントに無い字を
        // DirectWrite が別のフォントで代わりに描くと、セルからはみ出すことがあるため
        float fit = 1.0f;
    };

    // 後処理に使う、描画先にも読み出し元にもなるテクスチャ
    struct RenderTexture {
        ID3D11Texture2D* texture = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        int width = 0, height = 0;
    };

    bool CreateDevice();
    bool CreateSizeDependent();     // 窓の大きさで決まるもの(バックバッファ、scene、ブルームの段)
    void ReleaseSizeDependent();
    bool CreateRenderTexture(RenderTexture& rt, int width, int height);
    static void ReleaseRenderTexture(RenderTexture& rt);
    bool CompileShaders();
    void DrawScene(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection);
    void PostProcess();
    void FullscreenPass(ID3D11PixelShader* ps, ID3D11RenderTargetView* target, int width, int height,
                        ID3D11ShaderResourceView* src, int srcWidth, int srcHeight,
                        ID3D11ShaderResourceView* src2 = nullptr, bool additive = false,
                        ID3D11ShaderResourceView* src3 = nullptr, ID3D11ShaderResourceView* src4 = nullptr);
    void DrawDark();
    // 文字の層(闇の絵・太字の光の絵)を描く。list が空なら何もせず false
    struct DarkGlyph;
    bool DrawGlyphLayer(ID2D1Bitmap1* target, std::vector<DarkGlyph>& list);
    bool EnsureLayer(RenderTexture& rt, ID2D1Bitmap1*& bitmap, RenderTexture* chain);
    // 文字を 1 を超える色で描く(1 以下ずつ加算で重ねる。Direct2D は 1 を超える色で縁が壊れるため)
    void DrawTextLight(const GlyphShape& shape, float x, float y, D2D1_COLOR_F color, bool additiveFirst);

    // 描く色(linearLight なら光の量に直す)。intensity は HDR の明るさの倍率(ガンマのかかった値に掛ける)
    D2D1_COLOR_F Col(Color c, float intensity = 1.0f) const;
    float BellBoost() const;
    void FillGlow(D2D1_POINT_2F c, float inner, float outer, float peak, int layers);
    // FillGlow と同じ減り方の淡い光を、あらかじめ作った不透明度の絵(glowMasks_)で 1 回で描く。
    // 火花ごとに円を何枚も描くと、円の形を CPU で作るので、火花が多いとき(Enter の連打など)に遅くなる
    void StampGlow(D2D1_POINT_2F c, float inner, float outer, float peak);
    static constexpr int kGlowMasks = 32, kGlowMaskSize = 128;   // 芯と外の半径の比で 32 通り
    // 花火の火花(光の量の絵のとき): 明るさの倍率、淡い光の半径の倍率、淡い光の濃さの倍率
    // style: 書体の違い(kStyleHeavy | kStyleItalic)。違う書体の字はセルからはみ出してよい(縮めない)
    static constexpr int kStyleHeavy = 1, kStyleItalic = 2, kStyleCount = 4;
    const GlyphShape& Shape(char32_t ch, int cells, int style = 0);
    // 描く文字の形(合字の形なら、その字形)と書体
    const GlyphShape& ShapeOf(const GlyphDraw& d, int style);
    const GlyphShape& FormShape(UINT16 glyph, int style);
    int StyleOf(const GlyphDraw& d) const;
    int StyleOfBits(int bits) const;   // VisualTerminal::shapeRun の style(1 = 太字、2 = 斜体)から
    // 拡大の変換(インクの中心か、合字の真ん中を支点に)
    D2D1::Matrix3x2F ZoomOf(const GlyphDraw& d, const GlyphShape& shape) const;
    // 形を (x, y)(セルの左上)に描く(いまのブラシ・変換のまま)
    void DrawShape(const GlyphShape& shape, float x, float y);
    // 書体ごとの半角フォントの顔(合字の形を描く。合字は、この顔で並べたものだけを使う)
    IDWriteFontFace* primaryFaces_[4] = {};
    void CapturePrimaryFaces();
    std::unordered_map<uint32_t, GlyphShape> formShapes_;   // 合字の形(字形の番号 | 書体 << 16)
    // 下線(セルごとに、同じ形・同じ色の続きをまとめて引く)
    void DrawUnderlines(const TerminalScreen& screen);
    // スクロールバッファをさかのぼって見ている間、右端に出す全体の縮小(ミニマップ)と、見ている範囲の枠
    void DrawMinimap(const TerminalScreen& screen, const Selection& selection, bool active);
    std::vector<uint16_t> minimapPixels_;   // FP16 の RGBA(描く色の表し方: 光の量か、ガンマのかかった値か)
    ID2D1Bitmap1* minimapBitmap_ = nullptr;
    int minimapW_ = 0, minimapH_ = 0;
    bool minimapShown_ = false;        // 直前のフレームで描いたか(クリック・ドラッグの当たり判定用)
    D2D1_RECT_F minimapRect_{};        // その範囲(板の左右と、点の絵の上下)
    bool minimapBar_ = false;          // 全体を表すバーを横に出したか(見せているのが一部だけのとき)
    bool minimapWant_ = false;         // 出しているべきか(さかのぼって見ている)
    float minimapFade_ = 0.0f;         // 出入りの進み(0: 消えている 1: 出ている)
    LARGE_INTEGER minimapLast_{};      // 進みを最後に動かした時刻
    void StepMinimapFade(bool want);
    void DrawMinimapGlow();
    void DrawSelectionHandle(const TerminalScreen& screen, const Selection& selection);
    float handleLevel_ = 0.0f;               // 選択の端の光(0: 消えている、kHandleHover: 近づいた、1: つかんでいる)
    float handleX_ = 0.0f, handleY_ = 0.0f;  // その位置(px。端を追いかける)
    int handleEnd_ = 0;                      // どちらの端か
    bool handleMoving_ = false;
    LARGE_INTEGER handleLast_{};
    float MinimapBandTarget() const { return minimapDragging_ ? tune.minimapBandDrag : tune.minimapBand; }
    std::wstring captureBase_, captureSummary_;
    void CaptureFrame();
    bool minimapDragging_ = false;
    float minimapBandLevel_ = 0.0f;     // 光の帯のいまの明るさ(出てきた瞬間は明るく、ふだんの明るさへ追いかける)
    float minimapDt_ = 0.0f;            // 直前のフレームからの秒数
    // 光の層(太字の光と同じ層。ブルームでにじみ、露出の測りには入らない)へ描くもの
    std::vector<uint16_t> minimapGlowPixels_;
    ID2D1Bitmap1* minimapGlowBitmap_ = nullptr;
    bool minimapGlowPending_ = false;
    bool minimapGlowAny_ = false;       // 光る点が 1 つでもあるか
    D2D1_RECT_F minimapGlowRect_{};     // 点の絵を描く所
    D2D1_RECT_F minimapBandRect_{};     // 光の帯
    D2D1_RECT_F minimapSelectionRect_{};   // 選択した範囲(無ければ高さ 0)
    float minimapEase_ = 0.0f;
    float underlineTop_ = 0;        // セルの上端から下線の上端まで(px)
    float underlineThickness_ = 1;  // 下線の太さ(px)
    static FontKind KindOf(char32_t ch, int cells);
    static float EmSizeForHeight(IDWriteFactory* dwrite, const wchar_t* family, float height);
    static bool FontMetricsOf(IDWriteFactory* dwrite, const wchar_t* family, DWRITE_FONT_METRICS& m);
    bool CreateFonts();
    void ReleaseFonts();

    HWND hwnd_ = nullptr;
    int width_ = 1, height_ = 1;
    CellMetrics cell_;              // セルの大きさとフォント

    // Direct3D 11 と表示
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* d3d_ = nullptr;
    IDXGISwapChain1* swapChain_ = nullptr;
    // HDR(scRGB: FP16 の光の量。1.0 = 80 nit)で出しているか。hdrWhite_ はふつうの白、hdrPeak_ は上限(どちらも 80 nit が 1)
    bool hdr_ = false;
    bool hdrDirty_ = true;
    bool displayHdr_ = false;   // 窓のある画面が Windows の HDR か(hdr.enable = 0 で SDR で出していても)
    float hdrWhite_ = 1.0f, hdrPeak_ = 1.0f;
    IDXGIFactory1* hdrFactory_ = nullptr;   // 画面の構成が変わると古くなる(IsCurrent)。そのとき決め直す
    bool SetBackFormat(bool hdr);
    // HDR と SDR が切り替わったときに、窓の右上に数秒だけ出す札(「HDR 591 nit」)。HDR では文字が白から上限の明るさへ
    // 灯っていくので、白より明るい光が出ていることが分かる。後処理の後のバックバッファへ直に描く(にじみ・目の慣れを通さない)
    void DrawHdrBadge();
    float badgeT_ = -1.0f;             // 札が出てからの秒数(負なら出ていない)
    LARGE_INTEGER badgeLast_{};
    ID2D1Bitmap1* backBitmap_ = nullptr;   // バックバッファの Direct2D の描画先(札・フレームのグラフを出す間だけ作る)
    bool EnsureBackBitmap();
    // フレームのグラフ
    void DrawFrameGraph(const LARGE_INTEGER& frameStart);
    struct FrameSample { float intervalMs = 0, workMs = 0; bool gap = true; };
    static constexpr int kGraphSamples = 300;   // 60fps で 5 秒ぶん
    FrameSample graph_[kGraphSamples];
    int graphHead_ = 0, graphCount_ = 0;      // 次に書く所 / たまっている数
    bool frameGraph_ = false;
    LARGE_INTEGER graphLastStart_{};          // 前のフレームを描き始めた時刻(0 なら、まだ無い)
    double tickMs_ = 0;                       // このフレームで表示の状態を進めるのにかかった時間
    HANDLE frameWait_ = nullptr;
    bool deviceLost_ = false;   // Present が「デバイスを失った」を返した。次の Draw で作り直す
    ID3D11RenderTargetView* backBuffer_ = nullptr;
    RenderTexture scene_;                       // HDR の絵(FP16)
    static constexpr int kBloomLevels = 6;
    RenderTexture bloom_[kBloomLevels];         // 1/2, 1/4, ... に縮小した明るい部分(光の強さをかけた絵から)
    // 光の強さをかける前の絵から取り出した明るい部分(露出の測りとレンズフレアの元)。
    // 画面の明るさが 1 のときは使わず、bloom_ をそのまま使う
    RenderTexture effect_[kBloomLevels];
    RenderTexture* effectChain_ = bloom_;       // このフレームで測りとレンズフレアに使う段
    float passLightScale_ = -1.0f;              // 後処理の1回の描画で使う光の強さ(負なら toneBrightness)
    // 太字の「闇」: 背景より暗い太字は、強めると 0 より暗く(負の光に)なる。その暗さ(正の値)を別の絵に描き、
    // ブルームと同じ縮小・拡大でにじませて、合成で光を吸い取る(かけ算: 絵 × exp(-暗さ))
    RenderTexture darkScene_;                   // 太字の暗さ(HDR の絵と同じ大きさ)
    ID2D1Bitmap1* darkBitmap_ = nullptr;        // それを Direct2D の描画先にしたもの
    RenderTexture dark_[kBloomLevels];          // その縮小と足し戻し
    struct DarkGlyph { GlyphDraw d; D2D1_COLOR_F dark; int style; };   // dark: その層に描く色
    // 太字の光(落ち着いた太字が足す光)は、別の絵に描いて、ブルームの元にだけ足す。レンズフレアの元と
    // 目の慣れの測りには入れない(太字の多い画面で、ゴーストが出続けたり全体が暗くなったりしないように)。
    // 出現のアニメで明るさの倍率が 1 を超えている間は、その分だけ HDR の絵へ戻す(光り始めはフレアにも効く)
    RenderTexture boldScene_;
    ID2D1Bitmap1* boldBitmap_ = nullptr;
    std::vector<DarkGlyph> boldList_;
    bool hasBold_ = false;
    ID3D11PixelShader* copyPs_ = nullptr;      // 写す(加算で重ねるのに使う)
    std::vector<DarkGlyph> darkList_;           // このフレームで暗さを描く文字
    bool hasDark_ = false;                      // このフレームに闇のにじみがあるか(無ければ後処理を飛ばす)
    float passDark_ = 0;                        // 後処理の1回の描画で使う闇の強さ(合成のときだけ)
    RenderTexture flareSource_;                 // レンズフレアの元(1/8。明るさの山を残した縮小)
    RenderTexture flare_;                       // レンズフレア(1/4 の大きさ)
    ID3D11VertexShader* fullscreenVs_ = nullptr;
    ID3D11PixelShader* prefilterPs_ = nullptr;  // 明るい部分を取り出して縮小
    ID3D11PixelShader* downsamplePs_ = nullptr; // 縮小
    ID3D11PixelShader* upsamplePs_ = nullptr;   // テントで拡大(足し戻し)
    ID3D11PixelShader* maxDownPs_ = nullptr;    // 明るさの山を残して縮小(レンズフレアの元)
    ID3D11PixelShader* flarePs_ = nullptr;      // レンズフレア(ゴースト・ハロー・色収差)
    ID3D11PixelShader* compositePs_ = nullptr;  // 元の絵 + 光 → 露出 → トーンマッピング
    ID3D11PixelShader* measurePs_ = nullptr;    // 露出の測り(明るい部分の平均を 1×1 に)
    RenderTexture measure_;                     // 露出の測り(1×1)
    static constexpr int kReadbackCount = 3;
    ID3D11Texture2D* readback_[kReadbackCount] = {};   // 測りを CPU で読むための写し(順に使い回す)
    bool readbackFilled_[kReadbackCount] = {};
    int readbackNext_ = 0;
    static constexpr float kMinExposure = 0.2f;      // これより暗くしない
    // 暗くなるのは一瞬(その場で目標まで下げる)。戻るのは時定数 kRecoverSeconds で、その3倍(0.2秒)でほぼ戻る
    static constexpr float kRecoverSeconds = 0.067f;
    // 画面全体の明るさの平均(背景より明るい分)がこれ以上なら明るくしない。
    // 8×22 のセルで、ふつうの白い文字が画面の半分くらいを埋めたときの見込みの値
    static constexpr float kBrightenReference = 0.04f;
    // カーソルのまわりで明るさを測る範囲(半分の幅・高さ。セル)と、明るくしない基準。
    // 測るのは 1/8 に縮小した段(bloom_[kAroundLevel])。中心ほど重いテント状の重みで平均する。
    // 測った値(8×22 のセル): 空の画面のプロンプト 約 0.024、ls の出力の下のプロンプト 約 0.047。
    // 基準は、まわりが文字で埋まったときの見込み
    static constexpr float kAroundCols = 20.0f, kAroundRows = 2.5f;
    static constexpr int kAroundLevel = 2;
    static constexpr float kBrightenAroundReference = 0.08f;
    static constexpr float kGainSeconds = 1.0f;      // 明るくする・戻す速さ(時定数)
    float measured_ = 0;            // 明るい部分の平均(読めた最新の値)
    float measuredLuma_ = 0;        // 画面全体の明るさの平均(読めた最新の値)
    float measuredAround_ = -1;     // カーソルのまわりの明るさの平均(カーソルが無ければ -1)
    bool around_ = false;           // 次の測りでカーソルのまわりを測るか(DrawScene で決める)
    float aroundX_ = 0, aroundY_ = 0;   // その中心(px)
    float gain_ = 1.0f, gainTarget_ = 1.0f;   // 全体が暗いときに明るくする倍率
    float exposure_ = 1.0f, exposureTarget_ = 1.0f;
    int settleFrames_ = 0;          // 測りの読み出しが追いつくまで描き続けるフレーム数
    LARGE_INTEGER lastExposure_{};
    void MeasureExposure();
    ID3D11SamplerState* linear_ = nullptr;
    ID3D11BlendState* additiveBlend_ = nullptr;
    ID3D11Buffer* params_ = nullptr;
    // ベルの光漏れ(LeakPS が HDR の絵に足す)。DrawScene で決め、PostProcess の初めに描く。シェーダーの Leak と同じ並び
    struct LeakParams {
        float shape[2][4] = {};     // 中心 x, y(px)、半径 rx, ry(px)
        float misc[2][4] = {};      // 傾きの cos, sin、ノイズの種、(空き)
        float color[2][4] = {};     // 芯の色(描く絵の表し方で。強さを掛けたもの)
        float time = 0;             // 進み(0〜1。形がゆっくり流れる)
        float active = 0;           // 0 なら描かない
        float pad[2] = {};
    };
    static_assert(sizeof(LeakParams) == 112, "LeakParams must match the shader's cbuffer Leak");
    LeakParams leak_;
    ShockWave shock_;       // ベルの爆風(合成のときに絵をずらす)
    ID3D11PixelShader* leakPs_ = nullptr;
    ID3D11Buffer* leakBuffer_ = nullptr;

    // Direct2D と DirectWrite
    ID2D1Factory1* factory_ = nullptr;
    ID2D1Device* d2dDevice_ = nullptr;
    ID2D1DeviceContext* dc_ = nullptr;
    ID2D1Bitmap1* sceneBitmap_ = nullptr;       // scene テクスチャを Direct2D の描画先にしたもの
    ID2D1SolidColorBrush* brush_ = nullptr;
    ID2D1Bitmap* glowMasks_[kGlowMasks] = {};   // StampGlow の絵(芯と外の半径の比ごと。使うときに作る)
    IDWriteFactory* dwrite_ = nullptr;
    IDWriteRenderingParams* defaultTextParams_ = nullptr;   // 文字の補正: システムの既定(ガンマのかかった絵)
    IDWriteRenderingParams* linearTextParams_ = nullptr;    // 文字の補正: gamma 1.0・強調なし(光の量の絵)
    IDWriteTextFormat* formats_[kStyleCount][FontKindCount] = {};   // [書体の違い][フォントの種類]
    float baseline_ = 0;            // セルの上端から、半角フォントのベースラインまで
    std::unordered_map<uint64_t, GlyphShape> shapes_;   // key = ch | kind << 32
    std::unordered_map<uint64_t, EmojiSprite> sprites_; // key = ch | cells << 32
    ID2D1Effect* colorMatrix_ = nullptr;                // 絵文字の明るさと不透明度をかける
    std::vector<GlyphDraw> list_;   // 毎フレーム使い回す
    std::vector<ParticleDraw> particles_;
    std::vector<CompositionCell> compCells_;
    // 変換中の動きの状態(実時間で追いかける。単位はセル)
    LARGE_INTEGER lastScene_{};
    bool wasComposing_ = false, hadTarget_ = false, compAnimating_ = false;
    D2D1::Matrix3x2F view_ = D2D1::Matrix3x2F::Identity();   // 画面の持ち上げ(VisualTerminal::LiftPx)のぶん、上へずらす
    float compShift_ = 0;           // 後ろの文字を押しのけている量
    float underlineEnd_ = 0;        // 細い下線の右端(文字列の先頭から)
    float targetStart_ = 0, targetEnd_ = 0;   // 変換中の文節の背景と太い下線の範囲
    float glint_ = 0;               // 読みの下線(変換前)を走る光の位相(0〜1)
    float pulse_ = 0;               // 変換中の文節の太い下線の明滅の時刻(秒)
    // 変換中の文字列が変わらないまま tune.imeIdleStop 秒たったら、走る光と明滅を止める(ずっと描き続けると電気の無駄)。
    // 光は通り過ぎてから、明滅はふつうの明るさに戻ってから止め、文字列が変わったらまた動かす
    CompositionView lastComp_;      // いちばん最近に変わったときの変換中の文字列
    float compIdle_ = 0;            // 変換中の文字列が変わらずにいる時間(秒)
    LARGE_INTEGER frequency_{};
    // 動きの時刻(書き出し中は SetVirtualTime の時刻。描くのにかかった時間を測るのは、いつも実際の時刻)
    void Now(LARGE_INTEGER& t) const {
        if(virtualTime_) t = virtualNow_;
        else QueryPerformanceCounter(&t);
    }
    bool virtualTime_ = false;
    LARGE_INTEGER virtualNow_{};
    std::wstring framePath_;
    bool frameSaved_ = false;
};

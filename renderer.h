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
#include "common.h"
#include "animation.h"
#include "ime.h"
#include "screen.h"
#include "selection.h"
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <unordered_map>
#include <vector>

class Renderer {
public:
    // デバイス、スワップチェーン、シェーダー、フォントを用意する
    bool Init(HWND hwnd);
    void Resize(int width, int height);
    // 1フレーム描いて画面に出す(垂直同期に合わせて出す)
    void Draw(const TerminalScreen& screen, const VisualTerminal& visual, const Selection& selection);
    void Release();
    ~Renderer() { Release(); }

    // 次のフレームを描いてよくなったら合図になるハンドル(溜めるフレームを1枚にするため)。
    // メッセージループはこれを待ってから描く
    HANDLE FrameWaitHandle() const { return frameWait_; }

    // 合図を待つ(メッセージループ以外から描くとき用。ドラッグ中の WM_PAINT など)。
    // 待たずに描いて画面に出すと、合図の数がずれて増えていき、その後のフレームが画面の更新を
    // 待たずに先へ溜まって、入力から表示までが遅れたままになる
    void WaitForFrame() {
        if(frameWait_) WaitForSingleObjectEx(frameWait_, 100, TRUE);
    }

    // 文字のインクの中心(セルの左上から)。Visual層が花火を文字の中心から出すのに使う
    void InkCenter(char32_t ch, int cells, float& cx, float& cy);

    // ブルームの調整(後処理のシェーダーへ渡す)
    float bloomThreshold = 1.0f;    // これより明るい所が光る(HDR の明るさ。ふつうの白は約 0.93)
    float bloomKnee = 0.15f;        // しきい値の手前から、なめらかに光り始める幅
    float bloomIntensity = 1.8f;    // 光のにじみの強さ

    // レンズフレアの調整。明るい部分を、画面の中心を挟んだ反対側に「ゴースト」として映し、
    // 中心を囲む「ハロー」の輪と、色収差(虹色のふち)をつける。0 で無効
    float flareIntensity = 0.6f;    // 強さ
    float flareGhostDispersal = 0.35f;  // ゴーストの間隔(中心へ向かうベクトルの何倍ずつ)
    float flareHaloWidth = 0.45f;   // ハローの輪の半径(UV)
    float flareChroma = 1.5f;       // 色収差(RGB をずらす量。1/8 に縮小した絵の画素数)

    // カーソルの明るさ(HDR の倍率。1 を超えるとブルームで光る。設定画面で変える)
    float cursorIntensity = 1.0f;
    // IME で文字を作るモード(ひらがななど)か。カーソルの色を変える
    bool imeOn = false;
    // IME の変換中の文字列(on-the-spot)。カーソルの位置から、端末の文字の上に重ねて描く
    CompositionView composition;
    // 変換中の動き(後ろの文字の押しのけ、下線の伸び、変換中の文節の移り、光の走り)が続いているか。
    // 続いている間は、端末の内容が変わらなくても描き続ける
    bool CompositionAnimating() const { return compAnimating_; }

    // 直前の Draw の集計。調査用(VTTERM_ANIMLOG で記録できる)
    double lastDrawMs = 0;          // Draw 全体
    double lastEndDrawMs = 0;       // そのうち Direct2D の EndDraw から Present まで(GPU への送り出し)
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
                        ID3D11ShaderResourceView* src3 = nullptr);

    const GlyphShape& Shape(char32_t ch, int cells);
    static FontKind KindOf(char32_t ch, int cells);
    float EmSizeForHeight(const wchar_t* family, float height);

    HWND hwnd_ = nullptr;
    int width_ = 1, height_ = 1;

    // Direct3D 11 と表示
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* d3d_ = nullptr;
    IDXGISwapChain1* swapChain_ = nullptr;
    HANDLE frameWait_ = nullptr;
    ID3D11RenderTargetView* backBuffer_ = nullptr;
    RenderTexture scene_;                       // HDR の絵(FP16)
    static constexpr int kBloomLevels = 6;
    RenderTexture bloom_[kBloomLevels];         // 1/2, 1/4, ... に縮小した明るい部分
    RenderTexture flareSource_;                 // レンズフレアの元(1/8。明るさの山を残した縮小)
    RenderTexture flare_;                       // レンズフレア(1/4 の大きさ)
    ID3D11VertexShader* fullscreenVs_ = nullptr;
    ID3D11PixelShader* prefilterPs_ = nullptr;  // 明るい部分を取り出して縮小
    ID3D11PixelShader* downsamplePs_ = nullptr; // 縮小
    ID3D11PixelShader* upsamplePs_ = nullptr;   // テントで拡大(足し戻し)
    ID3D11PixelShader* maxDownPs_ = nullptr;    // 明るさの山を残して縮小(レンズフレアの元)
    ID3D11PixelShader* flarePs_ = nullptr;      // レンズフレア(ゴースト・ハロー・色収差)
    ID3D11PixelShader* compositePs_ = nullptr;  // 元の絵 + 光 → トーンマッピング
    ID3D11SamplerState* linear_ = nullptr;
    ID3D11BlendState* additiveBlend_ = nullptr;
    ID3D11Buffer* params_ = nullptr;

    // Direct2D と DirectWrite
    ID2D1Factory1* factory_ = nullptr;
    ID2D1Device* d2dDevice_ = nullptr;
    ID2D1DeviceContext* dc_ = nullptr;
    ID2D1Bitmap1* sceneBitmap_ = nullptr;       // scene テクスチャを Direct2D の描画先にしたもの
    ID2D1SolidColorBrush* brush_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;
    IDWriteTextFormat* formats_[FontKindCount] = {};
    float baseline_ = 0;            // セルの上端から、半角フォントのベースラインまで
    std::unordered_map<uint64_t, GlyphShape> shapes_;   // key = ch | kind << 32
    std::vector<GlyphDraw> list_;   // 毎フレーム使い回す
    std::vector<ParticleDraw> particles_;
    std::vector<CompositionCell> compCells_;
    // 変換中の動きの状態(実時間で追いかける。単位はセル)
    LARGE_INTEGER lastScene_{};
    bool wasComposing_ = false, hadTarget_ = false, compAnimating_ = false;
    float compShift_ = 0;           // 後ろの文字を押しのけている量
    float underlineEnd_ = 0;        // 細い下線の右端(文字列の先頭から)
    float targetStart_ = 0, targetEnd_ = 0;   // 変換中の文節の背景と太い下線の範囲
    float glint_ = 0;               // 太い下線を走る光の位相(0〜1)
    float fuseKick_ = 0;            // 読みの下線の先端の、文字を打った直後の明るさ(1 から減っていく)
    float fusePulse_ = 0;           // 読みの下線の先端の、ゆっくりした明滅の位相(秒)
    float lastTotalCells_ = 0;
    LARGE_INTEGER frequency_{};
};

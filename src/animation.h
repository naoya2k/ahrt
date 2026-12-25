// SPDX-License-Identifier: Apache-2.0
// animation.h — 表示上のアニメーション(Visual層)
//
// 端末の真実(TerminalScreen)にはアニメーション状態を持たせず、ここで GlyphId ごとに保持する。
//
// 仕組み:
//   グリフには「何が起きたか」を表すアニメーションの種別(AnimKind: 出現・再表示・移動・消去)を付与する。
//   出現は、1回の更新で出た量(1文字/1行の数文字/2行以上)で種別を分ける。
//   同じセルの同じ文字が色だけ変えて書き直されたもの(シンタックスハイライト)は、出現ではなく色の付け直し。
//   種別ごとの関数が、その効果が始まってからの時間 t を受け取り、
//   拡大率・オフセット位置・色・不透明度(GlyphLook)を返す。
//   描画の方法(Direct2D)は知らない。描くものの一覧(CollectGlyphs)を renderer.cpp へ渡す。
//
// 時間の単位はすべて tick(1/240秒)。60fps の1フレーム = 4tick、24fps の1コマ = 10tick、
// 1秒 = 240tick、1ms ≒ 0.24tick。
//
// 見た目を変えるには:
//   * 数値を変える  → AnimationConfig の既定値を書き換える(下記)
//   * ON/OFFする    → 出現・再表示は種別ごとの設定(typed など)の時間を 0 に、他は該当の xxxEnabled を false にする
//   * 動きを変える  → animation.cpp の種別ごとの関数(AnimateTyped、AnimateBulk など)を書き換える
//   * 種別を足す    → AnimKind に1つ足し、animation.cpp の kAnimations に1行足す
#pragma once
#include "common.h"
#include "tuning.h"
#include "emoji.h"
#include "screen.h"
#include "selection.h"
#include <climits>
#include <functional>
#include <unordered_map>
#include <unordered_set>

// 時間の単位: 1tick = 1/240秒
constexpr float kTicksPerSecond = 240.0f;
constexpr float kTicksPerFrame60 = 4.0f;   // 60fps の1フレーム

// ---------------------------------------------------------------------------
// 出現・再表示の種別ごとの設定。種別ごとに別の構造体で、その種別の関数が使う値だけを持つ
// (種別ごとにまったく違う動きにできるように、共通の形にはしない)
// ---------------------------------------------------------------------------

// 1文字の出現(キー入力): 大きく出て等倍へ戻り、そのあと虹色から元の色へ戻る
struct TypedConfig {
    float popTicks = 72.0f;         // 等倍へ戻るまで(300ms)
    float popScale = 1.0f;          // 最大の拡大(1.0 = 2倍)
    float glowTicks = 144.0f;       // 出現から発光が終わるまで(600ms)。popTicks を過ぎてから光る
    float glowHueSpeed = 5.0f;      // 色相の回転速度(度/tick)
};

// 1行の数文字の出現(補完、行の書き換えなど): 白く短く光って元の色へ戻る
struct BurstConfig {
    float flashTicks = 60.0f;       // 光が引くまで(250ms)
    float flashIntensity = 2.0f;    // 出た瞬間の明るさの上乗せ(HDR。2 なら 3倍)
    // 書かれてから効果(光と花火)が始まるまでの間(125ms)。その間はふつうの文字のまま見え、
    // ひと呼吸おいてから左の文字から順に弾ける
    float startDelayTicks = 30.0f;
};

// 色の付け直し(シンタックスハイライトなど。同じセルの同じ文字が、色だけ変えて書き直された)のうち、
// カーソルの左で打ち終えたキーワードに色が付いたもの: 虹色に光り、新しい色へ落ち着く。
// 行の左から右へ波のように時間差で始める。それ以外の色の付け直しは、色だけ変えて効果はつけない
struct RecolorConfig {
    float holdTicks = 120.0f;       // 虹色のままの時間(500ms)
    float fadeTicks = 80.0f;        // そのあと新しい色へ戻るまで(333ms)
    float hueSpeed = 3.0f;          // 色相の回転速度(度/tick)
};

// 2行以上の出現(コマンドの出力など): 拡大はせず、白く光って出て、元の色へ戻る
struct BulkConfig {
    float holdTicks = 40.0f;        // 白いまま、光が引くまで(167ms)
    float fadeTicks = 80.0f;        // そのあと、白から元の色へ戻るまで(333ms)
    float intensity = 2.0f;         // 出た瞬間の明るさの上乗せ(HDR。2 なら 3倍。0 で光らない)
    float white = 1.0f;             // どれだけ白くするか(0 = 元の色のまま、1 = 真っ白)
};

// 再表示(代替画面から主画面へ戻ったなど。入力ではない): 消える側と短く重ねて切り替える
struct RevealConfig {
    float fadeInTicks = 24.0f;      // 元の色になるまで(100ms)
};

// 合字(リガチャ)の形が変わった(「-」の後に「>」を打って矢印になった、など): 合字の全体が
// 真ん中を支点にふくらんで戻り、虹色に光って元の色へ戻る。虹色は合字の全体で同じ色(1つの形として光る)。
// 真ん中から虹色の火花も散らす
struct LigatureConfig {
    float popTicks = 40.0f;         // ふくらんで戻るまで(10frames)
    float popScale = 0.7f;          // 最大の拡大(0.7 = 1.7倍)
    float glowTicks = 120.0f;       // 光が引くまで(30frames)
    float hueSpeed = 4.0f;          // 色相の回転速度(度/tick)
    float hueSpread = 0.0f;         // 横 1px あたりの色相のずれ(度)。0 なら合字の全体が同じ色で光る(1つの形になったことを見せる)
    float glowIntensity = 3.0f;     // 光った瞬間の明るさの上乗せ(HDR。3 なら 4倍)
    float rainbow = 1.0f;           // 光の色をどれだけ虹色にするか(0 = 文字の色のまま光る、1 = 虹色)
    int   sparks = 24;              // 継ぎ目1つあたりの火花の数(0 で出さない)
    // つながるとき: 何と何がつながるのかを見せる。
    //   1. holdTicks の間、つながる前の形(その文字だけのときの形)のまま、文字どうしを離しておく
    //   2. snapTicks で一気に寄せる(0 なら次のフレームでくっつく)
    //   3. くっついた瞬間に、つながった形に変わり、継ぎ目から火花が出て、ふくらみ、虹色に光る
    //      (形が変わる瞬間を火花で隠す)
    float separate = 0.3f;          // 離しておく隙間(セルの幅の何倍)。0 なら離さない(待つ間も、形はつながる前のまま)
    float holdTicks = 48.0f;        // 200ms
    float holdScale = 0.5f;         // 待つ間の拡大(0.5 = 1.5倍。打った瞬間からこの大きさ。くっつく瞬間に popScale まで)
    float snapTicks = 3.84f;        // 16ms(ほぼ 1 フレーム)
    // 合字が切れた(離れた)とき。つながったときの逆: 切れた瞬間に火花を出し、つながる前の形に変わって
    // 離れ(隙間が一気に開く)、settleTicks でもとの位置へ戻る。光と火花は、つながったときより控えめにする。
    // ふくらみ・光が引くまで・明るさ・虹色・火花・隙間を、つながったときとは別に決める(時間と色相の速さは共通)
    struct Split {
        float popScale = 0.7f;
        float glowTicks = 48.0f;    // 200ms
        float glowIntensity = 1.0f;
        float rainbow = 0.0f;
        int   sparks = 5;
        float separate = 1.0f;
        float settleTicks = 39.84f; // 166ms
    } split;
    // つながるときに、つながった形に変わるまでの時間(tick)
    float MergeTicks() const { return std::max(0.0f, holdTicks) + std::max(0.0f, snapTicks); }
};

// ---------------------------------------------------------------------------
// 設定: ここの数値を変えるだけで見た目が変わる(時間はすべて tick)
// ---------------------------------------------------------------------------
struct AnimationConfig {
    // 出現: 1回の更新(Tick)で新しく出た文字の量で、種別を分ける
    //   1文字だけ        → typed(キー入力のエコー)
    //   1行の中で数文字  → burst(補完、行の書き換えなど)
    //   2行以上にわたる  → bulk(コマンドの出力、全画面の再描画など)
    // 時間を 0 にすると、その種別は効果なしで即座に表示する
    TypedConfig typed;
    BurstConfig burst;
    BulkConfig bulk;
    // 色の付け直し: 新しく書かれた文字のうち、同じ更新で同じセルから同じ文字が消えたもの。
    // 出現の量の分類からは外す(色だけ変わった文字は、新しく出た文字ではない)。
    // 効果をつけるのは、カーソルの左で打ち終えたキーワード(keywords.h)に色が付いたときだけ
    RecolorConfig recolor;
    // 打った文字を虹色に光らせるか。false なら、打った文字は自分の色のまま光り、虹色になるのはキーワードだけ
    bool typedRainbow = true;
    // 利用者が足したキーワード(ASCII)。色が付け直されなくても、打ち終えた瞬間に虹色に光らせる
    std::vector<std::string> extraKeywords;
    // 再表示: 前からあった文字が、また見えるようになった
    RevealConfig reveal;
    // 合字の形の変化(shapeRun が設定されているときだけ起きる)
    LigatureConfig ligature;

    // 消去: フェードアウト
    bool  fadeEnabled = true;
    float fadeTicks = 20.0f;        // 20tick ≒ 83ms(220ms では、昔の液晶の残像のようにもたついて見えた)
    float fadeStart = 0.5f;         // 消え始めた瞬間の光の量(リニア。0.5 なら半分)。そこから 0 へ下げる

    // 移動: 新しい位置へ滑る(スクロール・挿入・削除)
    bool  slideEnabled = true;
    // 同じ更新の中で、ある文字が消え、同じ行に同じ文字(同じ色)が新しく書かれたら、
    // 消えた文字が移ったものとみなす(ConPTY は行の途中の挿入・削除を、行の残りの書き直しで送るため)
    bool  rewriteAsMove = true;
    // 同じ文字の並び(「oooo」)の中で挿入・削除したとき、出現・消去を並びの右端ではなく
    // カーソルの位置で起こし、並びの残りを滑らせる(並びの中では ID が変わらないため)
    bool  runEditAtCursor = true;
    int   rewriteMaxRows = 2;
    // 書き直しからスクロールを推定する(行ごとの中身のハッシュで、何行ずれたかを投票する)。
    // emacs のページ送りのように、ConPTY がスクロールを書き直しで送ってくるとき用
    bool  inferScroll = true;       // 新しく書かれた文字がこの行数以下のときだけ(行の編集)。大量の出力では行わない
    // 書き直しから横スクロールを推定する(Csvi の列の移動など)。3行以上が書き直され、その過半数の行で、
    // 新しい文字の過半数が同じだけ横にずれた古い文字と一致したら、それらの行を丸ごと横に滑らせる
    bool  inferHScroll = true;
    float follow = 0.4f;            // 4tick(60fpsの1フレーム)あたりの追従率。大きいほど速い

    // カーソルの滑らかな移動
    bool  cursorSmooth = true;
    // カーソルが同じ位置にこの時間とどまってから、目標位置を更新する。
    // ConPTYは更新の途中でカーソルをモードライン等へ一瞬動かすので、その移動を無視する。0で無効
    float cursorSettleTicks = 10.0f;     // ≒ 42ms
    // カーソルが非表示(CSI ? 25 l)のまま、この時間が過ぎたら描画をやめる。
    // 更新中の一瞬の非表示では消えない
    float cursorHideGraceTicks = 60.0f;  // 250ms

    // 花火の火花が生まれた瞬間の、白く熱い玉の明るさの倍率(設定画面で変える。0 で白く光らない)
    float sparkFlash = 1.0f;
    // 花火の火花全体の明るさの倍率(設定画面で変える。カーソルの軌跡にはかけない)
    float sparkBrightness = 1.0f;
    // 出現の効果(typed / burst / recolor / bulk / reveal)の色と光の強さ(0〜1。設定画面で変える)。
    // 効果の色を元の色から k だけ動かす Lerp の k と、明るさの 1 を超える分に、一律にこれをかける。
    // 0 で色も光も変わらない(拡大・移動・消去はそのまま)
    float appearStrength = 1.0f;
    // 細かい調整の値(tuning.h。settings.ini の [tuning])。火花とベルの形と光り方に使う
    Tuning tune;
};

// ---------------------------------------------------------------------------
// アニメーションの種別: グリフに「何が起きたか」を付与する
// ---------------------------------------------------------------------------
enum class AnimKind {
    Typed,    // 出現: 1文字だけ書かれた(キー入力)
    Burst,    // 出現: 1行の中で数文字が書かれた
    Recolor,  // 色の付け直し: 打ち終えたキーワードに、シンタックスハイライトの色が付いた
    Bulk,     // 出現: 2行以上にわたって書かれた
    Reveal,   // 再表示: 前からあった文字がまた見えるようになった(代替画面からの復帰)
    Ligature, // 合字の形が変わった(fromX は合字の真ん中の、セルの左上からの位置 px)
    Move,     // 文字が別のセルへ移った(スクロール・挿入・削除)
    Vanish,   // 文字が消えた(消去)
    Count
};
constexpr int kAnimKindCount = (int)AnimKind::Count;

// 1つの種別の進行状態
struct AnimState {
    bool active = false;
    float t = 0;                    // その効果が始まってからの時間(tick)
    float fromX = 0, fromY = 0;     // Move: 開始時の、目標位置からのずれ(px)
    bool split = false;             // Ligature: 合字が切れた(つながったのではない)
    // Ligature: 離すときのずれ(px。separate が 1 のとき)。支点(継ぎ目)より右のセルは +半セル、左は −半セル
    float spread = 0;
    // Ligature: つながるとき、くっつく前に描く形(つながる前の形。0 = その文字だけのときの形)
    uint16_t prevForm = 0;
    bool keyword = false;           // Typed: キーワードを打ち終えた文字(typedRainbow が false でも虹色にする)
};

// 効果関数が返す見た目
struct GlyphLook {
    float scale = 1.0f;             // 拡大率(1 = 等倍)。文字のインクの中心を支点に拡大する
    float offsetX = 0, offsetY = 0; // セル位置からのずれ(px)
    Color color = kDefaultFg;
    float alpha = 1.0f;             // 不透明度(1 = 不透明、0 = 見えない)。下の文字や背景と重なる
    // 明るさの倍率(1 = 色のまま)。色にかけて描く。1 を超えると HDR の明るさ(1.0 超え)になり、
    // ブルームで光のにじみが出る(白 Rgb(255,255,255) なら、倍率 1 を少し超えたあたりから光る)
    float intensity = 1.0f;
    // カラーの絵文字だけに効く薄め(1 = そのまま)。不透明度にかける。
    // 消去のフェードは、いまは文字も絵文字も alpha で溶かすので、ここは使っていない(1 のまま)
    float fade = 1.0f;
};

// ---------------------------------------------------------------------------
// グリフの表示状態
// ---------------------------------------------------------------------------
struct VisualGlyph {
    char32_t ch = U' ';
    int cells = 1;                  // 占めるセル数(全角は2)
    Color fg = kDefaultFg;
    bool bold = false;
    bool italic = false;
    float x = 0, y = 0;             // 基準位置(px)。通常はセルの位置、消去中は消え始めた位置
    AnimState anims[kAnimKindCount];
    bool seen = false;
    // どう現れたか(Typed / Burst / Bulk / Reveal。Count は不明)と、現れた更新の番号。
    // 効果が終わっても残る。見た目の調整に左右されずに、分類や挿入・削除の扱いを確かめるため
    AnimKind born = AnimKind::Count;
    uint64_t bornTick = 0;
    // 出現の効果が始まる(t が 0 になる)ときに花火を出す予約。時間差で始まる文字に使う
    bool fireAtStart = false;
    // 現れたときに出した花火の番号(0 = 出していない)。合字をつないだ文字では、花火を取り消す(UpdateForms)
    uint32_t bornBurst = 0;
    // スクロールで範囲の外へ流れ去っている途中(消去のフェードの代わり)。移動が終わったら捨てる
    bool exiting = false;
    // スクロールの範囲で切り抜いて描く(範囲の外へ流れ去る行と、外から滑り込む行)。
    // 縦の範囲(px)。移動が終わったら外す
    bool clipped = false;
    float clipTop = 0, clipBottom = 0;
    // 光る絵文字(emoji.h の EmojiLightOf)が出てからの時間(tick)。lit のときだけ使う。
    // 出た瞬間に強く光り、kEmojiLightTicks で落ち着いた明るさ(steady)になって止まる
    bool lit = false;
    float lightT = 0;
    // 合字の形(フォントの字形の番号。0 = その文字だけのときの形)。shapeRun が決める。
    // formKnown: 前の更新で形を決めたことがある(初めて見る文字の形が決まっても、変化とはみなさない)
    uint16_t form = 0;
    bool formKnown = false;
    // 前の更新で、合字としてつながっていた左右の文字(0 = つながっていない)。
    // 合字ができた・切れた継ぎ目を見つけるのに使う(継ぎ目から縦に火花を出す)
    GlyphId joinLeft = 0, joinRight = 0;

    AnimState& Anim(AnimKind k) { return anims[(int)k]; }
    const AnimState& Anim(AnimKind k) const { return anims[(int)k]; }
    bool Dying() const { return Anim(AnimKind::Vanish).active || exiting; }
};

// 種別と、その効果が始まってからの時間 t から見た目を求める。base に効果を重ねた結果を out に返す。
// 戻り値: 時刻 t でまだ続いているか(false なら効果は終わっていて、out は base のまま)
bool AnimateGlyph(AnimKind kind, float t, const AnimState& state,
                  const AnimationConfig& config, const GlyphLook& base, GlyphLook& out);

// 1回の更新で新しく出た文字の数と行数(と、その行が続いているか)から、出現の種別を決める
AnimKind ClassifyAppear(int newGlyphs, int newRows, bool rowsContiguous = true);

// 種別の名前("typed" など。Count は "-")。記録用
const char* AnimKindName(AnimKind kind);

// パーティクル(花火の火花など)。生まれた位置・初速と、生まれてからの時間 t だけを持ち、
// 位置・大きさ・色・不透明度は t から求める(文字の効果と同じく、時間の関数)
struct Particle {
    float x0 = 0, y0 = 0;           // 生まれた位置(px)
    float vx = 0, vy = 0;           // 初速(px/tick)
    float t = 0;                    // 生まれてからの時間(tick)
    float life = 60;                // 寿命(tick)
    float size = 1.5f;              // 芯の半径(px)
    float gravity = 0.004f;         // 落ちる加速度(px/tick²)。セルの倍率をかけて生まれる
    Color color = Rgb(255, 255, 255);
    uint32_t burst = 0;             // どの花火の火花か(花火ごとに違う番号。0 は花火ではない: カーソルの軌跡)
    float glow = 1.0f;              // 明るさ(HDR の倍率にかける。カーソルの軌跡は控えめにする)
    // 色を見せる火花(カラーの絵文字の花火)。白く熱い段階を飛ばし、色のまま生まれる。
    // 加算合成で 1 を超えると色が白へ飛ぶので、glow を下げて鮮やかさを保つ
    bool tinted = false;
    float halo = 3.0f;              // まわりの淡い光の半径(芯の何倍か)
    float whiten = 0;               // 生まれたときに白へ寄せる割合。寿命とともに 0 へ(冷えて元の色になる)
};

// 描画する1粒。加算合成で描く(重なるほど明るくなる)
struct ParticleDraw {
    float x = 0, y = 0;             // 中心(px)
    float radius = 1;               // 芯の半径(px)。まわりに淡い光を足して描く
    Color color = Rgb(255, 255, 255);
    float alpha = 1;
    float intensity = 1;            // 明るさの倍率(GlyphLook::intensity と同じ。1 を超えると光る)
    float halo = 3.0f;              // まわりの淡い光の半径(芯の何倍か)
    bool firework = false;          // 花火の火花(カーソルの軌跡ではない)
    // true なら alpha は光の量(物理の減り方)。光の量で描かない絵では、見た目の値(ガンマをかけた値)に直して使う
    bool alphaIsLight = false;
    // 飛ぶ向きに伸ばした形: 向き(度。画面の x 軸から時計回り)と、向きの長さ・横の幅の倍率
    float angle = 0;
    float stretch = 1, thin = 1;
};

// ベル(BEL や emacs の visible-bell)の光り方。3つを重ねる:
//   * 白い玉: カーソルの位置と、そこから画面の中央へ寄った所に、強烈に明るい白い玉が一瞬光る。
//     玉そのものより、その明るさが起こすレンズフレア(色つきのゴーストとハロー)で光らせる
//   * 画面の縁: 縁が青白く光り、0.3 秒ほどで引く
//   * 爆風: 白い玉が破裂した空気の圧力が、画面からこちらへ飛んでくる。玉を中心に、縮んだ画面が一瞬で手前へ膨らみ(拡大)、むらのある
//     ゆがみと一緒に、なめらかに戻る(BellShockAt)。空気は光より遅いので、光が消えた後まで続く
//   * 光漏れ(Light Leak): フィルムカメラの光漏れのように、画面の隅から暖色の大きな光がにじみ込み、
//     少し流れながら引いていく
struct LeakBlob {
    float x = 0, y = 0;             // 中心(px。画面の外のこともある)
    float rx = 0, ry = 0;           // 半径(px)
    float angle = 0;                // 傾き(度)
    Color color = 0;
    float seed = 0;                 // 形のゆがみ(ノイズ)の種。鳴るたびに変える
};
struct BellDraw {
    bool active = false;
    float radius = 0;               // 玉の芯の半径(px)
    float intensity = 0;            // 玉の明るさ(HDR の倍率。1 を大きく超えてブルームとレンズフレアを起こす)
    float cx = 0, cy = 0;           // 中央へ寄った玉の中心(px)
    float cursorX = 0, cursorY = 0; // カーソルの位置の玉の中心(px)
    float edge = 0;                 // 画面の縁の光の強さ(0〜1)
    float leak = 0;                 // 光漏れの強さ(0〜1)
    float leakScale = 1;            // 光漏れの広がり(楕円の半径に掛ける)。鳴った瞬間は画面のほとんどを覆い、引きながら縮む
    float progress = 0;             // 始まりから終わりまでの進み(0〜1。光漏れが流れる量)
    float shock = 0;                // 爆風で画面が手前へ膨らむ量(-0.25(縮んだ状態)から始まり、一瞬で 1 まで上がり、はじめ勢いよく、だんだんゆっくり 0 へ戻る)
    float shockRush = 0;            // 迫ってくる瞬間の、放射状のぶれの強さ(0〜1)
    float haze = 0;                 // ゆがみと二重の強さ(0〜1)
    float seconds = 0;              // 鳴ってからの時間(秒。ゆがみが流れる量)
    LeakBlob blobs[2];
};

// 爆風で絵をずらす量を決める値(長さは px)。描画は、画面を合成する最後の段で、読み出す位置をこれでずらす
struct ShockWave {
    float centerX = 0, centerY = 0; // 膨らむ中心(中央へ寄った玉)
    float reach = 1;                // 膨らみの広さ。中心から離れるほど、膨らみは弱い
    float zoom = 0;                 // 中心での拡大(0.45 で 1.45 倍、負なら縮む。0 で爆風は無し)
    float warp = 0;                 // むらのあるゆがみでずれる量
    float size = 1;                 // ゆがみのむらの大きさ
    float rush = 0;                 // 放射状のぶれ(中心からの距離に掛ける割合)
    float daze = 0;                 // 二重に見える、2 つの絵の離れ(片側)
    float seed = 0, seconds = 0;    // ノイズの種(鳴るたびに変わる)と、ゆがみの時間
};
// 画面の大きさ w×h(px)、セルの倍率 scale のときの爆風。zoom は中心での拡大、size・daze は既定のセルでの px
// (tuning.h の bell.shock・bell.shockSize・bell.daze)
ShockWave BellShockAt(const BellDraw& bell, float w, float h, float scale, float zoom, float size, float daze);

// ベルが鳴ってからの時間 t(tick)での光り方(玉・縁・光漏れの強さと進み)。位置と色は Visual層が決める。
// 戻り値: まだ続いているか(他の効果と同じく時間の関数)
// peak は白い玉の明るさの山、radius はその半径(px。既定のセルのとき。tuning.h の bell.peak・bell.radius)
bool BellAt(float t, BellDraw& out, float peak = 12.0f, float radius = 9.0f);

// 描画する1文字。Visual層が作り、描画(renderer.cpp)が描く
struct GlyphDraw {
    char32_t ch = U' ';
    int cells = 1;                  // 占めるセル数(全角は2)
    float x = 0, y = 0;             // セルの左上(px)。効果のずれを含む
    GlyphLook look;
    bool bold = false;              // 太字(表し方は設定の BoldStyle)
    bool italic = false;            // 斜体
    bool clipped = false;           // 縦の範囲 clipTop〜clipBottom(px)で切り抜いて描く
    float clipTop = 0, clipBottom = 0;
    uint16_t form = 0;              // 合字の形(フォントの字形の番号。0 = その文字だけのときの形)
    // 拡大の支点(セルの左上 x, y から。px)。pivot が false ならインクの中心。
    // 合字は形がセルをまたぐので、合字の全体の真ん中を支点にする
    bool pivot = false;
    float pivotX = 0, pivotY = 0;
};

// ---------------------------------------------------------------------------
// Visual層本体
// ---------------------------------------------------------------------------
class VisualTerminal {
public:
    AnimationConfig config;

    // セルの大きさ。グリフ・カーソル・花火の位置(px)はこれで決まる。
    // 途中で変えると、表示中のグリフ・カーソルの位置(移動の途中のずれも)を新しいセルに合わせて伸び縮みさせる。
    // 火花・ベルの光は消す(古い大きさのまま飛んでいるため)
    void SetCellMetrics(const CellMetrics& cell);
    const CellMetrics& Cell() const { return cell_; }

    // 真実を走査してグリフの状態を更新する。dt は前回からの経過時間(tick)。
    // 戻り値: まだアニメーション中か
    // realDt: 実時間の経過(tick)。アニメーションの速さの設定やスローで変わらない時間(カーソルの明滅に使う)。
    // 負なら dt と同じとみなす
    bool Tick(const TerminalScreen& screen, float dt, float realDt = -1.0f);

    // 文字 ch(セルの左上 x, y、幅 cells セル)の中心から、入力と同じ花火を出す。
    // IME の変換中の文字列で、打った文字から出すのに使う(変換中の文字列は端末の真実に無いため)
    void Spark(char32_t ch, int cells, float x, float y) { SpawnFirework(ch, cells, x, y); }

    // 行の文字の上(左端 x0 〜 右端 x1、行の上端 y。px)から、上下へ火花を散らす。
    // トリプルクリックで行を選んだときに使う
    void SparkLine(float x0, float x1, float y);

    // マウスのクリックをアプリへ報告したとき、押した所(px)から小さな火花を出す(届いた手応え)
    void SparkClick(float x, float y);

    // 画面の持ち上げ: IME の変換中の文字列が画面のいちばん下からあふれるとき、あふれた行数だけ、画面全体を
    // 描くときだけ上へスライドさせる(端末の真実は動かさない)。rows: 持ち上げたい行数(毎フレーム渡す)。
    void SetLift(int rows) { liftWant_ = rows; }
    // 確定した文字列をシェルへ送った・送り返されるのを待っている。この間と、そのあと少しの間は、rows が減っても
    // 下ろさずに、確定で起きる本物のスクロールを待つ。スクロールが来たら、その行数だけ持ち上げを減らし、
    // スクロールのスライドも同じだけ減らす(差し引きで、見えている画面は動かない)
    void AwaitLiftScroll() { liftHold_ = kLiftHoldTicks; }
    // いま持ち上げている高さ(px。整数)。描く位置から引く
    float LiftPx() const { return std::round(lift_ * (float)cell_.height); }

    // カーソルの明滅を始めからやり直す(キーを押したとき。カーソルが動いたときは自分でやり直す)
    void RestartCursorBlink() { blinkT_ = 0; }

    // 落ち着いたカーソル位置(クライアント座標のpx)。IMEの窓の位置合わせ用
    void CursorPixel(int& x, int& y) const {
        x = targetCol_ * cell_.width;
        y = targetRow_ * cell_.height;
    }

    // 描く文字を、描く順に並べる。消えていく文字が先、残っている文字・出現する文字が後
    // (重なったとき、出現する文字が上に来るように)
    void CollectGlyphs(std::vector<GlyphDraw>& out) const;

    // ページ送りのキーを送った(PageDown / C-v は +1、PageUp / M-v は -1)。
    // 書き直しからスクロールを推定するとき、手がかりの行が無ければ、これを手がかりにする(0.5秒だけ有効)
    void HintPage(int direction) {
        pageHint_ = direction;
        pageHintAge_ = 0;
    }
    // 矢印キーを送った(→ は dx = +1、↓ は dy = +1)。書き直しからスクロールを推定するとき、
    // 同じくらいもっともらしいずれが2つあれば、この向きのほうを選ぶ(0.5秒だけ有効)
    void HintArrow(int dx, int dy) {
        arrowHintX_ = dx;
        arrowHintY_ = dy;
        arrowHintAge_ = 0;
    }

    // 描くパーティクルを並べる
    void CollectParticles(std::vector<ParticleDraw>& out) const;
    size_t ParticleCount() const { return particles_.size(); }
    // この更新で火花を出した合字の継ぎ目の x(px)。テスト・調査用
    std::vector<float> seamsX;

    // 文字のインクの中心(セルの左上から)を答える関数。描画側(Renderer)が設定する。
    // 設定されていなければセルの中心を使う。花火を文字の中心から出すため
    std::function<void(char32_t ch, int cells, float& cx, float& cy)> glyphCenter;

    // 文字の主な色(最大 max 個)を colors に入れて、その数を返す関数。描画側(Renderer)が設定する。
    // カラーの絵文字なら、その絵文字の色。0 を返したら(ふつうの文字)、花火は虹色からひとつ選ぶ
    std::function<int(char32_t ch, Color* colors, int max)> glyphPalette;

    // 合字(リガチャ): 半角の文字の並び text(n 文字。同じ書体)を、フォントの前後の文字による形の
    // 置き換え(calt・liga)をかけて並べ、文字ごとの形を forms に返す関数。描画側(Renderer)が設定する。
    // 0 = その文字だけのときと同じ形。style は 1 = 太字、2 = 斜体。
    // 設定されていなければ合字にしない(どの文字も form = 0)
    std::function<void(const char32_t* text, int n, int style, uint16_t* forms)> shapeRun;
    // 合字の形を全部忘れる(フォントを変えたとき、合字を使う・使わないを切り替えたとき)。
    // 次の Tick で形を決め直す(変化とはみなさないので光らない)
    void ResetForms();

    // カーソル(ブロック)を描くか、描く位置(セルの左上、px)
    bool CursorDrawn() const { return cursorDrawn_; }
    float CursorDrawX() const { return cursorX_; }
    float CursorDrawY() const { return cursorY_; }
    // カーソルの幅(セル数。全角の文字の上では 2)
    int CursorCells() const { return cursorCells_; }
    // 合字の途中(同じ合字の2文字の間)に居るときは、ブロックではなく、文字の境目に立つ細い縦棒にする。
    // 合字は全体で1つの形なので、1セル分のブロックでは、形の一部を切り取ったように見えるため。
    // CursorBar は縦棒への変わり具合(0 = ブロック、1 = 縦棒)。描く左端と幅(px)は、その間をつなぐ
    float CursorBar() const { return cursorBar_; }
    float CursorBarWidth() const { return std::max(2.0f, std::round(3.0f * cell_.Scale())); }
    // 縦棒になるときは、いったん上下へ大きく伸びてから、静止時の長さに縮む。いま余分に伸びている長さ(px。上下それぞれ)
    static constexpr float kStretchHoldTicks = 22.0f;    // 約90ms。ブロックから縦棒になりながら伸びる
    static constexpr float kStretchEndTicks = 48.0f;     // 200ms。縮み終わる
    float CursorStretch() const {
        if(stretchT_ >= kStretchEndTicks) return 0.0f;
        const float u = std::clamp((stretchT_ - kStretchHoldTicks) / (kStretchEndTicks - kStretchHoldTicks), 0.0f, 1.0f);
        return 12.0f * cell_.Scale() * cursorBar_ * (1.0f - u * u * (3.0f - 2.0f * u));
    }
    float CursorDrawLeft() const { return cursorX_ - std::floor(CursorBarWidth() * 0.5f) * cursorBar_; }
    float CursorDrawWidth() const {
        const float block = (float)(cursorCells_ * cell_.width);
        return block + (CursorBarWidth() - block) * cursorBar_;
    }
    // カーソルの明滅: 大きな矩形(セルいっぱい)と、少し小さな矩形を 700ms ごとに交互に出す。
    // 5回(1400ms × 5 = 7秒)繰り返したら、大きな矩形のまま止まる。true なら大きな矩形
    static constexpr float kBlinkHalfTicks = 168.0f;   // 700ms
    static constexpr int kBlinkCycles = 5;
    bool CursorLarge() const {
        if(blinkT_ >= kBlinkHalfTicks * 2 * kBlinkCycles) return true;
        return std::fmod(blinkT_, kBlinkHalfTicks * 2) < kBlinkHalfTicks;
    }
    bool CursorBlinking() const { return blinkT_ < kBlinkHalfTicks * 2 * kBlinkCycles; }

    // ベルの光り方(鳴っていなければ active = false)
    BellDraw Bell() const {
        BellDraw d;
        if(bellActive_ && BellAt(bellT_, d, config.tune.bellPeak, config.tune.bellRadius)) {
            d.active = true;
            // 白い玉はカーソルの所に出るので、文字の大きさに合わせる(既定のセルで芯の半径 9px)。
            // 画面の縁の光と光漏れは、ウィンドウの大きさに合わせたまま
            d.radius *= cell_.Scale();
            d.cx = bellX_;
            d.cy = bellY_;
            d.cursorX = bellCursorX_;
            d.cursorY = bellCursorY_;
            // 光漏れは、鳴ったときに決めた位置から、決めた向きへ少しずつ流れる
            for(int i = 0; i < 2; ++i) {
                d.blobs[i] = leakBlobs_[i];
                d.blobs[i].x += leakDrift_[i][0] * d.progress;
                d.blobs[i].y += leakDrift_[i][1] * d.progress;
            }
        }
        return d;
    }

    // 影のカーソル(落ち着き待ちの間、いまのカーソル位置を薄く示す)。不透明度が 0 なら描かない
    float GhostAlpha() const { return ghostAlpha_; }
    float GhostDrawX() const { return ghostX_; }
    float GhostDrawY() const { return ghostY_; }
    int GhostCells() const { return ghostCells_; }
    bool GhostBar() const { return ghostBar_; }   // 影のカーソルも、合字の途中では縦棒

    // 直前の Tick で起きたことの集計。調査用(AHRT_ANIMLOG で記録できる)
    struct TickStats {
        int written = 0;        // 新しく書かれた文字(移動・色の付け直しとみなしたものを除く)
        int recolored = 0;      // 色の付け直し(前景色が変わった)とみなした数
        int keywords = 0;       // そのうち、打ち終えたキーワードとして虹色に光らせた数
        int restyled = 0;       // 前景色は同じで書き直された(背景色などだけの変化)とみなした数
        int writtenRows = 0;    // その行数
        int rewrittenMoves = 0; // 書き直しを移動とみなした数
        int revealed = 0;       // 再表示
        int moved = 0;          // 移動を始めた数(書き直し分を含む)
        int vanished = 0;       // 消え始めた数
        int runShifts = 0;      // 同じ文字の並びの中の挿入・削除を、カーソルの位置へ寄せた回数
        int fireworks = 0;      // 花火を出した数(入力と消去の両方)
        int fireworksSuppressed = 0;   // 同じ所で続けて出そうとして、出さなかった数
        int vanishFireworks = 0;// そのうち消去の花火(0 か 1)
        // カーソル(調査用): 端末のカーソルが見えているか、候補(いまの位置)、目標(落ち着いた位置)、影の濃さ
        bool cursorVisible = false;
        int candCol = 0, candRow = 0, targetCol = 0, targetRow = 0;
        float ghostAlpha = 0;
        int trailSparks = 0;    // カーソルの軌跡に撒いた火花の数
        int bells = 0;          // この更新で鳴ったベルの数
        int scrolledOut = 0;    // スクロールで範囲の外へ流れ去り始めた文字の数
        int scrolledIn = 0;     // スクロールで範囲の外から滑り込み始めた文字の数
        int ligatures = 0;      // 形が変わって光らせた合字の数
        int ligatureSplits = 0; // そのうち、切れた(離れた)合字の数
        int ligatureSparks = 0; // 合字の継ぎ目から出した火花の束の数(つながるときは合体した瞬間に出る)
        int ligatureQuietTyped = 0; // 合字をつないだので、打った文字の効果(ふくらみ・花火)をやめた文字の数
        int shapedRuns = 0;     // 合字のために新しく並べた(覚えていなかった)文字の並びの数
        int scrollDelta = 0;    // この更新のスクロール(いちばん大きく動いた範囲の行数。マイナスは上へ)
        int joinedBulk = 0;     // 先に届いて Burst を待っていたが、続きの行と同じ Bulk に変えた文字の数
        int liftTraded = 0;     // 画面の持ち上げと引き換えにした、本物のスクロールの行数
        int scrollNarrowed = 0;        // 端末のスクロールの範囲を、実際に動いた行に絞った数(ConPTY が画面全体をスクロールしたとき)
        bool inferredScroll = false;   // そのスクロールは、書き直しから推定したものか
        bool inferSplit = false;       // 左右に分けた窓の片方だけが書き直されたので、スクロールを推定しなかった
        bool inferFromHint = false;    // 推定に、ページ送りのキーの手がかりを使ったか
        int inferChangedRows = 0;      // 推定に使った、変わった行の数
        int inferBest = 0, inferVotes = 0;   // いちばん多かったずれと、その票数
        int inferTop = -1, inferBottom = -1; // 推定した範囲(行)
        int hScroll = 0;               // 推定した横スクロール(桁。プラスは中身が左へ)
        int hScrollRows = 0;           // 横に滑らせた行の数
        AnimKind appear = AnimKind::Count;
    } stats;

    // これまでの Tick の回数(VisualGlyph::bornTick と比べる)
    uint64_t TickCount() const { return tickCount_; }

    // 表示中のグリフ(無ければ nullptr)。テスト・調査用
    const VisualGlyph* Find(GlyphId id) const {
        auto it = glyphs_.find(id);
        return it == glyphs_.end() ? nullptr : &it->second;
    }

private:
    GlyphLook LookOf(const VisualGlyph& g) const;
    void AssignState(GlyphId target, const VisualGlyph& src, float px, float py);
    void ShiftRunInsert(const TerminalScreen& screen, const std::vector<GlyphId>& written);
    void ShiftRunDelete(const TerminalScreen& screen);
    // 文字(セルの左上が x, y)のインクの中心から花火を出す。戻り値: その花火の番号
    uint32_t SpawnFirework(char32_t ch, int cells, float x, float y);
    // 合字の形を決め直し、形が変わった合字を光らせる(Tick の中で、文字の状態が決まった後に呼ぶ)
    void UpdateForms(const TerminalScreen& screen, bool animate);
    // (col, row) の文字と、その左隣の文字が、同じ合字につながっているか(その境目は合字の途中か)
    bool InsideLigature(const TerminalScreen& screen, int col, int row) const;
    // 合字の継ぎ目(x, y)から、上下へ大きめの火花(色は文字の色 base と虹色を rainbow で混ぜる)
    void SparkLigature(float x, float y, int count, Color base, float rainbow);
    // 並べた結果(文字の並びと書体のハッシュ → 文字ごとの形と、右隣と同じ合字につながっているか)
    struct ShapedRun {
        std::vector<uint16_t> forms;
        std::vector<uint8_t> joinRight;
    };
    std::unordered_map<uint64_t, ShapedRun> formCache_;
    std::unordered_map<uint64_t, bool> joinCache_;   // 境目の前後の文字 → その境目でつながっているか
    bool formCacheJoins_ = true;   // formCache_ の結果が、つながりを確かめたものか(合字の効果があるときだけ確かめる)
    void SpawnCursorTrail(float x0, float y0, float x1, float y1);
    float Random();                     // 0 以上 1 未満

    CellMetrics cell_;                  // セルの大きさ
    std::vector<Particle> particles_;
    // 後で出す合字の火花(つながるとき、文字が合体する瞬間に出す)。at は clock_ の時刻
    struct PendingSpark { float x, y; int count; Color color; float rainbow; float at; };
    std::vector<PendingSpark> pendingSparks_;
    uint32_t nextBurst_ = 1;           // 次の花火の番号
    uint32_t vanishBurst_ = 0;          // いま出ている、消去の花火の番号(0 = 無し)。同時に1つだけ
    bool cursorTrail_ = false;          // カーソルが大きく動いて滑っている途中(軌跡に火花を撒く)
    int arrowHintX_ = 0, arrowHintY_ = 0;   // 直前に送った矢印キーの向き
    float arrowHintAge_ = 0;
    int pageHint_ = 0;                  // 直前に送ったページ送りのキーの向き(0 = 無し)
    float pageHintAge_ = 0;             // その手がかりを受け取ってからの時間(tick)
    int lastPageTop_ = -1, lastPageBottom_ = -1;   // それを確かめた窓(モードラインなどの帯で区切られた行の範囲)
    int lastPageRows_ = 0;              // 前回のページ送りで何行ずれたか(同点のときの目安)
    std::vector<uint64_t> prevRowHash_; // 前回の Tick の、行ごとの中身のハッシュ(スクロールの推定用)
    std::vector<uint64_t> prevRowText_; // 同じ、文字と幅だけのハッシュ
    std::vector<uint64_t> prevCells_;   // 前回の Tick の、セルごとの文字と幅(横スクロールの推定用)
    int prevCellCols_ = 0;
    std::vector<uint8_t> prevRowBlank_;
    static constexpr float kLiftHoldTicks = 24.0f;   // 送り返されてきてから、スクロールを待つ時間(100ms)
    int liftWant_ = 0;                  // 持ち上げたい行数(SetLift)
    float liftGoal_ = 0;                // 向かっている行数(スクロールを待つ間は liftWant_ より大きいことがある)
    float lift_ = 0;                    // いまの持ち上げ(行。動きの途中は小数)
    float liftHold_ = 0;                // スクロールを待つ残りの時間(実時間の tick)
    uint64_t seenScrolls_ = 0;          // 前回の Tick までに読んだスクロールの記録の数
    std::vector<ScrollEvent> scrollBuffer_;
    uint32_t seenBells_ = 0;            // 前回の Tick までに見たベルの数
    bool bellActive_ = false;           // ベルの光が続いている
    float bellT_ = 0;                   // ベルが鳴ってからの時間(tick)
    float bellX_ = 0, bellY_ = 0;       // 中央へ寄った玉の中心(px)
    float bellCursorX_ = 0, bellCursorY_ = 0;   // 鳴ったときのカーソルの位置(px)
    LeakBlob leakBlobs_[2];             // 光漏れの光(鳴ったときに決める)
    float leakDrift_[2][2] = {};        // 光漏れが終わりまでに流れる量(px)
    float ghostAlpha_ = 0;              // 影のカーソルの不透明度
    float ghostX_ = 0, ghostY_ = 0;     // 影のカーソルの描く位置(px)
    int ghostCells_ = 1;                // 影のカーソルの幅(セル数。全角の文字の上では 2)
    float stretchT_ = kStretchEndTicks; // 縦棒になり始めてからの時間(tick)。kStretchEndTicks で伸び縮みは終わり
    bool barWanted_ = false;            // 前の更新で、カーソルが合字の途中に居た
    float barHold_ = 0;                 // 縦棒の居る合字が切れたので、離れる動きが済むまで縦棒のままにする残り時間(tick)
    float awayT_ = 0;                   // カーソルが、落ち着いた位置から離れている時間(tick)
    bool ghostBar_ = false;             // 影のカーソルが合字の途中に居る(縦棒で描く)
    uint32_t random_ = 0x9E3779B9u;     // 乱数の状態(xorshift)。毎回同じ並びになる

    std::unordered_map<GlyphId, VisualGlyph> glyphs_;
    uint64_t tickCount_ = 0;
    float clock_ = 0;                   // Tick に渡された時間の合計(tick)
    struct RecentFire { float x, y, t; };
    std::vector<RecentFire> recentFires_;   // 最近の花火の位置と時刻(同じ所での連発を抑える)
    GlyphId seenNextId_ = 0;          // 前回の Tick の時点で、まだ振られていなかった最小のID
    float cursorX_ = 0, cursorY_ = 0;   // 描画中のカーソル位置(px)
    int targetCol_ = 0, targetRow_ = 0; // 落ち着いたカーソルのセル位置
    int candCol_ = 0, candRow_ = 0;     // 新しい位置の候補
    float candAge_ = 0;                 // 候補が同じ位置に居続けた時間(tick)
    uint64_t candMoves_ = 0;            // 候補を決めたときの、カーソルが動いた回数(TerminalScreen::CursorMoves)
    float hidden_ = 0;                  // カーソルが非表示になっている時間(tick)
    bool cursorDrawn_ = true;
    int cursorCells_ = 1;               // カーソルの幅(セル数)
    float cursorBar_ = 0;               // 縦棒への変わり具合(0 = ブロック、1 = 合字の途中の縦棒)
    float blinkT_ = 0;                  // カーソルの明滅の経過時間(実時間の tick)
};

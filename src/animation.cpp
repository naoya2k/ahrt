// SPDX-License-Identifier: Apache-2.0
#include "animation.h"
#include <limits>
#include "keywords.h"
#include <algorithm>
#include <cctype>
#include <vector>

// ---------------------------------------------------------------------------
// 色の補助
// ---------------------------------------------------------------------------
static Color Lerp(Color a, Color b, float t) {
    float m = std::clamp(1 - t, 0.0f, 1.0f);
    t = std::clamp(t, 0.0f, 1.0f);
    auto mix = [t](int x, int y) { return (int)(x + (y - x) * t); };
    return Rgb(mix(RedOf(a), RedOf(b)), mix(GreenOf(a), GreenOf(b)),
               mix(BlueOf(a), BlueOf(b)));
}

static Color Rainbow(float degrees, float brightness) {
    float h = std::fmod(degrees + 360*12, 360.0f) / 60.0f;
    float f = h - std::floor(h);
    float q = 1.0f - f;
    float r = 0, g = 0, b = 0;
    switch((int)h % 6) {
    case 0: r = 1; g = f; b = 0; break;
    case 1: r = q; g = 1; b = 0; break;
    case 2: r = 0; g = 1; b = f; break;
    case 3: r = 0; g = q; b = 1; break;
    case 4: r = f; g = 0; b = 1; break;
    default: r = 1; g = 0; b = q; break;
    }
    return Rgb((int)((80 + r * 175) * brightness), (int)((80 + g * 175) * brightness), (int)((80 + b * 175) * brightness));
}

// ---------------------------------------------------------------------------
// アニメーションの種別ごとの実装
//
// 1つの種別 = 1つの関数。効果が始まってからの時間 t(tick)と、効果をかける前の見た目 base を
// 受け取り、拡大率・オフセット・色を out に返す。戻り値は「時刻 t でまだ続いているか」。
// false を返すとき、効果は終わっている(out は base のまま)。
//   * Tick は false が返ったら、その種別を外す(消去なら文字を捨てる)
//   * StartAnim は t = 0 で false なら、その種別を始めない(設定で時間を 0 にしたときなど)
// 種別を足すときは、AnimKind に1つ足し、関数を書いて kAnimations に1行足す。
// ---------------------------------------------------------------------------
using AnimateFn = bool (*)(float t, const AnimState&, const AnimationConfig&,
                           const GlyphLook& base, GlyphLook& out);

struct Animation {
    const char* name;
    AnimateFn animate;
};

// 1文字の出現(キー入力): 大きく出て等倍へ戻り、そのあと虹色から元の色へ戻る
static bool AnimateTyped(float t, const AnimState& s, const AnimationConfig& c,
                         const GlyphLook& base, GlyphLook& out) {
    const TypedConfig& p = c.typed;
    out = base;
    if(t >= p.popTicks && t >= p.glowTicks) return false;
    // 大きく出て等倍へ戻る
    if(t < p.popTicks)
        out.scale *= 1.0f + p.popScale * (1.0f - t / p.popTicks);
    // 拡大している間は元の色。等倍に戻ったあと、虹色から元の色へ線形に戻る
    if(t > p.popTicks && t < p.glowTicks) {
        float brightness = p.popTicks > 0 ? std::clamp(t / p.popTicks, 0.0f, 1.0f) : 1.0f;
        float glow = 1.0f - (t - p.popTicks) / (p.glowTicks - p.popTicks);
        if(c.typedRainbow || s.keyword) {
            out.color = Lerp(out.color, Rainbow(t * p.glowHueSpeed, brightness), glow);
            out.intensity = 1.0f + 3.0f * glow;   // HDR: 虹色の間は明るく光る(最大4倍)
        } else {
            out.intensity = 1.0f + 1.5f * glow;   // 自分の色のまま光る。白い文字は虹色より明るく見えるので控えめに
        }
    }
    return true;
}

// 1行の数文字の出現(補完、行の書き換えなど): 白く短く光って元の色へ戻る
static bool AnimateBurst(float t, const AnimState&, const AnimationConfig& c,
                         const GlyphLook& base, GlyphLook& out) {
    const BurstConfig& p = c.burst;
    out = base;
    if(t >= p.flashTicks) return false;
    float k = 1.0f - t / p.flashTicks;
    out.color = Lerp(out.color, Rgb(255, 255, 255), k);
    out.intensity = 1.0f + p.flashIntensity * k;   // HDR: 出た瞬間がいちばん明るい
    return true;
}

// 色の付け直し(シンタックスハイライトなど): 虹色に光り、しばらくして新しい色へ戻る
static bool AnimateRecolor(float t, const AnimState&, const AnimationConfig& c,
                           const GlyphLook& base, GlyphLook& out) {
    const RecolorConfig& p = c.recolor;
    out = base;
    if(t >= p.holdTicks + p.fadeTicks) return false;
    float k = (t < p.holdTicks) ? 1.0f : 1.0f - (t - p.holdTicks) / p.fadeTicks;
    out.color = Lerp(out.color, Rainbow(t * p.hueSpeed, 1.0f), k);
    out.intensity = 1.0f + 1.0f * k;   // HDR: 虹色の間は少し光る
    return true;
}

// 2行以上の出現(コマンドの出力など): 拡大はせず、白く光って出て、光が引いてから元の色へ戻る
static bool AnimateBulk(float t, const AnimState&, const AnimationConfig& c,
                        const GlyphLook& base, GlyphLook& out) {
    const BulkConfig& p = c.bulk;
    out = base;
    if(t >= p.holdTicks + p.fadeTicks) return false;
    if(p.white <= 0.0f && p.intensity <= 0.0f) return false;   // 白くも明るくもしない: 効果なし
    float k = 1.0f;   // 白さ
    if(t < p.holdTicks) out.intensity = 1.0f + p.intensity * (1.0f - t / p.holdTicks);   // HDR: 出た瞬間がいちばん明るい
    else k = 1.0f - (t - p.holdTicks) / p.fadeTicks;
    out.color = Lerp(out.color, Rgb(255, 255, 255), k * p.white);
    return true;
}

// 再表示(代替画面からの復帰など): 入力ではないので、短く浮かび上がるだけ。
// 消えていく側の文字と重なって切り替わる
static bool AnimateReveal(float t, const AnimState&, const AnimationConfig& c,
                          const GlyphLook& base, GlyphLook& out) {
#if 0
    const RevealConfig& p = c.reveal;
    out = base;
    if(t >= p.fadeInTicks) return false;
    out.color = Lerp(out.color, kDefaultBg, 1.0f - t / p.fadeInTicks);
    return true;
#else
	out = base;   // 終わっているときも、out は base のままにする(関数の約束)
	return false;
#endif
}

// 合字の形が変わった: 合字の全体が支点(つながったときは継ぎ目、切れたときは真ん中)を中心にふくらんで戻り
// (支点は描画側が GlyphDraw::pivot で使う)、
// 虹色に光って元の色へ戻る。虹色は合字の全体で同じ色(hueSpread が 0 でなければ、真ん中からの距離 fromX で色相をずらす)。
// つながるときは、その前に、つながる前の形のまま離して待ち、一気に寄せる(LigatureConfig)。
// ふくらみと光は、くっついた瞬間から数える
static bool AnimateLigature(float t, const AnimState& s, const AnimationConfig& c,
                            const GlyphLook& base, GlyphLook& out) {
    const LigatureConfig& p = c.ligature;
    // つながったときと切れたときで、強さを変える
    const float popScale = s.split ? p.split.popScale : p.popScale;
    const float glowTicks = s.split ? p.split.glowTicks : p.glowTicks;
    const float glowIntensity = s.split ? p.split.glowIntensity : p.glowIntensity;
    const float rainbow = s.split ? p.split.rainbow : p.rainbow;
    out = base;
    if(!s.split) {
        const float merge = p.MergeTicks();
        if(t < merge) {
            // くっつく前: 隙間は最初の 1/4(最長 3 フレーム)で開き、待つ間は開いたまま、寄せるときはだんだん速く
            // (1 - k²)、ぶつかるようにくっつく
            const float hold = std::max(0.0f, p.holdTicks);
            const float open = std::min(12.0f, hold * 0.25f);
            float apart = 1.0f;
            float grow = p.holdScale;   // 打った瞬間から、つながる2つを少し大きく見せる
            if(t < open) { const float k = t / open; apart = k * k * (3.0f - 2.0f * k); }
            else if(t >= hold) {
                // 寄せながらさらにふくらみ、くっついた瞬間にいちばん大きくなる
                const float k = (t - hold) / std::max(1e-3f, p.snapTicks);
                apart = 1.0f - k * k;
                grow = p.holdScale + (popScale - p.holdScale) * k * k;
            }
            out.scale *= 1.0f + grow;
            out.offsetX += s.spread * p.separate * std::max(0.0f, apart) * out.scale;
            return true;
        }
        t -= merge;
    } else if(p.split.separate > 0.0f && t < p.split.settleTicks) {
        // 切れたとき: 切れた瞬間に隙間が開き、だんだん遅く(二乗で)もとの位置へ戻る
        const float k = 1.0f - t / p.split.settleTicks;
        out.offsetX += s.spread * p.split.separate * k * k;
    }
    const bool settling = s.split && p.split.separate > 0.0f && t < p.split.settleTicks;
    if(t >= p.popTicks && t >= glowTicks && !settling) return false;
    // ふくらみ: くっついた(切れた)瞬間がいちばん大きく、そこからなめらかに縮んで戻る
    if(t < p.popTicks && p.popTicks > 0)
        out.scale *= 1.0f + popScale * 0.5f * (1.0f + std::cos(3.14159265f * t / p.popTicks));
    if(t < glowTicks && glowTicks > 0) {
        float k = 1.0f - t / glowTicks;
        out.color = Lerp(out.color, Rainbow(t * p.hueSpeed + s.fromX * p.hueSpread, 1.0f), k * rainbow);
        out.intensity = 1.0f + glowIntensity * k;   // HDR: 形が変わった瞬間がいちばん明るい
    }
    return true;
}

// 2行以上でも、行が続いていて(間に空いた行が無い)、全部で30文字以内なら「数文字」の扱いにする。
// コマンドの短い出力と次のプロンプトが同じ更新で届いたときに、1行ずつ届いたときと同じに見せるため
AnimKind ClassifyAppear(int newGlyphs, int newRows, bool rowsContiguous) {
    if(newGlyphs <= 1) return AnimKind::Typed;
    if(newRows >= 2 && !(rowsContiguous && newGlyphs <= 30)) return AnimKind::Bulk;
    return AnimKind::Burst;
}

// 移動: 開始時のずれ(fromX, fromY)から、指数減衰で 0 へ近づく。
// 4tick(60fpsの1フレーム)ごとに、残りのずれの follow の割合だけ縮む。
// 残りのずれが kSnapPx より小さくなったら終わり
static constexpr float kSnapPx = 0.3f;
static bool AnimateMove(float t, const AnimState& s, const AnimationConfig& c,
                        const GlyphLook& base, GlyphLook& out) {
    out = base;
    if(!c.slideEnabled || c.follow >= 1.0f) return false;
    float remain = std::pow(1.0f - c.follow, t / kTicksPerFrame60);
    float dx = s.fromX * remain, dy = s.fromY * remain;
    if(std::max(std::fabs(dx), std::fabs(dy)) < kSnapPx) return false;
    out.offsetX += dx;
    out.offsetY += dy;
    return true;
}

// 消去: 背景色へ溶ける(フェードアウト)。終わったら文字を捨てる
// 消去のフェード: 不透明度で、下の背景(そのセルの背景色)へ溶かす。消え始めた瞬間に fadeStart(0.5 なら半分)にし、
// そこから 0 へ下げる。光をリニアで計算するときは、不透明度の重ね合わせも光の量で混ざるので、光の量でちょうど半分になる。
// 色を背景色へ寄せるやり方と違い、色のついた背景の上でも黒っぽいしみにならず、重なった新しい文字を暗く隠さない
static bool AnimateVanish(float t, const AnimState&, const AnimationConfig& c,
                          const GlyphLook& base, GlyphLook& out) {
    out = base;
    if(!c.fadeEnabled || t >= c.fadeTicks) return false;
    out.alpha *= std::clamp(c.fadeStart, 0.0f, 1.0f) * (1.0f - t / c.fadeTicks);   // 残っている不透明度
    return true;
}

// AnimKind の順に並べる。見た目はこの順に重ねる
static const Animation kAnimations[kAnimKindCount] = {
    {"typed",  AnimateTyped},
    {"burst",  AnimateBurst},
    {"recolor", AnimateRecolor},
    {"bulk",   AnimateBulk},
    {"reveal", AnimateReveal},
    {"ligature", AnimateLigature},
    {"move",   AnimateMove},
    {"vanish", AnimateVanish},
};

const char* AnimKindName(AnimKind kind) {
    int k = (int)kind;
    return (k >= 0 && k < kAnimKindCount) ? kAnimations[k].name : "-";
}

// t がマイナスのあいだは「まだ始まっていない」: 効果なし(out は base のまま)で、続いている扱い。
// 時間差で始める効果(1行の数文字の出現で、左の文字から順に始めるなど)に使う。
// 種別ごとの関数は t >= 0 だけを考えればよい
bool AnimateGlyph(AnimKind kind, float t, const AnimState& state,
                  const AnimationConfig& config, const GlyphLook& base, GlyphLook& out) {
    if(t < 0.0f) {
        out = base;
        return true;
    }
    return kAnimations[(int)kind].animate(t, state, config, base, out);
}

// 種別がまだ続いているか(見た目は捨てる)
static bool StillRunning(AnimKind kind, const AnimState& state, const AnimationConfig& c) {
    GlyphLook unused;
    return AnimateGlyph(kind, state.t, state, c, GlyphLook{}, unused);
}

// 種別を開始する。t = 0 で終わっているなら始めない。戻り値: 始めたか。
// delay を渡すと、t = -delay から始める(delay tick 後に効果が始まる。それまでは効果なし)
static bool StartAnim(VisualGlyph& g, AnimKind kind, const AnimationConfig& c,
                      float fromX = 0, float fromY = 0, float delay = 0) {
    AnimState s;
    s.active = true;
    s.fromX = fromX;
    s.fromY = fromY;
    if(!StillRunning(kind, s, c)) {
        g.Anim(kind) = AnimState{};
        return false;
    }
    s.t = -delay;
    g.Anim(kind) = s;
    return true;
}

// ---------------------------------------------------------------------------
// VisualTerminal
// ---------------------------------------------------------------------------
// グリフの見た目: 元の色・等倍・ずれ無しから始め、動いている種別を順に重ねる
GlyphLook VisualTerminal::LookOf(const VisualGlyph& g) const {
    GlyphLook look;
    look.color = g.fg;
    // 出現の効果の強さ: 出現の種別(Move より前)を重ねたあと、色を元の色から効果の色へ appearStrength だけ
    // 動かし、明るさの 1 を超える分にも appearStrength をかける。Lerp は線形なので、各種別の
    // Lerp(元の色, 効果の色, k) の k に appearStrength をかけたのと同じになる(Bulk のように Lerp を
    // 使わず白にする種別にも、同じように効く)
    const float strength = std::clamp(config.appearStrength, 0.0f, 1.0f);
    auto weaken = [&] {
        if(strength >= 1.0f) return;
        look.color = Lerp(g.fg, look.color, strength);
        look.intensity = 1.0f + (look.intensity - 1.0f) * strength;
    };
    for(int k = 0; k < kAnimKindCount; ++k) {
        if(k == (int)AnimKind::Move) weaken();
        const AnimState& s = g.anims[k];
        if(!s.active) continue;
        GlyphLook next;
        AnimateGlyph((AnimKind)k, s.t, s, config, look, next);
        look = next;
    }
    // カラーの絵文字: 出現の効果の明るさ(ふつうの文字では虹色の間の光)は、絵文字全体を白く飛ばして
    // しまうので、3割だけかける。光る絵文字は、出た瞬間に強く光り、種類ごとの動きをしながら落ち着く
    // (emoji.h)。出現の明るさとは掛け合わせず、明るいほうを取る(掛けると白い玉になって形が消える)
    if(g.cells == 2 && IsColorEmoji(g.ch)) look.intensity = 1.0f + (look.intensity - 1.0f) * 0.3f;
    if(g.lit) {
        if(const EmojiLight* light = EmojiLightOf(g.ch))
            look.intensity = std::max(look.intensity, 1.0f + (EmojiGlow(*light, g.lightT) - 1.0f) * strength);
    }
    return look;
}

// a が b より読む順で後ろにあるか(下の行ほど後ろ、同じ行なら右ほど後ろ)
static bool ReadsAfter(const VisualGlyph& a, const VisualGlyph& b, int cellHeight) {
    int ay = (int)std::lround(a.y / cellHeight), by = (int)std::lround(b.y / cellHeight);
    return ay != by ? ay > by : a.x > b.x;
}

// ---------------------------------------------------------------------------
// 同じ文字の並び(「oooo」など)の中での挿入・削除
//
// 「echoooo」の h と o の間に o を挿入すると「echooooo」になる。カーソルから右のセルは、どれも
// 同じ o のままなので ID も変わらず、新しい ID になるのは並びの右端の1つだけ。そのままでは、
// 挿入した位置ではなく右端の o が出現する。削除でも、右端の o が消える。
// 同じ文字どうしは見た目の区別がつかないので、表示の状態(効果の進み具合と位置)だけを入れ替え、
// 出現・消去はカーソルの位置で起こし、並びの残りを挿入・削除した数だけ滑らせる。
// ---------------------------------------------------------------------------

// target の表示状態を src のものにし、基準位置を (px, py) にする。見えていた位置から滑らせる
void VisualTerminal::AssignState(GlyphId target, const VisualGlyph& src, float px, float py) {
    VisualGlyph& g = glyphs_[target];
    bool seen = g.seen;
    GlyphLook now = LookOf(src);
    float fromX = src.x + now.offsetX - px;
    float fromY = src.y + now.offsetY - py;
    g = src;
    g.x = px;
    g.y = py;
    g.seen = seen;
    g.Anim(AnimKind::Move) = AnimState{};
    if(StartAnim(g, AnimKind::Move, config, fromX, fromY)) ++stats.moved;
}

// 挿入: 新しく書かれた文字が、カーソルのある行で、同じ文字の並びの右端に続いて n 個あり、
// カーソルがその並びの中にある(挿入した文字はカーソルの左 n 個)
void VisualTerminal::ShiftRunInsert(const TerminalScreen& screen, const std::vector<GlyphId>& written) {
    int cy = screen.CursorY(), cx = screen.CursorX();
    std::vector<int> xs;   // カーソルの行で新しく書かれた文字のセル位置
    for(GlyphId id : written) {
        const VisualGlyph& g = glyphs_[id];
        if((int)(g.y / cell_.height) == cy) xs.push_back((int)(g.x / cell_.width));
    }
    if(xs.empty()) return;
    std::sort(xs.begin(), xs.end());
    int s = xs.front(), e = xs.back(), n = (int)xs.size();
    if(e - s + 1 != n) return;                        // 続いていない
    const TerminalCell& first = screen.CellAt(s, cy);
    auto sameAs = [&](int x) {
        const TerminalCell& c = screen.CellAt(x, cy);
        return c.id != 0 && c.width == 1 && c.ch == first.ch && c.fg == first.fg;
    };
    for(int x = s; x <= e; ++x) if(!sameAs(x)) return;
    int a = s;                                        // 並びの左端
    while(a > 0 && sameAs(a - 1)) --a;
    int p = cx - n;                                   // 挿入した文字の位置(カーソルの左)
    if(p < a || p >= s) return;                       // カーソルが並びの中にない / すでに正しい位置

    // いまの状態: p..s-1 は前からの文字、s..e は新しい文字。
    // 入れ替え後: p..p+n-1 が新しい文字、p+n..e が前からの文字(n だけ右へ滑る)
    std::vector<VisualGlyph> states;
    for(int x = p; x <= e; ++x) states.push_back(glyphs_[screen.CellAt(x, cy).id]);
    int oldCount = s - p;
    float py = (float)(cy * cell_.height);
    for(int i = 0; i < n; ++i) {
        // 新しい文字は、その場(カーソルの左)で出現する。滑らせない
        VisualGlyph fresh = states[oldCount + i];
        fresh.x = (float)((p + i) * cell_.width);
        AssignState(screen.CellAt(p + i, cy).id, fresh, fresh.x, py);
    }
    for(int i = 0; i < oldCount; ++i)
        AssignState(screen.CellAt(p + n + i, cy).id, states[i], (float)((p + n + i) * cell_.width), py);
    ++stats.runShifts;
}

// 削除: カーソルのある行で、カーソルから続く同じ文字の並びのすぐ右で、同じ文字が n 個消えた
// (削除した文字はカーソルの位置から n 個)
void VisualTerminal::ShiftRunDelete(const TerminalScreen& screen) {
    int cy = screen.CursorY(), cx = screen.CursorX();
    const TerminalCell& at = screen.CellAt(cx, cy);
    if(at.id == 0 || at.width != 1) return;
    auto sameAs = [&](int x) {
        const TerminalCell& c = screen.CellAt(x, cy);
        return c.id != 0 && c.width == 1 && c.ch == at.ch && c.fg == at.fg;
    };
    int e = cx;                                       // 並びの右端
    while(e + 1 < screen.Columns() && sameAs(e + 1)) ++e;

    // この更新で消えた、同じ文字の、e+1 から続くもの
    std::vector<GlyphId> gone;
    for(int x = e + 1;; ++x) {
        GlyphId found = 0;
        for(auto& kv : glyphs_) {
            const VisualGlyph& g = kv.second;
            if(g.seen || g.Dying() || g.cells != 1 || g.ch != at.ch || g.fg != at.fg) continue;
            if((int)(g.y / cell_.height) == cy && (int)(g.x / cell_.width) == x) { found = kv.first; break; }
        }
        if(!found) break;
        gone.push_back(found);
    }
    if(gone.empty()) return;
    int n = (int)gone.size();

    // いまの状態の並び(位置 cx..e+n): 残った文字 cx..e と、消えた文字 e+1..e+n。
    // 入れ替え後: 消える文字は cx..cx+n-1 に置き、残った文字 cx..e は n だけ右の状態を受け取る(左へ滑る)
    std::vector<VisualGlyph> states;
    for(int x = cx; x <= e; ++x) states.push_back(glyphs_[screen.CellAt(x, cy).id]);
    for(GlyphId id : gone) states.push_back(glyphs_[id]);
    float py = (float)(cy * cell_.height);
    for(int x = cx; x <= e; ++x)
        AssignState(screen.CellAt(x, cy).id, states[x - cx + n], (float)(x * cell_.width), py);
    for(int i = 0; i < n; ++i) {
        // 消える文字は、もとの位置で消える(滑らせない)
        VisualGlyph& g = glyphs_[gone[i]];
        g = states[i];
        g.seen = false;
    }
    ++stats.runShifts;
}

bool VisualTerminal::Tick(const TerminalScreen& screen, float dt, float realDt) {
    if(realDt < 0.0f) realDt = dt;
    for(auto& kv : glyphs_) kv.second.seen = false;
    stats = TickStats{};
    ++tickCount_;
    clock_ += dt;
    pageHintAge_ += dt;
    if(pageHintAge_ >= 120.0f) pageHint_ = 0;   // ページ送りの手がかりは 0.5秒で切れる
    arrowHintAge_ += dt;
    if(arrowHintAge_ >= 120.0f) arrowHintX_ = arrowHintY_ = 0;

    // 真実(格子)を走査し、GlyphId で表示状態を対応づける。
    // 初めて見るIDのうち、前回の Tick 以降に振られたものは「新しく書かれた」文字、
    // それより古いものは「前からあって、また見えた」文字(代替画面からの復帰など)
    std::vector<GlyphId> written;       // 新しく書かれた文字(種別は全部を数えてから決める)
    std::vector<GlyphId> revealed;      // 前からあって、また見えた文字(スクロールバッファから戻った行など)
    std::vector<GlyphId> movedNow;      // この更新で別のセルへ移った文字(スクロールの範囲を絞ったとき、範囲の外の分を止める)
    int writtenRows = 0, lastRow = -1;
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            if(cell.id == 0) continue;
            float px = (float)(x * cell_.width);
            float py = (float)(y * cell_.height);
            auto it = glyphs_.find(cell.id);
            if(it == glyphs_.end()) {
                VisualGlyph g;
                g.x = px;
                g.y = py;
                if(cell.id < seenNextId_) {
                    StartAnim(g, AnimKind::Reveal, config);
                    g.born = AnimKind::Reveal;
                    g.bornTick = tickCount_;
                    ++stats.revealed;
                    revealed.push_back(cell.id);
                } else {
                    written.push_back(cell.id);
                    if(y != lastRow) { ++writtenRows; lastRow = y; }
                }
                it = glyphs_.emplace(cell.id, g).first;
            } else if(it->second.x != px || it->second.y != py) {
                // 別のセルへ移った: 今見えている位置から、新しいセルへ移動
                VisualGlyph& g = it->second;
                GlyphLook now = LookOf(g);
                float fromX = g.x + now.offsetX - px;
                float fromY = g.y + now.offsetY - py;
                g.x = px;
                g.y = py;
                g.exiting = false;   // 範囲の外へ流れ去る途中で、また見えた(スクロールバッファを行き来したとき)
                StartAnim(g, AnimKind::Move, config, fromX, fromY);
                ++stats.moved;
                movedNow.push_back(cell.id);
            }
            VisualGlyph& g = it->second;
            g.ch = cell.ch;
            g.cells = (cell.width == 2) ? 2 : 1;
            g.fg = cell.fg;
            g.bold = cell.bold;
            g.italic = cell.italic;
            g.seen = true;
        }
    }
    seenNextId_ = screen.NextId();

    // 端末が自分でスクロールした記録を読み、範囲ごとに足し合わせる(1回の更新で何行ずれたか)。
    // 押し出された行を範囲の外へ流し、空いた所に書かれた行を外から滑り込ませるのに使う
    // inferred: 書き直しから推定したスクロール(端末が自分でスクロールしたのではない)
    struct ScrollRegion { int top, bottom, delta; bool inferred = false; };
    std::vector<ScrollRegion> scrollRegions;
    scrollBuffer_.clear();
    screen.ScrollsSince(seenScrolls_, scrollBuffer_);
    seenScrolls_ = screen.ScrollCount();
    for(const ScrollEvent& e : scrollBuffer_) {
        bool merged = false;
        for(ScrollRegion& r : scrollRegions) {
            if(r.top == e.top && r.bottom == e.bottom) { r.delta += e.delta; merged = true; break; }
        }
        if(!merged) scrollRegions.push_back({e.top, e.bottom, e.delta, false});
    }
    for(ScrollRegion& r : scrollRegions) {
        int height = r.bottom - r.top + 1;
        r.delta = std::clamp(r.delta, -height, height);
        if(std::abs(r.delta) > std::abs(stats.scrollDelta)) stats.scrollDelta = r.delta;
    }
    // 行 row が、範囲の「押し出された側」か「空いた側」か
    auto inLeavingBand = [](const ScrollRegion& r, int row) {
        int k = std::abs(r.delta);
        return r.delta < 0 ? (row >= r.top && row < r.top + k) : (row > r.bottom - k && row <= r.bottom);
    };
    auto inEnteringBand = [](const ScrollRegion& r, int row) {
        int k = std::abs(r.delta);
        return r.delta < 0 ? (row > r.bottom - k && row <= r.bottom) : (row >= r.top && row < r.top + k);
    };
    // この更新で消えた文字(seen でない文字)の、スクロールした後の行。消えた文字の y はスクロールの前の
    // 位置のまま(スクロールで動かすのは、まだ見えている文字だけ)なので、同じセルに書かれた文字と
    // 比べるには、スクロールの分をずらす必要がある。押し出されて範囲の外へ出た文字(下で流れ去らせる)と、
    // 推定したスクロールの範囲の文字(滑ってきた行が中身を引き継ぐので、下で捨てる)は、どのセルにも
    // いないので kNoRow を返す。これを見ないと、less のページ送りで、前のページと同じ文字が同じセルに
    // 来た所(od の「00」、アドレスの変わらない桁)だけが、押し出された文字の状態を引き継いで滑らない
    constexpr int kNoRow = INT_MIN;
    auto rowAfterScroll = [&](int row) {
        for(const ScrollRegion& r : scrollRegions) {
            if(r.delta == 0 || row < r.top || row > r.bottom) continue;
            if(r.inferred || inLeavingBand(r, row)) return kNoRow;
            return row + r.delta;
        }
        return row;
    };

    // 書き直しからスクロールを推定する(emacs のページ送りなど。ConPTY はスクロールの命令ではなく、
    // 行ごとに変わった所だけを書き直して送ってくる)。
    //   1. 行ごとに中身(文字・色)のハッシュを作り、前回の更新の行と比べる。どの行がどこへ動いたかは、
    //      文字だけのハッシュで探す(Csvi の縞模様のように、背景色が画面の行に付いたまま文字だけが
    //      動くアプリがある。色まで比べると、どの行も一致しない)
    //   2. 変わった行が、前回のどの行と同じかを探し、ずれ Δ を投票する(空の行は数えない)
    //   3. いちばん多い Δ が 2票以上なら、その Δ で一致した行と、空いた側の変わった行を、
    //      スクロールした範囲とみなす
    //   4. 範囲の中で残った行(一致した行)の文字は、ID にかかわらず Δ 行ぶん滑らせる
    //      (古い中身なので出現の効果はつけない)。空いた側の行は外から滑り込み、押し出された行は
    //      外へ流れ去る(端末が自分でスクロールしたときと同じ扱い)
    std::vector<uint64_t> rowHash(screen.Rows());
    std::vector<uint64_t> rowText(screen.Rows());   // 文字と幅だけのハッシュ(行の行き先を探すのに使う)
    std::vector<uint8_t> rowBlank(screen.Rows());
    std::vector<int> rowInk(screen.Rows());   // 空白でない文字の数(1票だけで決めてよいかの判断に使う)
    std::vector<uint8_t> rowBar(screen.Rows());   // 背景色が行の大半を塗っている(モードラインなどの帯)
    for(int y = 0; y < screen.Rows(); ++y) {
        uint64_t h = 1469598103934665603ull, t = h;
        bool blank = true;
        int ink = 0, colored = 0;
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& c = screen.CellAt(x, y);
            if(c.ch != U' ' || c.bg != kDefaultBg) blank = false;
            if(c.ch != U' ' && c.width != 0) ++ink;
            if(c.bg != kDefaultBg) ++colored;
            uint64_t v = (uint64_t)c.ch ^ ((uint64_t)c.fg << 21) ^ ((uint64_t)c.bg << 42) ^ ((uint64_t)c.width << 62);
            h = (h ^ v) * 1099511628211ull;
            t = (t ^ ((uint64_t)c.ch ^ ((uint64_t)c.width << 62))) * 1099511628211ull;
        }
        rowHash[y] = h;
        rowText[y] = t;
        rowBlank[y] = blank;
        rowInk[y] = ink;
        rowBar[y] = colored * 2 >= screen.Columns();
    }
    std::unordered_set<GlyphId> shiftedWritten;   // 推定したスクロールで動いた古い中身(出現の効果をつけない)
    // 推定したスクロールの範囲の中で残った行の文字(書き直された文字も、ID が残った文字も)を Δ 行ぶん滑らせる。
    // 空いた側の行で ID が残った文字も、外から滑り込ませる(書かれた文字は、あとの「滑り込み」で扱う)
    auto shiftInferredRows = [&](const ScrollRegion& r) {
        std::unordered_set<GlyphId> writtenSet(written.begin(), written.end());
        for(int y = r.top; y <= r.bottom; ++y) {
            bool entering = inEnteringBand(r, y);
            for(int x = 0; x < screen.Columns(); ++x) {
                GlyphId id = screen.CellAt(x, y).id;
                if(id == 0) continue;
                bool isWritten = writtenSet.count(id) != 0;
                if(entering && isWritten) continue;
                VisualGlyph& g = glyphs_[id];
                g.Anim(AnimKind::Move) = AnimState{};
                if(StartAnim(g, AnimKind::Move, config, 0, -r.delta * (float)cell_.height)) {
                    if(entering) {
                        g.clipped = true;
                        g.clipTop = (float)(r.top * cell_.height);
                        g.clipBottom = (float)((r.bottom + 1) * cell_.height);
                    }
                    ++stats.moved;
                }
                if(!entering && isWritten) shiftedWritten.insert(id);
            }
        }
    };
    // 端末のスクロールの範囲を、実際に動いた行に絞る。ConPTY は、アプリがスクロールの範囲(DECSTBM)の中だけを
    // スクロールしても、画面全体をスクロールしてから、範囲の外の行を元どおりに書き直して送ってくることがある
    // (vim で窓を上下に分けて、上の窓だけをスクロールしたとき)。そのまま画面全体のスクロールとして扱うと、
    // 動いていない下の窓まで滑って見える。
    //   行ごとに、前回の更新と比べて「スクロールのずれで一致する(動いた)」「同じ行と一致する(動いていない)」を見る
    //   (文字と幅だけで比べる。空の行と、どちらとも一致する行は数えない)。動いた行の上端と下端から、本当の範囲を
    //   出す(空いた側の |Δ| 行も含める)。範囲の外に動いていない行が1行以上あり、動いた行が無いときだけ絞る
    //   (範囲の外の書き直された行は、その場で書き換わる)
    //   動いていない行は、スクロールの後に書き直されたはずなので、そのときに書かれた文字がある行だけを数える。
    //   同じ文字ばかりの行が並んでいると、スクロールで運ばれてきただけの行も、前と同じに見える
    if(screen.ViewOffset() == 0 && prevRowText_.size() == rowText.size()) {
        int rows = screen.Rows();
        for(ScrollRegion& r : scrollRegions) {
            int d = r.delta;
            if(r.inferred || d == 0) continue;
            auto moved = [&](int y) {
                int from = y - d;
                return from >= r.top && from <= r.bottom && !rowBlank[y] && !prevRowBlank_[from] &&
                       prevRowText_[from] == rowText[y] && prevRowText_[y] != rowText[y];
            };
            GlyphId scrolledAt = 0;   // これ以降の番号の文字は、スクロールの後に書かれた
            for(const ScrollEvent& e : scrollBuffer_)
                if(e.top == r.top && e.bottom == r.bottom) scrolledAt = e.nextId;
            auto rewritten = [&](int y) {
                for(int x = 0; x < screen.Columns(); ++x)
                    if(screen.CellAt(x, y).id >= scrolledAt) return true;
                return false;
            };
            auto pinned = [&](int y) {
                int from = y - d;
                bool fromSame = from >= r.top && from <= r.bottom && prevRowText_[from] == rowText[y];
                return !rowBlank[y] && !prevRowBlank_[y] && prevRowText_[y] == rowText[y] && !fromSame &&
                       rewritten(y);
            };
            int firstMoved = -1, lastMoved = -1;
            for(int y = r.top; y <= std::min(r.bottom, rows - 1); ++y)
                if(moved(y)) { if(firstMoved < 0) firstMoved = y; lastMoved = y; }
            if(firstMoved < 0) continue;
            int k = std::abs(d);
            int top = d < 0 ? firstMoved : std::max(r.top, firstMoved - k);
            int bottom = d < 0 ? std::min(r.bottom, lastMoved + k) : lastMoved;
            if(top == r.top && bottom == r.bottom) continue;
            if(bottom - top + 1 <= k) continue;
            int pinnedOutside = 0;
            for(int y = r.top; y <= std::min(r.bottom, rows - 1); ++y)
                if((y < top || y > bottom) && pinned(y)) ++pinnedOutside;
            if(pinnedOutside == 0) continue;
            // 範囲の外になった行で、スクロールに運ばれて同じ文字の上に来たので残った文字(ID が続いた文字)は、
            // 動いていないのと同じなので、滑らせずにその場に置く(下の窓の所々の文字だけが1行滑って見えた)
            for(GlyphId id : movedNow) {
                VisualGlyph& g = glyphs_[id];
                int row = (int)std::lround(g.y / cell_.height);
                if(row < r.top || row > r.bottom || (row >= top && row <= bottom)) continue;
                g.Anim(AnimKind::Move) = AnimState{};
                --stats.moved;
            }
            r.top = top;
            r.bottom = bottom;
            ++stats.scrollNarrowed;
        }
    }
    if(config.inferScroll && scrollRegions.empty() && prevRowHash_.size() == rowHash.size()) {
        int rows = screen.Rows();
        auto changed = [&](int y) { return rowHash[y] != prevRowHash_[y]; };
        int changedRows = 0;
        for(int y = 0; y < rows; ++y) if(changed(y)) ++changedRows;
        if(changedRows >= 3) {
            // 変わった行(空白以外が4文字以上)ごとに、同じ文字の古い行を探し、そのずれ d に票を入れる。
            // 古い画面に同じ行が k 回出てくるなら、どれから来たか分からないので、それぞれに 1/k 票ずつ入れる
            // (表のくり返しのような行は、並びごと一致して初めて票が集まる。一度しか出てこない行は 1 票)。
            // 偶然の一致は、次の「一致しうる行のうち、本当に一致した割合」でも落とす
            std::unordered_map<uint64_t, std::vector<int>> oldRowsOf;
            for(int i = 0; i < rows; ++i) if(!prevRowBlank_[i]) oldRowsOf[prevRowText_[i]].push_back(i);
            std::unordered_map<int, float> votes;
            std::unordered_map<int, int> longestVoter;
            for(int j = 0; j < rows; ++j) {
                if(rowBlank[j] || !changed(j) || rowInk[j] < 4) continue;
                auto f = oldRowsOf.find(rowText[j]);
                if(f == oldRowsOf.end()) continue;
                const float weight = 1.0f / f->second.size();
                for(int i : f->second) {
                    if(i == j) continue;
                    votes[j - i] += weight;
                    longestVoter[j - i] = std::max(longestVoter[j - i], rowInk[j]);
                }
            }
            // 候補ごとに「一致しうる行のうち、本当に一致した割合」を確かめる。本当のずれなら、両方が
            // 空でない行の大半が一致するはず。小さなずれは一致しうる行が多いので、偶然の2票では割合が低い。
            // 大きなずれ(ページ送り)は一致しうる行が1〜2行しかないので、1〜2行の一致で十分になる
            auto matchRatio = [&](int d, int& matched) {
                int possible = 0;
                matched = 0;
                for(int j = 0; j < rows; ++j) {
                    int i = j - d;
                    if(i < 0 || i >= rows || rowBlank[j] || prevRowBlank_[i] || !changed(j)) continue;
                    ++possible;
                    if(prevRowText_[i] == rowText[j]) ++matched;
                }
                return possible > 0 ? (float)matched / possible : 0.0f;
            };
            // スクロールは、続いた行の帯をまるごと動かし、空いた側には新しい中身を書く。そこで、
            //   * 一致した行のいちばん上から下までの行は、書き直されなかった行も含めて、全部がそのずれと
            //     矛盾しない(一致するか、前後とも空)こと
            //   * 空いた側(下へずれたなら帯の上、上へずれたなら帯の下)の |d| 行のうち、書き直されずに
            //     残った(空でない)行が、帯の行数の半分以下であること(新しい中身が、たまたま前と同じ
            //     行になることはあるので、1行でもあれば違う、とはしない)
            // 離れた行どうしや、たまたま同じ形の行どうし(テトリスの盤面の空の行と、横の枠の行)が一致した
            // だけなら、間の行が食い違うか、空いたはずの側の多くが書き直されずに残っている
            auto bandFits = [&](int d) {
                int jmin = INT_MAX, jmax = -1;
                for(int j = 0; j < rows; ++j) {
                    int i = j - d;
                    if(i < 0 || i >= rows || rowBlank[j] || !changed(j) || prevRowText_[i] != rowText[j]) continue;
                    jmin = std::min(jmin, j);
                    jmax = std::max(jmax, j);
                }
                if(jmax < 0) return false;
                for(int j = jmin; j <= jmax; ++j) {
                    int i = j - d;
                    if(!((rowBlank[j] && prevRowBlank_[i]) || prevRowText_[i] == rowText[j])) return false;
                }
                int from = d > 0 ? jmin - d : jmax + 1, to = d > 0 ? jmin - 1 : jmax - d, stale = 0;
                for(int j = std::max(0, from); j <= std::min(rows - 1, to); ++j)
                    if(!changed(j) && !rowBlank[j]) ++stale;
                return stale * 2 <= jmax - jmin + 1;
            };
            // 短い帯がそっくり動いたか: ずれた先と一致した(空でない)行のうち、古い画面に一度しか出てこない行が
            // 2 行以上あり、空いた側の |d| 行が画面の中にあって、すべて書き直されていること(bandFits と合わせて使う)。
            // 一度しか出てこない行に限るのは、ローグの部屋の `|.........|` のような、同じ行が並ぶ所で、@ が 1 行
            // 動いただけなのを、部屋の行がずれたと取り違えないため
            auto smallBandFits = [&](int d) {
                int jmin = INT_MAX, jmax = -1, uniqueRows = 0;
                for(int j = 0; j < rows; ++j) {
                    int i = j - d;
                    if(i < 0 || i >= rows || rowBlank[j] || !changed(j) || prevRowText_[i] != rowText[j]) continue;
                    jmin = std::min(jmin, j);
                    jmax = std::max(jmax, j);
                    auto f = oldRowsOf.find(rowText[j]);
                    if(f != oldRowsOf.end() && f->second.size() == 1) ++uniqueRows;
                }
                if(uniqueRows < 2) return false;
                int from = d > 0 ? jmin - d : jmax + 1, to = d > 0 ? jmin - 1 : jmax - d;
                if(from < 0 || to >= rows) return false;
                for(int j = from; j <= to; ++j) if(!changed(j)) return false;
                return true;
            };
            int best = 0, bestMatched = 0;
            float bestVotes = 0;
            bool ambiguous = false;
            const float eps = 1e-4f;   // 1/k を足し合わせた票の、丸めの誤差
            for(auto& v : votes) {
                int matched = 0;
                float ratio = matchRatio(v.first, matched);
                // 2票未満なら、大きな書き直し(8行以上)で、1票以上あり、その行が十分に長い
                // (空白以外が8文字以上)ときだけ(ページ送りでは、重なって残る行が1行のこともある)
                // または、1票でも、短い帯がそっくり動いたとき(emacs で Enter を押して、下の `return 0;` と `}` の
                // 2行だけが1行下がった、など。`}` は短くて票にならない)。帯が 2 行以上で、その行が全部ずれた先と
                // 一致し、空いた側の行がすべて書き直されていること
                bool valid = ratio >= 0.5f && bandFits(v.first) &&
                             (v.second >= 2 - eps || (v.second >= 1 - eps && changedRows >= 8 && longestVoter[v.first] >= 8) ||
                              (v.second >= 1 - eps && smallBandFits(v.first)));
                if(!valid) continue;
                // 票の多いほう、同じなら一致した行が多いほう、同じなら直前の ↑↓ の向き(↓ は中身が上へ)のほう。
                // それでも並ぶ候補が2つ以上あれば、どちらとも決められない(同じ2行がくり返す画面など)ので推定しない
                bool hinted = arrowHintY_ != 0 && (v.first < 0) == (arrowHintY_ > 0);
                bool bestHinted = best != 0 && arrowHintY_ != 0 && (best < 0) == (arrowHintY_ > 0);
                bool tie = std::abs(v.second - bestVotes) < eps;
                if(best != 0 && tie && matched == bestMatched && hinted == bestHinted) {
                    ambiguous = true;
                } else if((!tie && v.second > bestVotes) || (tie && matched > bestMatched) ||
                          (tie && matched == bestMatched && hinted && !bestHinted)) {
                    best = v.first;
                    bestVotes = v.second;
                    bestMatched = matched;
                    ambiguous = false;
                }
            }
            if(ambiguous) {
                best = 0;
                bestVotes = 0;
            }
            stats.inferChangedRows = changedRows;
            stats.inferBest = best;
            stats.inferVotes = (int)std::lround(bestVotes);

            // 手がかりの行が無いとき(ページの境目で重なって残る行が、空の行や ``` のような短い行だけ)は、
            // 直前に送ったページ送りのキー(PageDown / PageUp / C-v / M-v)を手がかりにする。
            //   * 範囲: 変わらず空でもない行(メニューバー、モードライン)で区切られた、いちばん長い行の並び
            //   * ずれ: キーの向きで、範囲の高さの半分以上のずれのうち、重なる行が最も矛盾しないもの
            //     (一致する行は加点、食い違う行は減点)。同点なら前回のページの大きさ、無ければ高さ − 2
            bool fromHint = false;
            int barTop = -1, barBottom = -2;
            ScrollRegion hinted{0, 0, 0, true};
            if(bestVotes < eps && pageHint_ != 0 && pageHintAge_ < 120.0f && changedRows >= 8) {
                // 窓が上下に分かれていれば、書き直された行のいちばん多い窓を選ぶ(いちばん高い窓とは限らない)。
                // 区切り: モードラインのような帯(行番号などで毎回変わっても区切り)。範囲の中に偶然
                // 前後で同じ行(``` など)があっても区切らない。そのうえで、範囲の上下の端にある、
                // 変わらず空でもない行(メニューバーなど)を外す
                int bestTop = -1, bestBottom = -2, bestChanged = 0;
                for(int y = 0; y < rows;) {
                    if(rowBar[y]) { ++y; continue; }
                    int top = y, count = 0;
                    for(; y < rows && !rowBar[y]; ++y) count += changed(y);
                    if(count > bestChanged) { bestTop = top; bestBottom = y - 1; bestChanged = count; }
                }
                // 前回のページの大きさは、同じ窓(同じ区切り)のものだけを使う
                const int pageRows = lastPageTop_ == bestTop && lastPageBottom_ == bestBottom ? lastPageRows_ : 0;
                barTop = bestTop;
                barBottom = bestBottom;
                // (空の行は外さない: ページの端が空の行のこともあり、外すと範囲がページより狭くなる)
                auto unchangedInk = [&](int y) { return !changed(y) && !rowBlank[y]; };
                while(bestTop <= bestBottom && unchangedInk(bestTop)) ++bestTop;
                while(bestBottom >= bestTop && unchangedInk(bestBottom)) --bestBottom;
                int height = bestBottom - bestTop + 1;
                if(height >= 4) {
                    int preferred = pageRows > 0 ? pageRows : height - 2;
                    auto scoreOf = [&](int d) {   // 重なる行が、ずれ d とどれだけ矛盾しないか
                        float score = 0;
                        for(int j = bestTop; j <= bestBottom; ++j) {
                            int i = j - d;
                            if(i < bestTop || i > bestBottom) continue;
                            if(rowBlank[j] && prevRowBlank_[i]) score += 0.5f;
                            else if(rowBlank[j] || prevRowBlank_[i]) score -= 1.0f;
                            else if(prevRowText_[i] == rowText[j]) score += 2.0f;
                            else score -= 3.0f;
                        }
                        return score;
                    };
                    int sign = pageHint_ > 0 ? -1 : 1;   // PageDown は中身が上へ
                    float bestScore = -1e9f;
                    int bestDelta = 0;
                    // 前回のページの大きさ(またはその目安)が矛盾しなければ、それを使う(ページの大きさは
                    // 同じ窓ではいつも同じ。重なる行が空ばかりだと、他の大きさとも区別がつかないため)
                    if(preferred >= 1 && preferred < height && scoreOf(sign * preferred) >= 0) {
                        bestScore = scoreOf(sign * preferred);
                        bestDelta = sign * preferred;
                    } else {
                        for(int size = std::max(1, height / 2); size <= height - 1; ++size) {
                            float score = scoreOf(sign * size);
                            bool better = score > bestScore ||
                                (score == bestScore && std::abs(size - preferred) < std::abs(std::abs(bestDelta) - preferred));
                            if(better) { bestScore = score; bestDelta = sign * size; }
                        }
                    }
                    // どれも矛盾するが、ページの大きさを前に根拠つきで確かめてあるなら、それを使う
                    // (キーでページ送りしたことは確か。窓の下端の、途中までしか見えない行が前後で
                    // 違って見えることなどで、重なる行が食い違うことがある)
                    if(bestScore < 0 && pageRows > 0 && pageRows < height) {
                        bestScore = 0;
                        bestDelta = sign * pageRows;
                    }
                    if(bestScore >= 0) {
                        hinted = {bestTop, bestBottom, bestDelta, true};
                        fromHint = true;
                        stats.inferBest = bestDelta;
                    }
                }
            }
            // 左右に分けた窓の片方だけが書き直されたのなら、行をまるごと動かすスクロールではない
            // (emacs の C-x 3 で右の窓だけをページ送りしたとき。ConPTY は右の窓の列だけを書き直して送ってくる)。
            //   範囲の行の左端(または右端)から、前回と同じ文字の列が 8 列以上続く(両端から全部の列が続くなら、
            //   行全体が変わっていないので数えない)。その列の並びが、行ごとに「前回の同じ行」とは一致し、
            //   「ずれ d の元の行」とは一致しない(空でない)行が 2 行以上あり、範囲の空でない行の半分以上なら、
            //   その列は動いていない。そのときは推定しない
            // (行頭がそろった行どうし(字下げ、「text line 1..」)は、ずれの元の行とも一致するので証拠にしない。
            // 行をまるごと滑らせると、動いていない側の窓まで滑る。とくにページ送りのキーの手がかりは、
            // 行が一致しなくても前回のページの大きさで滑らせるので、長く使っていると誤って滑っていた)
            const int cols = screen.Columns();
            // 前回の Tick のセル(横スクロールの推定用に、文字と幅を覚えてある。ここではまだ前回のまま)
            const bool havePrevCells = prevCellCols_ == cols && prevCells_.size() == (size_t)rows * cols;
            auto prevCh = [&](int x, int y) { return (char32_t)(prevCells_[(size_t)y * cols + x] & 0xffffffffu); };
            auto sideUntouched = [&](int top, int bottom, int d) {
                if(!havePrevCells || d == 0) return false;
                for(int side = 0; side < 2; ++side) {
                    auto colX = [&](int k) { return side == 0 ? k : cols - 1 - k; };
                    int k = 0;
                    for(; k < cols; ++k) {
                        int x = colX(k);
                        bool same = true;
                        for(int y = top; y <= bottom && same; ++y) same = screen.CellAt(x, y).ch == prevCh(x, y);
                        if(!same) break;
                    }
                    if(k < 8 || k >= cols) continue;
                    // その列の並びが行ごとに違うこと(どの行も同じ並びなら、共通の行頭なので、ずれと矛盾しない)
                    auto sameBlock = [&](int y1, int y2) {
                        for(int i = 0; i < k; ++i) if(screen.CellAt(colX(i), y1).ch != screen.CellAt(colX(i), y2).ch) return false;
                        return true;
                    };
                    int pinned = 0, inked = 0, firstInked = -1;
                    bool varies = false;
                    for(int y = top; y <= bottom; ++y) {
                        bool ink = false;
                        for(int i = 0; i < k && !ink; ++i) ink = screen.CellAt(colX(i), y).ch != U' ';
                        if(!ink) continue;
                        ++inked;
                        if(firstInked < 0) firstInked = y;
                        else if(!varies && !sameBlock(firstInked, y)) varies = true;
                        // ずれの元の行が範囲の中にあれば、それと違うこと。範囲の外から入ってきた行(ページ送りの大部分)は、
                        // 新しく書かれるはずの行が前と同じ並びのまま残っているので、それだけで証拠になる
                        int from = y - d;
                        bool sameAsFrom = from >= top && from <= bottom;
                        for(int i = 0; i < k && sameAsFrom; ++i) sameAsFrom = prevCh(colX(i), from) == screen.CellAt(colX(i), y).ch;
                        if(!sameAsFrom) ++pinned;
                    }
                    if(varies && pinned >= 2 && pinned * 2 >= inked) return true;
                }
                return false;
            };
            if(fromHint && sideUntouched(hinted.top, hinted.bottom, hinted.delta)) {
                pageHint_ = 0;
                fromHint = false;
                stats.inferSplit = true;
            }
            if(fromHint) {
                pageHint_ = 0;   // 手がかりは1回だけ使う
                lastPageRows_ = std::abs(hinted.delta);
                lastPageTop_ = barTop;
                lastPageBottom_ = barBottom;
                ScrollRegion r = hinted;
                scrollRegions.push_back(r);
                stats.scrollDelta = r.delta;
                stats.inferredScroll = true;
                stats.inferFromHint = true;
                stats.inferTop = r.top;
                stats.inferBottom = r.bottom;
                shiftInferredRows(r);
            } else if(bestVotes >= eps) {
                int k = std::abs(best), jmin = INT_MAX, jmax = -1;
                for(int j = 0; j < rows; ++j) {
                    int i = j - best;
                    if(rowBlank[j] || !changed(j) || i < 0 || i >= rows || prevRowText_[i] != rowText[j]) continue;
                    jmin = std::min(jmin, j);
                    jmax = std::max(jmax, j);
                }
                // 範囲は、一致した行から、ずれと矛盾しない行(一致する行と、前後とも空の行)の続く限り広げる。
                // 空の行は書き直されない(前も後も空なら「変わっていない」に見える)ので、
                // 空の行で範囲が途切れないよう、どちらでもよい行として扱う
                auto consistent = [&](int j) {
                    int i = j - best;
                    if(j < 0 || j >= rows || i < 0 || i >= rows) return false;
                    return (rowBlank[j] && prevRowBlank_[i]) || prevRowText_[i] == rowText[j];
                };
                ScrollRegion r{jmin, jmax, best, true};
                while(consistent(r.top - 1)) --r.top;
                while(consistent(r.bottom + 1)) ++r.bottom;
                // 空いた側へ: 変わった行か空の行の続く限り、ずれの行数まで広げる
                // (モードラインのように、変わらず空でもない行で止まる)
                if(best < 0) {
                    int limit = r.bottom + k;
                    while(r.bottom + 1 < rows && r.bottom + 1 <= limit &&
                          (changed(r.bottom + 1) || rowBlank[r.bottom + 1])) ++r.bottom;
                } else {
                    int limit = r.top - k;
                    while(r.top - 1 >= 0 && r.top - 1 >= limit && (changed(r.top - 1) || rowBlank[r.top - 1])) --r.top;
                }
                if(sideUntouched(r.top, r.bottom, best)) {
                    stats.inferSplit = true;
                } else {
                    if(std::abs(best) >= (r.bottom - r.top + 1) / 2) {   // ページ送りの大きさと、その窓
                        lastPageRows_ = std::abs(best);
                        lastPageTop_ = lastPageBottom_ = jmin;
                        while(lastPageTop_ > 0 && !rowBar[lastPageTop_ - 1]) --lastPageTop_;
                        while(lastPageBottom_ + 1 < rows && !rowBar[lastPageBottom_ + 1]) ++lastPageBottom_;
                    }
                    scrollRegions.push_back(r);
                    stats.scrollDelta = best;
                    stats.inferredScroll = true;
                    stats.inferTop = r.top;
                    stats.inferBottom = r.bottom;
                    shiftInferredRows(r);
                }
            }
        }
    }
    prevRowHash_ = rowHash;
    prevRowText_ = rowText;
    prevRowBlank_ = rowBlank;
    // 書き直しから横スクロールを推定する(Csvi で列を移ったときなど。行を全部書き直して送ってくる)。
    // 新しく書かれた文字が3行以上にあり、縦のスクロールが無い更新だけを見る。比べるのは文字と幅だけ。
    // 画面の全部の行について、ずれ s ごとに、前回の更新の中身を s 桁ずらして重ね、
    //   一致 M(s): 新しい x の空白でないセルが、古い x + s と同じ(全部の行の合計。全角は 2 と数える)
    //   重なり P(s): 新しい x の空白でないセルのうち、x + s が画面の中にあるもの
    // を数え、次の3つを満たす s のうち、M(s) がいちばん大きいもの(同じなら、直前の ← → の向き。
    // それでも並ぶものがあれば、決められないので推定しない)を横スクロールとみなす。
    //   1. 重なりの半分以上が一致する(M(s) ≥ P(s) / 2)
    //   2. ずらさないより多く一致する(M(s) > M(0))。書き直されなかった行も数えるので、画面の一部だけが
    //      動いた(テトリスのブロック、小さな絵のアニメーション)ときは、動かない所がずらさずに一致して外れる
    //   3. 書き直された行のうち、ずらしたほうがよく合う行(m(s) > m(0))が3行以上ある
    // ずらしたほうがよく合う行では、新しく書かれた文字と、そのずれで説明できる残った文字(古い x + s に
    // 同じ文字があったか、x + s が画面の外)を s だけ横から滑らせる(出現の効果はつけない)。消えた古い文字は、
    // 行き先に同じ文字が来ていれば捨て(滑ってきた文字が引き継ぐ)、それ以外は滑りながら消える
    std::unordered_map<GlyphId, float> hLeaving;   // 横スクロールで流れ去る文字と、そのずれ(px。NaN は捨てる)
    if(config.inferHScroll && config.slideEnabled && scrollRegions.empty() && !written.empty()) {
        const int cols = screen.Columns();
        auto rowOf = [this](const VisualGlyph& g) { return (int)std::lround(g.y / cell_.height); };
        std::unordered_map<int, int> newCount;   // 行 → 新しく書かれた文字の数
        for(GlyphId id : written) ++newCount[rowOf(glyphs_[id])];
        if(newCount.size() >= 3 && prevCellCols_ == cols && (int)prevCells_.size() == cols * screen.Rows()) {
            auto cellKey = [](const TerminalCell& c) { return (uint64_t)c.ch | ((uint64_t)c.width << 32); };
            auto inked = [](uint64_t k) { return (k & 0xffffffffu) != U' ' && (k >> 32) != 0; };
            struct RowFit { int y; std::vector<uint64_t> now; std::vector<int> m; };   // m[s + cols]
            std::vector<RowFit> fits;
            std::vector<long> M(2 * cols, 0), P(2 * cols, 0);
            for(auto& nc : newCount) {
                int y = nc.first;
                if(y < 0 || y >= screen.Rows()) continue;
                RowFit fit{y, std::vector<uint64_t>(cols), std::vector<int>(2 * cols, 0)};
                for(int x = 0; x < cols; ++x) fit.now[x] = cellKey(screen.CellAt(x, y));
                const uint64_t* old = &prevCells_[(size_t)y * cols];
                for(int s = 1 - cols; s < cols; ++s) {
                    int m = 0, p = 0;
                    for(int x = std::max(0, -s); x < cols && x + s < cols; ++x) {
                        if(!inked(fit.now[x])) continue;
                        int w = (int)(fit.now[x] >> 32);
                        p += w;
                        if(fit.now[x] == old[x + s]) m += w;
                    }
                    fit.m[s + cols] = m;
                    M[s + cols] += m;
                    P[s + cols] += p;
                }
                fits.push_back(std::move(fit));
            }
            // 書き直されなかった行(空白でないセルのある行)も、候補のずれごとに合計へ足す
            std::vector<int> others;
            for(int y = 0; y < screen.Rows(); ++y) {
                if(newCount.count(y)) continue;
                for(int x = 0; x < cols; ++x)
                    if(inked(cellKey(screen.CellAt(x, y)))) { others.push_back(y); break; }
            }
            auto addOthers = [&](int s, long& m, long& p) {
                for(int y : others) {
                    const uint64_t* old = &prevCells_[(size_t)y * cols];
                    for(int x = std::max(0, -s); x < cols && x + s < cols; ++x) {
                        uint64_t k = cellKey(screen.CellAt(x, y));
                        if(!inked(k)) continue;
                        int w = (int)(k >> 32);
                        p += w;
                        if(k == old[x + s]) m += w;
                    }
                }
            };
            long othersStill = 0, othersStillP = 0;
            addOthers(0, othersStill, othersStillP);
            const long M0 = M[cols] + othersStill;
            int shift = 0, better = 0;
            long bestM = 0;
            bool ambiguous = false;
            for(int s = 1 - cols; s < cols; ++s) {
                if(s == 0 || M[s + cols] == 0) continue;
                int rowsBetter = 0;
                for(const RowFit& fit : fits) if(fit.m[s + cols] > fit.m[cols]) ++rowsBetter;
                if(rowsBetter < 3) continue;
                long Ms = M[s + cols], Ps = P[s + cols];
                addOthers(s, Ms, Ps);
                if(Ms * 2 < Ps || Ms <= M0) continue;
                bool hinted = arrowHintX_ != 0 && (s > 0) == (arrowHintX_ > 0);
                bool bestHinted = shift != 0 && arrowHintX_ != 0 && (shift > 0) == (arrowHintX_ > 0);
                // 一致の多いほう、同じなら直前の ← → の向きのほう。それでも並ぶ候補があれば推定しない
                if(shift != 0 && Ms == bestM && hinted == bestHinted) {
                    ambiguous = true;
                } else if(Ms > bestM || (Ms == bestM && hinted && !bestHinted)) {
                    shift = s;
                    bestM = Ms;
                    better = rowsBetter;
                    ambiguous = false;
                }
            }
            if(ambiguous) shift = 0;
            if(shift != 0) {
                const float px = shift * (float)cell_.width;
                std::unordered_set<GlyphId> writtenSet(written.begin(), written.end());
                std::unordered_map<int, std::vector<GlyphId>> oldByRow;
                for(auto& kv : glyphs_) {
                    const VisualGlyph& g = kv.second;
                    if(!g.seen && !g.Dying()) oldByRow[rowOf(g)].push_back(kv.first);
                }
                for(const RowFit& fit : fits) {
                    if(fit.m[shift + cols] <= fit.m[cols]) continue;
                    int y = fit.y;
                    const uint64_t* old = &prevCells_[(size_t)y * cols];
                    std::unordered_set<GlyphId> done;
                    for(int x = 0; x < cols; ++x) {
                        GlyphId id = screen.CellAt(x, y).id;
                        if(id == 0 || !done.insert(id).second) continue;
                        bool isWritten = writtenSet.count(id) != 0;
                        // 画面の外から入ってきた所(x + s が画面の外)の文字は、たまたま前と同じ文字でも滑り込ませる
                        bool entering = x + shift < 0 || x + shift >= cols;
                        bool explained = entering || old[x + shift] == fit.now[x];
                        if(!isWritten && !explained) continue;   // ずれで説明できない残った文字は、その場のまま
                        auto gt = glyphs_.find(id);
                        if(gt == glyphs_.end()) continue;
                        VisualGlyph& g = gt->second;
                        g.Anim(AnimKind::Move) = AnimState{};
                        if(StartAnim(g, AnimKind::Move, config, px, 0)) ++stats.moved;
                        if(isWritten) shiftedWritten.insert(id);
                    }
                    auto ot = oldByRow.find(y);
                    if(ot != oldByRow.end())
                        for(GlyphId o : ot->second) {
                            const VisualGlyph& og = glyphs_[o];
                            int to = (int)std::lround((og.x - px) / cell_.width);
                            bool inherited = to >= 0 && to < cols && screen.CellAt(to, y).ch == og.ch;
                            hLeaving[o] = inherited ? std::numeric_limits<float>::quiet_NaN() : px;
                        }
                }
                stats.hScroll = shift;
                stats.hScrollRows = better;
            }
        }
    }    prevCellCols_ = screen.Columns();
    prevCells_.resize((size_t)screen.Columns() * screen.Rows());
    for(int y = 0; y < screen.Rows(); ++y)
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& c = screen.CellAt(x, y);
            prevCells_[(size_t)y * screen.Columns() + x] = (uint64_t)c.ch | ((uint64_t)c.width << 32);
        }
    if(!shiftedWritten.empty()) {   // 古い中身は「新しく書かれた文字」から外す(出現の効果も、花火もつけない)
        std::vector<GlyphId> remaining;
        std::unordered_set<int> rowsLeft;
        for(GlyphId id : written) {
            if(shiftedWritten.count(id)) continue;
            remaining.push_back(id);
            rowsLeft.insert((int)std::lround(glyphs_[id].y / cell_.height));
        }
        written.swap(remaining);
        writtenRows = (int)rowsLeft.size();
    }

    // 書き直しによる「ずれ」を移動として扱う。
    // ConPTY は行の途中への挿入・削除を、セルをずらす命令ではなく、行の残りの書き直しで送ってくる。
    // するとずれた文字は新しいIDになり、元の文字は消える。そこで、同じ更新の中で同じ行から消えた
    // 同じ文字(同じ色)を、移ったものとみなし、元の文字の状態を引き継いで滑らせる。
    //   * 行の編集だけが対象: 新しく書かれた文字が rewriteMaxRows 行以下のときだけ行う
    //     (大量の出力で、同じ文字どうしが勝手に横へ飛び交わないように)
    //   * 1つの行では、挿入・削除と同じく「全部が同じだけずれた」ものだけを対応づける。
    //     いちばん多くの文字が当てはまるずれを選び、それに合う文字だけを移動にする
    if(config.rewriteAsMove && !written.empty() && writtenRows <= config.rewriteMaxRows) {
        auto rowOf = [this](const VisualGlyph& g) { return (int)(g.y / cell_.height); };
        auto same = [](const VisualGlyph& a, const VisualGlyph& b) {
            return a.ch == b.ch && a.fg == b.fg && a.cells == b.cells;
        };
        // この更新で消えた文字(行ごと)
        std::unordered_map<int, std::vector<GlyphId>> vanishedByRow;
        for(auto& kv : glyphs_) {
            const VisualGlyph& g = kv.second;
            if(g.seen || g.Dying()) continue;
            int row = rowAfterScroll(rowOf(g));
            if(row != kNoRow) vanishedByRow[row].push_back(kv.first);
        }
        if(!vanishedByRow.empty()) {
            // 書き直されずに残った文字の場所(行, 列)。同じ文字の並びのずれを、たどるのに使う
            std::unordered_set<GlyphId> writtenSet(written.begin(), written.end());
            auto cellKey = [](int row, int col) { return ((uint64_t)(uint32_t)row << 32) | (uint32_t)col; };
            std::unordered_map<uint64_t, GlyphId> kept;
            for(auto& kv : glyphs_) {
                const VisualGlyph& g = kv.second;
                if(!g.seen || g.Dying() || writtenSet.count(kv.first)) continue;
                kept[cellKey(rowOf(g), (int)std::lround(g.x / cell_.width))] = kv.first;
            }
            std::unordered_set<GlyphId> keptUsed;
            std::vector<GlyphId> remaining;
            writtenRows = 0;
            // written は行の順に並んでいるので、行ごとに区切って扱う
            for(size_t i = 0; i < written.size();) {
                int row = rowOf(glyphs_[written[i]]);
                size_t end = i;
                while(end < written.size() && rowOf(glyphs_[written[end]]) == row) ++end;

                std::vector<GlyphId> matched(end - i, 0);
                auto vit = vanishedByRow.find(row);
                if(vit != vanishedByRow.end()) {
                    std::vector<GlyphId>& olds = vit->second;
                    // ずれ(px)ごとの票数。いちばん多いずれを採る(同数なら小さいずれ)。
                    // ずれていない(同じセルに同じ文字。背景色だけ変えた書き直し)も 1 つの候補として数え、
                    // それが勝てば何も移さない(後の「色の付け直し」で、その場のまま引き継ぐ)。数えないと、
                    // 「r = 1; g = f; b = 0;」のように同じ文字がくり返す行で、たまたま合うずれが選ばれ、
                    // 背景色を変えただけなのに一部の文字が横へ滑る(emacs のリージョンの強調など)
                    std::unordered_map<int, int> votes;
                    for(size_t k = i; k < end; ++k) {
                        const VisualGlyph& g = glyphs_[written[k]];
                        for(GlyphId o : olds) {
                            const VisualGlyph& og = glyphs_[o];
                            if(same(og, g)) ++votes[(int)(og.x - g.x)];
                        }
                    }
                    int shift = 0, best = 0;
                    for(auto& v : votes) {
                        if(v.second > best || (v.second == best && std::abs(v.first) < std::abs(shift))) {
                            shift = v.first;
                            best = v.second;
                        }
                    }
                    if(best > 0 && shift != 0) {
                        for(size_t k = i; k < end; ++k) {
                            const VisualGlyph& g = glyphs_[written[k]];
                            for(GlyphId& o : olds) {
                                if(o == 0) continue;
                                const VisualGlyph& og = glyphs_[o];
                                if(same(og, g) && (int)(og.x - g.x) == shift) {
                                    matched[k - i] = o;
                                    o = 0;   // 使ったものは外す
                                    break;
                                }
                            }
                        }
                        // 同じ文字の並びの端: 「AAAAAB」の前に空白を入れると、A の並びの中のセルは同じ A のまま
                        // 書き直されず(ID も変わらず)、新しく書かれるのは並びの右端の A だけになる。その A の
                        // ずれた先には消えた A が無いので、そのままでは新しく打った文字として光ってしまう。
                        // そこで、ずれた先に残った同じ文字が続いていれば、それをたどり、並びの向こう端で
                        // 消えた同じ文字が見つかれば、並び全体がずれたとみなして、表示の状態を順に受け渡す
                        int step = (int)std::lround((float)shift / cell_.width);
                        for(size_t k = i; k < end && step != 0; ++k) {
                            if(matched[k - i] != 0) continue;
                            GlyphId nid = written[k];
                            const VisualGlyph& g = glyphs_[nid];
                            int col = (int)std::lround(g.x / cell_.width);
                            std::vector<GlyphId> chain{nid};      // 新しい文字と、ずれた先に残った同じ文字
                            int c = col + step;
                            for(;;) {
                                auto kt = kept.find(cellKey(row, c));
                                if(kt == kept.end() || keptUsed.count(kt->second) || !same(glyphs_[kt->second], g)) break;
                                chain.push_back(kt->second);
                                c += step;
                            }
                            if(chain.size() < 2) continue;
                            GlyphId* source = nullptr;            // 並びの向こう端で消えた同じ文字
                            for(GlyphId& o : olds) {
                                if(o == 0) continue;
                                const VisualGlyph& og = glyphs_[o];
                                if(same(og, g) && (int)std::lround(og.x / cell_.width) == c) { source = &o; break; }
                            }
                            if(!source) continue;
                            // chain[j] は chain[j+1] の状態を、最後のものは消えた文字の状態を受け取る(1つずつずれる)
                            std::vector<VisualGlyph> states;
                            for(size_t j = 1; j < chain.size(); ++j) states.push_back(glyphs_[chain[j]]);
                            states.push_back(glyphs_[*source]);
                            float py = (float)(row * cell_.height);
                            for(size_t j = 0; j < chain.size(); ++j) {
                                float px = glyphs_[chain[j]].x;
                                AssignState(chain[j], states[j], px, py);
                                if(j > 0) keptUsed.insert(chain[j]);
                            }
                            glyphs_[nid].seen = true;
                            glyphs_.erase(*source);
                            *source = 0;
                            matched[k - i] = nid;                 // 自分自身: 片づけ済みの印
                            ++stats.rewrittenMoves;
                        }
                    }
                }

                bool rowHasNew = false;
                for(size_t k = i; k < end; ++k) {
                    GlyphId id = written[k];
                    GlyphId match = matched[k - i];
                    if(match == 0) {
                        remaining.push_back(id);
                        rowHasNew = true;
                        continue;
                    }
                    if(match == id) continue;   // 同じ文字の並びとして、もう状態を受け渡した
                    // 元の文字の状態(出現の効果の続きなど)を引き継ぎ、今見えている位置から滑らせる
                    VisualGlyph old = glyphs_[match];
                    glyphs_.erase(match);
                    VisualGlyph& moved = glyphs_[id];
                    float px = moved.x, py = moved.y;
                    GlyphLook now = LookOf(old);
                    float fromX = old.x + now.offsetX - px;
                    float fromY = old.y + now.offsetY - py;
                    moved = old;
                    moved.x = px;
                    moved.y = py;
                    moved.seen = true;
                    moved.Anim(AnimKind::Move) = AnimState{};
                    StartAnim(moved, AnimKind::Move, config, fromX, fromY);
                    ++stats.rewrittenMoves;
                    ++stats.moved;
                }
                if(rowHasNew) ++writtenRows;
                i = end;
            }
            written.swap(remaining);
        }
    }

    // 色の付け直し: 新しく書かれた文字のうち、同じ更新で同じセルから同じ文字(同じ幅)が消えたもの。
    // 端末は色が違えば同じ文字でも新しい ID を振るので、emacs の font-lock のようなシンタックス
    // ハイライトは「新しく書かれた文字」に見える。これを出現の量の分類から外し、消えた文字の表示の状態を
    // 引き継ぐ(進行中の効果も続く)。
    //   * 前景色が変わった → 色の付け直し(虹色)。「in」まで打って「t」を打ち、「int」がキーワードの色に
    //     なったときは、i と n が色の付け直しで、t だけが新しい文字(キー入力)になる
    //   * 前景色は同じ(背景色だけ変わった: 現在行の強調、対応する括弧の強調、選択など) → 効果なし
    std::vector<GlyphId> recolored;
    if(!written.empty()) {
        auto cellKey = [](int row, int col) { return ((uint64_t)(uint32_t)row << 32) | (uint32_t)col; };
        std::unordered_map<uint64_t, GlyphId> vanishedAt;   // この更新で消えた文字(セルごと)
        for(auto& kv : glyphs_) {
            const VisualGlyph& g = kv.second;
            if(g.seen || g.Dying()) continue;
            int row = rowAfterScroll((int)std::lround(g.y / cell_.height));
            if(row == kNoRow) continue;
            vanishedAt[cellKey(row, (int)std::lround(g.x / cell_.width))] = kv.first;
        }
        if(!vanishedAt.empty()) {
            // 行ごとに、書かれた文字のうち同じセルの同じ文字が消えたものを数える。色の付け直し
            // (font-lock、表のカーソルの行)なら、その行で書かれた文字の大半が当てはまる。
            // 半分以下なら、画面を消して描き直した(emacs の C-l は端末では画面を消してから描き直す)
            // ときなどの偶然の一致なので、その行では色の付け直しとみなさない。みなすと、偶然同じ文字が
            // 同じセルに来た所だけが、元の文字を引き継いで止まり、まわりの新しい文字だけが出現する
            std::unordered_map<int, int> writtenInRow, matchedInRow;
            for(GlyphId id : written) {
                const VisualGlyph& g = glyphs_[id];
                int row = (int)std::lround(g.y / cell_.height);
                ++writtenInRow[row];
                auto vt = vanishedAt.find(cellKey(row, (int)std::lround(g.x / cell_.width)));
                if(vt == vanishedAt.end()) continue;
                const VisualGlyph& old = glyphs_[vt->second];
                if(old.ch == g.ch && old.cells == g.cells) ++matchedInRow[row];
            }
            std::vector<GlyphId> remaining;
            std::unordered_set<int> rowsLeft;
            for(GlyphId id : written) {
                const VisualGlyph& g = glyphs_[id];
                int row = (int)std::lround(g.y / cell_.height);
                auto vt = matchedInRow[row] * 2 > writtenInRow[row]
                    ? vanishedAt.find(cellKey(row, (int)std::lround(g.x / cell_.width))) : vanishedAt.end();
                if(vt != vanishedAt.end()) {
                    const VisualGlyph& old = glyphs_[vt->second];
                    if(old.ch == g.ch && old.cells == g.cells) {
                        VisualGlyph next = old;
                        next.fg = g.fg;
                        next.bold = g.bold;
                        next.italic = g.italic;
                        next.x = g.x;
                        next.y = g.y;
                        next.seen = true;
                        bool recolor = old.fg != g.fg;
                        glyphs_.erase(vt->second);
                        vanishedAt.erase(vt);
                        glyphs_[id] = next;
                        if(recolor) {
                            recolored.push_back(id);
                            ++stats.recolored;
                        } else {
                            ++stats.restyled;
                        }
                        continue;
                    }
                }
                remaining.push_back(id);
                rowsLeft.insert(row);
            }
            written.swap(remaining);
            writtenRows = (int)rowsLeft.size();
        }
    }

    // 色の付け直しのうち、虹色に光らせるのは「いま打ち終えたキーワードに色が付いた」ときだけ。
    // 色が変わることは、構文が一時的に崩れて戻るとき(閉じていない引用符など)や、表のカーソルの行を
    // 強調するとき(csvi など)にも起きる。それらは色だけ変えて、効果はつけない。次を全部満たすときだけ光らせる:
    //   * カーソルのすぐ左(または、その左に1文字はさんだ所。キーワードの後に空白や括弧を打ったとき)で
    //     終わる単語(英数字と _)の全部の文字が、この更新で色が付け直されたか新しく書かれた
    //   * その単語がキーワードの一覧(keywords.h)にある
    //   * この更新で色が付け直された文字が、その単語の外にはほとんど無い(kRecolorOutsideMax まで)
    // 「in」まで打って「t」を打ち、「int」がキーワードの色になったときは、i と n が虹色に光り、
    // t はキー入力として出現する
    std::vector<GlyphId> rainbow;
    std::unordered_set<GlyphId> keywordWritten;   // キーワードの文字のうち、いま打ったもの
    if(!recolored.empty() && screen.ViewOffset() == 0) {
        const int kRecolorOutsideMax = 2;
        int cy = screen.CursorY(), cx = screen.CursorX();
        std::unordered_set<GlyphId> recolorSet(recolored.begin(), recolored.end());
        std::unordered_set<GlyphId> writtenSet(written.begin(), written.end());
        auto wordChar = [&](int x) {
            if(x < 0 || x >= screen.Columns()) return false;
            const TerminalCell& c = screen.CellAt(x, cy);
            return c.id != 0 && c.width == 1 && c.ch < 128 && (std::isalnum((int)c.ch) || c.ch == U'_');
        };
        int e = cx - 1;
        if(!wordChar(e)) --e;
        if(wordChar(e)) {
            int s = e;
            while(wordChar(s - 1)) --s;
            std::string word;
            bool allChanged = true;
            int inWord = 0;
            for(int x = s; x <= e; ++x) {
                const TerminalCell& c = screen.CellAt(x, cy);
                word += (char)c.ch;
                if(recolorSet.count(c.id)) ++inWord;
                else if(!writtenSet.count(c.id)) allChanged = false;
            }
            int outside = (int)recolored.size() - inWord;
            if(allChanged && inWord > 0 && outside <= kRecolorOutsideMax && IsKeyword(word)) {
                for(int x = s; x <= e; ++x) {
                    GlyphId id = screen.CellAt(x, cy).id;
                    if(recolorSet.count(id)) rainbow.push_back(id);
                    else keywordWritten.insert(id);
                }
            }
        }
    }
    // 利用者が足したキーワード(config.extraKeywords)は、シェルのように色を付けない所でも光らせたいので、色の付け直しを
    // 待たない。カーソルのすぐ左(または、その左に1文字はさんだ所。補完が後ろに空白を足したとき)で終わり、最後の文字が
    // この更新で書かれたときに光らせる。続けて空白を打っても、最後の文字は前からあるので、もう一度は光らない。
    // 前の文字が英数字や _ なら、もっと長い単語の途中なので光らせない。複数行の出力でも光らせない
    if(!config.extraKeywords.empty() && !written.empty() && writtenRows <= 1 && screen.ViewOffset() == 0) {
        const int cy = screen.CursorY(), cx = screen.CursorX();
        auto cellChar = [&](int x) -> char32_t {
            if(x < 0 || x >= screen.Columns()) return 0;
            const TerminalCell& c = screen.CellAt(x, cy);
            return c.id != 0 && c.width == 1 && c.ch < 128 ? c.ch : 0;
        };
        auto isWord = [](char32_t c) { return c != 0 && (std::isalnum((int)c) || c == U'_'); };
        std::unordered_set<GlyphId> writtenSet(written.begin(), written.end());
        int bestStart = -1, bestEnd = -1;   // 当てはまるものが2つ以上あれば、長いほう
        for(const std::string& word : config.extraKeywords) {
            const int n = (int)word.size();
            for(int e = cx - 1; e >= cx - 2; --e) {
                const int s = e - n + 1;
                if(n == 0 || s < 0 || !cellChar(e) || !writtenSet.count(screen.CellAt(e, cy).id)) continue;
                if(e == cx - 2 && isWord(cellChar(cx - 1))) continue;
                if(isWord((unsigned char)word[0]) && isWord(cellChar(s - 1))) continue;
                bool same = true;
                for(int k = 0; k < n && same; ++k) same = cellChar(s + k) == (char32_t)(unsigned char)word[k];
                if(same && n > bestEnd - bestStart + (bestStart < 0 ? 0 : 1)) { bestStart = s; bestEnd = e; }
            }
        }
        if(bestStart >= 0) {
            std::unordered_set<GlyphId> already(rainbow.begin(), rainbow.end());
            for(int x = bestStart; x <= bestEnd; ++x) {
                GlyphId id = screen.CellAt(x, cy).id;
                if(writtenSet.count(id)) keywordWritten.insert(id);
                else if(!already.count(id) && glyphs_.count(id)) rainbow.push_back(id);
            }
        }
    }
    stats.keywords = (int)rainbow.size();

    // 行の左から右へ波のように時間差で始める(1行の数文字の出現と、色の付け直し)。
    //   * 波が行を流れ切る時間は、文字数 n の平方根に比例する: T = 12√n tick
    //     (4文字で約0.1秒、25文字で0.25秒、100文字で0.5秒)。長い行でも間延びしない
    //   * 左から k 番目(0 から)の文字は t = -(start + T·k/n) から始まる(全角も1文字と数える)
    //   * fire を渡すと、花火を出す文字を選ぶ: 左端の文字と、そこからおよそ 12tick(1/20秒)おきの文字と、
    //     右端の文字。2発目を出す時刻は 1〜12tick のランダムにして、同じ文字列を続けて出しても
    //     花火が毎回同じ所から出ないようにする
    std::unordered_map<GlyphId, float> delays;
    auto sweepRows = [&](const std::vector<GlyphId>& ids, float start, std::unordered_set<GlyphId>* fire) {
        std::vector<std::pair<std::pair<int, float>, GlyphId>> order;   // ((行, x), id)
        for(GlyphId id : ids) {
            const VisualGlyph& g = glyphs_[id];
            order.push_back({{(int)std::lround(g.y / cell_.height), g.x}, id});
        }
        std::sort(order.begin(), order.end());
        const float kSweepPerSqrt = 12.0f;      // T = 12√n
        const float kFireInterval = std::max(0.1f, config.tune.sparkInterval);   // 花火の間隔(既定 1/20秒 = 60fpsの3フレーム)
        for(size_t begin = 0; begin < order.size();) {
            size_t end = begin;
            while(end < order.size() && order[end].first.first == order[begin].first.first) ++end;
            int n = (int)(end - begin);
            float sweep = kSweepPerSqrt * std::sqrt((float)n);
            float nextFire = fire ? 1.0f + (float)(int)(Random() * 12.0f) : 0.0f;   // 2発目: 1〜12tick
            for(int k = 0; k < n; ++k) {
                GlyphId id = order[begin + k].second;
                float along = sweep * k / n;           // 波の中での時刻
                delays[id] = start + along;
                if(!fire) continue;
                if(k == 0 || k == n - 1) {
                    fire->insert(id);                  // 左端と右端
                } else if(along >= nextFire) {
                    fire->insert(id);                  // 次の発火の時刻を過ぎて最初に始まる文字
                    while(nextFire <= along) nextFire += kFireInterval;
                }
            }
            begin = end;
        }
    };
    // キーワードの色の付け直し: 波のように始める。花火は出さない(キー入力の花火と重なるため)
    sweepRows(rainbow, 0.0f, nullptr);
    for(GlyphId id : rainbow) {
        VisualGlyph& g = glyphs_[id];
        g.Anim(AnimKind::Recolor) = AnimState{};
        StartAnim(g, AnimKind::Recolor, config, 0, 0, delays[id]);
        g.born = AnimKind::Recolor;
        g.bornTick = tickCount_;
    }

    // 新しく書かれた文字の量で、出現の種別を決める(1文字 / 1行の数文字 / 2行以上)。
    // 行が続いているか(いちばん上からいちばん下までの行が全部ある)も見る
    bool rowsContiguous = true;
    int top = INT_MAX, bottom = INT_MIN;   // 書かれた、いちばん上の行と、いちばん下の行
    if(writtenRows >= 2) {
        std::unordered_set<int> rows;
        for(GlyphId id : written) {
            int r = (int)std::lround(glyphs_[id].y / cell_.height);
            rows.insert(r);
            top = std::min(top, r);
            bottom = std::max(bottom, r);
        }
        rowsContiguous = (int)rows.size() == bottom - top + 1;
    }
    AnimKind appear = ClassifyAppear((int)written.size(), writtenRows, rowsContiguous);
    // 1行の数文字の出現(Burst)は、ひと呼吸おいてから、左の文字から順に遅らせて始める(sweepRows)。
    // 花火は全部の文字からではなく、選んだ文字(burstFire)からだけ出す
    std::unordered_set<GlyphId> burstFire;
    if(appear == AnimKind::Burst) sweepRows(written, config.burst.startDelayTicks, &burstFire);
    // 2行以上の出現でも、いちばん下の行がカーソルの行(次のプロンプト)なら、その行だけは Burst にする。
    // プロンプトが出力と同じ更新で届くか、後から1行だけで届くかは ConPTY の都合で変わるので、どちらでも同じに見せる。
    // 代替画面(emacs、less など)のカーソルの行は、プロンプトではないので分けない
    std::unordered_set<GlyphId> promptGlyphs;
    if(appear == AnimKind::Bulk) {
        if(!screen.AlternateScreen() && screen.ViewOffset() == 0 && screen.CursorX() > 0 && screen.CursorY() == bottom) {
            std::vector<GlyphId> prompt;
            for(GlyphId id : written)
                if((int)std::lround(glyphs_[id].y / cell_.height) == bottom) prompt.push_back(id);
            sweepRows(prompt, config.burst.startDelayTicks, &burstFire);
            promptGlyphs.insert(prompt.begin(), prompt.end());
        }
        // 出力の1行目だけが先に届いて Burst になり、すぐ後に続きの行が届いたとき: 1行目の効果がまだ始まって
        // いなければ(ひと呼吸おいている間なら)、続きと同じ Bulk に変え、花火も取り消す
        struct Waiting { std::vector<GlyphId> ids; bool started = false; };
        std::unordered_map<int, Waiting> waiting;
        for(auto& kv : glyphs_) {
            VisualGlyph& g = kv.second;
            if(!g.seen || g.Dying() || g.born != AnimKind::Burst || !g.Anim(AnimKind::Burst).active) continue;
            Waiting& w = waiting[(int)std::lround(g.y / cell_.height)];
            if(g.Anim(AnimKind::Burst).t < 0.0f) w.ids.push_back(kv.first); else w.started = true;
        }
        for(int row = top - 1; row >= 0; --row) {
            auto w = waiting.find(row);
            if(w == waiting.end() || w->second.started) break;
            for(GlyphId id : w->second.ids) {
                VisualGlyph& g = glyphs_[id];
                g.Anim(AnimKind::Burst) = AnimState{};
                g.fireAtStart = false;
                StartAnim(g, AnimKind::Bulk, config);
                g.born = AnimKind::Bulk;
                g.bornTick = tickCount_;
                if(g.lit) g.lightT = 0.0f;
                ++stats.joinedBulk;
            }
        }
    }
    for(GlyphId id : written) {
        VisualGlyph& g = glyphs_[id];
        const AnimKind kind = promptGlyphs.count(id) ? AnimKind::Burst : appear;
        auto d = delays.find(id);
        StartAnim(g, kind, config, 0, 0, d == delays.end() ? 0.0f : d->second);
        g.Anim(kind).keyword = keywordWritten.count(id) != 0;
        g.born = kind;
        g.bornTick = tickCount_;
        // 光る絵文字は、出現の効果が始まるのと同時に光り始める(時間差で始まる文字は、その分遅らせる)
        if(EmojiLightOf(g.ch)) {
            g.lit = true;
            g.lightT = d == delays.end() ? 0.0f : -d->second;
        }
        // スクロールで空いた所に書かれた文字は、範囲の外(押し出された側の反対)から滑り込ませる。
        // 範囲で切り抜いて描くので、範囲の縁から現れるように見える
        int row = (int)std::lround(g.y / cell_.height);
        for(const ScrollRegion& r : scrollRegions) {
            if(r.delta == 0 || row < r.top || row > r.bottom) continue;
            // 空いた所に書かれた文字は、範囲の外から。空いた所の外でも、同じ更新の中でスクロールより前に
            // 書かれ、スクロールで押し上げられた文字(画面がいっぱいのときの ls の出力の1行目など。
            // 最下行に書かれ、続く改行で上へ送られる)は、書かれた行から滑らせる。そうしないと、
            // その行だけが滑らずにその場で現れ、まわりの行だけが流れていく
            float from = 0;
            if(inEnteringBand(r, row)) {
                from = -r.delta * (float)cell_.height;
            } else {
                int before = row;
                for(size_t i = scrollBuffer_.size(); i-- > 0;) {
                    const ScrollEvent& e = scrollBuffer_[i];
                    if(id >= e.nextId) break;   // ここから前のスクロールは、この文字が書かれる前
                    if(before >= e.top && before <= e.bottom) before -= e.delta;
                }
                from = (float)(before - row) * cell_.height;
            }
            if(from != 0 && StartAnim(g, AnimKind::Move, config, 0, from)) {
                g.clipped = true;
                g.clipTop = (float)(r.top * cell_.height);
                g.clipBottom = (float)((r.bottom + 1) * cell_.height);
                ++stats.scrolledIn;
            }
            break;
        }
    }
    // また見えた文字も、スクロールで空いた所なら外から滑り込ませる(スクロールバッファをさかのぼるとき、
    // 戻ってくる行)。推定したスクロールの範囲の文字は、shiftInferredRows がもう滑らせている
    for(GlyphId id : revealed) {
        VisualGlyph& g = glyphs_[id];
        int row = (int)std::lround(g.y / cell_.height);
        for(const ScrollRegion& r : scrollRegions) {
            if(r.inferred || r.delta == 0 || !inEnteringBand(r, row)) continue;
            if(StartAnim(g, AnimKind::Move, config, 0, -r.delta * (float)cell_.height)) {
                g.clipped = true;
                g.clipTop = (float)(r.top * cell_.height);
                g.clipBottom = (float)((r.bottom + 1) * cell_.height);
                ++stats.scrolledIn;
            }
            break;
        }
    }
    stats.written = (int)written.size();
    stats.writtenRows = writtenRows;
    if(!written.empty()) stats.appear = appear;
    else if(!rainbow.empty()) stats.appear = AnimKind::Recolor;

    // 同じ文字の並びの中での挿入・削除を、カーソルの位置で起きたように見せる
    if(config.runEditAtCursor && screen.ViewOffset() == 0) {   // さかのぼって見ている間は、カーソルの行がずれている
        ShiftRunInsert(screen, written);
        ShiftRunDelete(screen);
    }

    // 出現の花火。並びの中の挿入で表示の状態が入れ替わった後に見るので、挿入した位置から出る
    //   * 1文字の出現(キー入力): その文字の中心から
    //   * 1行の数文字の出現: 3フレームおきの文字と右端の文字から。時間差で始まる文字は、すぐには出さず、
    //     その文字の効果が始まる(t が 0 になる)ときに出す。行の左から順に発火していく
    //   * 2行以上の出現: カーソルのある行を除いて、いちばん下の行の、左端と右端の文字から。
    //     出力は上から順に届き、最後に書かれるのは下の行で、目もカーソルのある下のほうを見ている。
    //     カーソルの行は、たいてい次のプロンプト(コマンドの出力と同じ更新で届くことが多い)なので外す
    //     (主画面のプロンプトの行は、上で Burst にしてあり、ここには来ない)。
    //     カーソルの行にしか書かれていなければ、その行から
    //   * カラーの絵文字: 1行の数文字の出現では、全部の絵文字から(間引くと、光る絵文字なのに火花が
    //     出ないものが混ざり、絵文字の色の火花だと気づきにくい)。2行以上の出現では、下の行から順に
    //     (同じ行は左から)kBulkEmojiFires 個まで(絵文字だらけの出力が流れても、花火だらけにならないように)
    const size_t kBulkEmojiFires = 6;
    std::vector<VisualGlyph*> bulkEmoji;
    VisualGlyph* left = nullptr;
    VisualGlyph* right = nullptr;
    auto rowOf = [this](const VisualGlyph& g) { return (int)std::lround(g.y / cell_.height); };
    // 2行以上の出現で花火を出す行の順位: カーソルの行でない行が先、その中では下の行ほど先
    // (さかのぼって見ている間は、カーソルの行は見ている分だけ下にずれる。画面の外なら、どの行とも合わない)
    int promptRow = screen.CursorY() + screen.ViewOffset();
    auto fireRank = [&](const VisualGlyph& g) { int r = rowOf(g); return (r != promptRow ? 100000 : 0) + r; };
    auto fire = [&](VisualGlyph& g) {
        const AnimState& s = g.Anim(g.born);
        if(s.active && s.t < 0.0f) g.fireAtStart = true;   // 効果が始まるときに出す
        else g.bornBurst = SpawnFirework(g.ch, g.cells, g.x, g.y);
    };
    for(auto& kv : glyphs_) {
        VisualGlyph& g = kv.second;
        if(g.bornTick != tickCount_) continue;
        if(g.born == AnimKind::Typed) {
            fire(g);
        } else if(g.born == AnimKind::Burst) {
            // 1行の数文字の出現は、選んだ文字(3フレームおき+右端)から。左から時間差で始まるので、
            // 花火も左から順に発火し、前の花火が消える前に次が出て並行に広がる
            if(burstFire.count(kv.first) || (g.cells == 2 && IsColorEmoji(g.ch))) fire(g);
        } else if(g.born == AnimKind::Bulk) {
            if(g.cells == 2 && IsColorEmoji(g.ch)) bulkEmoji.push_back(&g);
            if(!left || fireRank(g) > fireRank(*left)) {   // もっと順位の高い行: その行で数え直す
                left = right = &g;
            } else if(rowOf(g) == rowOf(*left)) {
                if(g.x < left->x) left = &g;
                if(g.x > right->x) right = &g;
            }
        }
    }
    if(left) fire(*left);
    if(right && right != left) fire(*right);
    std::sort(bulkEmoji.begin(), bulkEmoji.end(), [&](const VisualGlyph* a, const VisualGlyph* b) {
        // 両端の花火と同じ順位(カーソルの行は後回し、下の行から)。同じ行は左から
        return rowOf(*a) != rowOf(*b) ? fireRank(*a) > fireRank(*b) : a->x < b->x;
    });
    for(size_t i = 0; i < bulkEmoji.size() && i < kBulkEmojiFires; ++i)
        if(bulkEmoji[i] != left && bulkEmoji[i] != right) fire(*bulkEmoji[i]);

    // 合字の形を決め直す(文字の状態の入れ替えが済んだ後に見る)
    UpdateForms(screen, appear != AnimKind::Bulk);
    // 縦棒の居る合字が切れた(「-----」の途中に空白を打ったなど)ら、離れる動きと光が済むまでは縦棒のままにする。
    // すぐブロックに戻すと、離れていく文字の上に重なって、分かれる様子が見えにくい
    if(barHold_ > 0.0f) barHold_ -= dt;
    if(barWanted_ && stats.ligatureSplits > 0) {
        const LigatureConfig::Split& sp = config.ligature.split;
        barHold_ = std::max(sp.separate > 0.0f ? sp.settleTicks : 0.0f, sp.glowTicks);
    }

    // 待っていた合字の火花のうち、時刻が来たものを出す(文字が合体した瞬間)
    for(size_t i = 0; i < pendingSparks_.size();) {
        const PendingSpark& ps = pendingSparks_[i];
        if(clock_ + 1e-3f >= ps.at) {
            SparkLigature(ps.x, ps.y, ps.count, ps.color, ps.rainbow);
            pendingSparks_.erase(pendingSparks_.begin() + (std::ptrdiff_t)i);
        } else {
            ++i;
        }
    }

    // パーティクルの時間を進め、寿命が尽きたものを捨てる
    bool animating = false;
    if(!pendingSparks_.empty()) animating = true;
    for(size_t i = 0; i < particles_.size();) {
        particles_[i].t += dt;
        if(particles_[i].t >= particles_[i].life) {
            particles_[i] = particles_.back();
            particles_.pop_back();
        } else {
            ++i;
        }
    }
    if(!particles_.empty()) animating = true;

    // この更新で消え始めた文字のうち、読む順でいちばん後ろのもの(消去の花火を出す)
    bool lastFound = false;
    VisualGlyph last;
    // 画面の持ち上げと、本物のスクロールの引き換え(SetLift): 持ち上げを c 行減らすと、見えている位置は c 行下がる。
    // スクロールのスライドの始まりを c 行ぶん上へ寄せれば、差し引きで何も動いて見えない
    float liftPx = 0;
    if(liftHold_ > 0.0f && liftGoal_ > 0.0f && screen.ViewOffset() == 0) {
        for(const ScrollRegion& r : scrollRegions) {
            if(r.delta >= 0 || r.top != 0 || r.bottom < screen.Rows() - 1) continue;   // 画面全体が上へ動いたときだけ
            const int c = std::min(-r.delta, (int)liftGoal_);
            liftGoal_ -= c;
            lift_ -= c;
            stats.liftTraded += c;
            liftPx += c * (float)cell_.height;
        }
    }
    if(liftPx > 0.0f) {
        for(auto& entry : glyphs_) {
            VisualGlyph& g = entry.second;
            AnimState& move = g.Anim(AnimKind::Move);
            if(g.Dying()) g.y -= liftPx;                                   // 消えていく途中の文字は、その場に見えたまま
            else if(move.active && move.t <= 0.0f) move.fromY -= liftPx;   // この更新で始まったスライド
        }
        for(Particle& p : particles_) p.y0 -= liftPx;
        cursorY_ -= liftPx;
    }

    for(auto it = glyphs_.begin(); it != glyphs_.end();) {
        VisualGlyph& g = it->second;
        auto hLeave = g.seen || g.Dying() ? hLeaving.end() : hLeaving.find(it->first);
        if(hLeave != hLeaving.end() && std::isnan(hLeave->second)) {
            it = glyphs_.erase(it);   // 行き先の同じ文字が引き継いだ
            continue;
        }
        if(hLeave != hLeaving.end()) {
            // 横スクロールで流れ去る文字: ずれの向きへ滑りながら消える(消去の花火は出さない)。
            // 滑り込む文字と同じ Tick から動かすため、このあとの時間を進める処理へそのまま進む
            GlyphLook now = LookOf(g);
            float shownX = g.x + now.offsetX, shownY = g.y + now.offsetY;
            for(AnimState& s : g.anims) s = AnimState{};
            g.x = shownX - hLeave->second;
            g.y = shownY;
            if(!StartAnim(g, AnimKind::Vanish, config)) {
                it = glyphs_.erase(it);
                continue;
            }
            StartAnim(g, AnimKind::Move, config, hLeave->second, 0);
            ++stats.vanished;
        } else if(!g.seen && !g.Dying()) {
            // スクロールで押し出された行の文字は、フェードせず、範囲の外へ流れ去らせる
            // (今見えている位置から、ずれた行数ぶん動かし、範囲で切り抜く。動き終えたら捨てる)
            int row = (int)std::lround(g.y / cell_.height);
            const ScrollRegion* leaving = nullptr;
            for(const ScrollRegion& r : scrollRegions)
                if(r.delta != 0 && inLeavingBand(r, row)) { leaving = &r; break; }
            GlyphLook now = LookOf(g);
            float shownX = g.x + now.offsetX, shownY = g.y + now.offsetY;
            for(AnimState& s : g.anims) s = AnimState{};
            if(leaving) {
                g.x = shownX;
                g.y += leaving->delta * (float)cell_.height;   // 範囲の外の行へ
                const bool slides = StartAnim(g, AnimKind::Move, config, 0, shownY - liftPx - g.y);
                if(!slides && liftPx > 0.0f) {   // 持ち上げている間に、もう画面の外へ出ていた
                    it = glyphs_.erase(it);
                    continue;
                }
                if(slides) {
                    g.exiting = true;
                    g.clipped = true;
                    g.clipTop = (float)(leaving->top * cell_.height);
                    g.clipBottom = (float)((leaving->bottom + 1) * cell_.height);
                    ++stats.scrolledOut;
                    ++it;
                    animating = true;
                    continue;
                }
                g.y = shownY;   // 滑らせられない設定なら、ふつうに消す
            } else {
                // 推定したスクロールの範囲の中で、押し出されなかった古い文字: その中身は、滑ってきた
                // 新しい行の文字が引き継いでいるので、消去の効果なしで捨てる
                bool replaced = false;
                for(const ScrollRegion& r : scrollRegions)
                    if(r.inferred && row >= r.top && row <= r.bottom) { replaced = true; break; }
                if(replaced) {
                    it = glyphs_.erase(it);
                    continue;
                }
            }
            // 格子から消えた: 今見えている位置で止め、ほかの効果をやめて消去へ
            g.x = shownX;
            g.y = shownY - liftPx;
            ++stats.vanished;
            if(!lastFound || ReadsAfter(g, last, cell_.height)) {
                last = g;
                lastFound = true;
            }
            if(!StartAnim(g, AnimKind::Vanish, config)) {
                it = glyphs_.erase(it);
                continue;
            }
        }
        // 光る絵文字の光りの時間を進める。落ち着いたら止める(steady のまま、描き直しも要らない)
        if(g.lit && g.lightT < kEmojiLightTicks && !g.Dying()) {
            g.lightT = std::min(kEmojiLightTicks, g.lightT + dt);
            animating = true;
        }
        // 時間を進め、終わった種別を外す。消去が終わったグリフは捨てる
        bool erase = false;
        for(int k = 0; k < kAnimKindCount; ++k) {
            AnimState& s = g.anims[k];
            if(!s.active) continue;
            float before = s.t;
            s.t += dt;
            // 時間差で始まる出現の効果が、いま始まった(t が 0 をまたいだ): 予約していた花火を出す
            if(g.fireAtStart && (AnimKind)k == g.born && before < 0.0f && s.t >= 0.0f) {
                g.fireAtStart = false;
                SpawnFirework(g.ch, g.cells, g.x, g.y);
            }
            if(!StillRunning((AnimKind)k, s, config)) {
                s = AnimState{};
                if((AnimKind)k == AnimKind::Vanish) erase = true;
                if((AnimKind)k == AnimKind::Move) {
                    if(g.exiting) erase = true;   // 範囲の外へ流れ去り終えた
                    g.clipped = false;            // 滑り込み終えたら、切り抜きはもう要らない
                }
            } else {
                animating = true;
            }
        }
        if(g.exiting && !g.Anim(AnimKind::Move).active) erase = true;
        // 流れ去る文字が、向かっている側の範囲の外へ出切った: もう戻ってこないので、動き終わるのを待たずに捨てる
        // (大量の出力では、毎フレーム画面まるごとの行が押し出されるので、残すと更新が重くなる)。
        // 滑り込む途中で押し出された文字は、反対側の外から範囲を横切っていくので、向かう側だけを見る
        if(g.exiting && !erase && g.clipped) {
            const float h = (float)cell_.height, y = g.y + LookOf(g).offsetY;
            const bool up = g.y < y;   // 行き先(g.y)が上
            if(up ? y + h * 1.25f <= g.clipTop : y - h * 0.25f >= g.clipBottom) erase = true;
        }
        if(erase) {
            it = glyphs_.erase(it);
            continue;
        }
        ++it;
    }

    // 画面の持ち上げを、向かっている行数へ近づける(IME の押しのけと同じ、実時間で時定数 45ms)
    if(liftHold_ > 0.0f) liftHold_ -= realDt;
    liftGoal_ = liftHold_ > 0.0f ? std::max(liftGoal_, (float)liftWant_) : (float)liftWant_;
    if(lift_ != liftGoal_) {
        lift_ += (liftGoal_ - lift_) * (1.0f - std::exp(-realDt / (0.045f * kTicksPerSecond)));
        if(!config.slideEnabled || std::fabs(liftGoal_ - lift_) < 0.01f) lift_ = liftGoal_;
    }
    if(lift_ != liftGoal_ || liftGoal_ != (float)liftWant_) animating = true;

    // 消去の花火: 消えた文字の最後の1つからだけ出す。同時に出ているのは1つだけで、
    // 次の消去の花火が出たら、前の花火の火花は終わりにする(順番に消していくとき)
    if(lastFound) {
        if(vanishBurst_ != 0) {
            for(size_t i = 0; i < particles_.size();) {
                if(particles_[i].burst == vanishBurst_) {
                    particles_[i] = particles_.back();
                    particles_.pop_back();
                } else {
                    ++i;
                }
            }
        }
        vanishBurst_ = SpawnFirework(last.ch, last.cells, last.x, last.y);
        if(vanishBurst_ != 0) ++stats.vanishFireworks;
        animating = true;
    }

    // カーソル: 表示中の位置だけを見て、同じ位置に落ち着いたら目標にする。
    // スクロールバッファをさかのぼって見ている間は、カーソルの行は下にずれて見え、窓の外なら見せない
    int cursorRow = screen.CursorY() + screen.ViewOffset();
    bool cursorShown = screen.CursorVisible() && cursorRow < screen.Rows();
    if(cursorShown) {
        hidden_ = 0;
        // 前のフレームから一度でも動いていたら、同じ位置に戻っていても待ち直す。フレームの間隔が長いと
        // (4K で重いときなど)、emacs がモードラインを書きに寄ったカーソルを、たまたま2回続けて見てしまう
        if(screen.CursorX() != candCol_ || cursorRow != candRow_ || screen.CursorMoves() != candMoves_) {
            candCol_ = screen.CursorX();
            candRow_ = cursorRow;
            candMoves_ = screen.CursorMoves();
            candAge_ = 0;
        } else {
            candAge_ += dt;
        }
        // 合字の途中への、または途中からの、すぐ隣への移動は、落ち着くのを待たない。待つと、影の縦棒が先に次の境目へ
        // 跳び、本物が後から追いかけて、動きが途切れて見える(「-----」の中を矢印キーで動くとき)。
        // 待つのは、更新の途中の一瞬の移動(モードラインなど、離れた所へ動く)を無視するためなので、隣なら困らない
        const bool nearby = candRow_ == targetRow_ && std::abs(candCol_ - targetCol_) <= 2 &&
            (barHold_ > 0.0f || InsideLigature(screen, candCol_, candRow_) ||
             InsideLigature(screen, targetCol_, targetRow_));
        if((candCol_ != targetCol_ || candRow_ != targetRow_) &&
           (nearby || candAge_ >= config.cursorSettleTicks)) {
            // 目標が動いたら(距離にかかわらず)、滑っていく間、軌跡に火花を撒く。
            // 撒く数は通った長さに比例するので、1セルの移動なら数粒だけ
            cursorTrail_ = true;
            if(!nearby) barHold_ = 0.0f;   // 離れた所へ移ったら、切れた合字とはもう関係ない
            targetCol_ = candCol_;
            targetRow_ = candRow_;
            blinkT_ = 0;   // 動いたら明滅をやり直す
        }
        if(candCol_ != targetCol_ || candRow_ != targetRow_) animating = true;  // 待機中も時間を進める
    } else {
        hidden_ += dt;   // 非表示の間は目標を動かさない
        if(hidden_ < config.cursorHideGraceTicks) animating = true;
    }
    cursorDrawn_ = cursorShown || hidden_ < config.cursorHideGraceTicks;

    // カーソルの幅: 全角の文字の上では2セル(全角の後続セルに居るときも、その全角を覆う)
    cursorCells_ = 1;
    if(targetRow_ >= 0 && targetRow_ < screen.Rows() && targetCol_ >= 0 && targetCol_ < screen.Columns()) {
        const TerminalCell& under = screen.CellAt(targetCol_, targetRow_);
        if(under.width == 2 && targetCol_ + 1 < screen.Columns()) cursorCells_ = 2;
    }
    const float barGoal = barHold_ > 0.0f || InsideLigature(screen, targetCol_, targetRow_) ? 1.0f : 0.0f;
    // 明滅(大きな矩形と少し小さな矩形の交互)は実時間で進める。決まった回数で止まる
    if(cursorDrawn_ && CursorBlinking()) {
        blinkT_ += realDt;
        animating = true;
    }

    // カーソルも滑らかに追従(dt に依存しない指数減衰: 4tickあたり config.follow)
    float cx = (float)(targetCol_ * cell_.width);
    float cy = (float)(targetRow_ * cell_.height);
    // 縦棒の間と、ブロックとの間で形が変わる間は、少しゆっくり動かす。変わっていく様子が見え、
    // キーを押しっぱなしにしたときも、1セルごとに止まらず、つながって動いて見える
    const float followRate = config.follow * (cursorBar_ > 0.0f || barGoal > 0.0f ? 0.65f : 1.0f);
    float cursorFollow = (config.cursorSmooth && config.slideEnabled)
        ? 1.0f - std::pow(1.0f - followRate, dt / kTicksPerFrame60)
        : 1.0f;
    float prevX = cursorX_, prevY = cursorY_;
    cursorX_ += (cx - cursorX_) * cursorFollow;
    cursorY_ += (cy - cursorY_) * cursorFollow;
    if(std::fabs(cx - cursorX_) < 0.3f) cursorX_ = cx;
    if(std::fabs(cy - cursorY_) < 0.3f) cursorY_ = cy;
    if(cursorX_ != cx || cursorY_ != cy) animating = true;
    // ブロックと縦棒の間も、なめらかに変える。縦棒になるときは位置と同じ速さ、ブロックに戻るときはもっとゆっくり
    const float barFollow = cursorFollow >= 1.0f ? 1.0f
        : 1.0f - std::pow(1.0f - config.follow * (barGoal > 0.0f ? 0.65f : 0.4f), dt / kTicksPerFrame60);
    cursorBar_ += (barGoal - cursorBar_) * barFollow;
    if(std::fabs(barGoal - cursorBar_) < 0.03f) cursorBar_ = barGoal;
    if(cursorBar_ != barGoal || barHold_ > 0.0f) animating = true;
    // 縦棒になり始めたら、伸び縮みを始める(同じ合字の中で境目を移るだけなら、伸ばさない)
    if(barGoal > 0.0f && !barWanted_ && config.cursorSmooth && config.slideEnabled) stretchT_ = 0.0f;
    barWanted_ = barGoal > 0.0f;
    if(stretchT_ < kStretchEndTicks) {
        stretchT_ += dt;
        animating = true;
    }

    // 大きく動いている間は、この更新で通った区間に火花を撒く(彗星の尾)。着いたら終わり
    if(cursorTrail_) {
        if(cursorDrawn_) SpawnCursorTrail(prevX, prevY, cursorX_, cursorY_);
        if(cursorX_ == cx && cursorY_ == cy) cursorTrail_ = false;
        if(!particles_.empty()) animating = true;
    }

    // ベル: 鳴った数が増えていたら、はじめから光らせる(続けて鳴ったら、そのたびに光り直す)。
    // 玉の位置は、鳴ったときに見えているカーソルから、画面の中央へ 3割寄った所
    // (レンズフレアのゴーストは中心を挟んだ反対側に並ぶので、端に寄りすぎると画面の外へ出てしまう)
    if(screen.Bells() != seenBells_) {
        stats.bells = (int)(screen.Bells() - seenBells_);
        seenBells_ = screen.Bells();
        bellActive_ = true;
        bellT_ = 0;
        const float kTowardCenter = 0.3f;
        float curX = CursorDrawLeft() + CursorDrawWidth() * 0.5f;   // カーソルの真ん中
        float curY = cursorY_ + cell_.height * 0.5f;
        float w = screen.Columns() * (float)cell_.width, h = screen.Rows() * (float)cell_.height;
        float midX = w * 0.5f, midY = h * 0.5f;
        bellCursorX_ = curX;
        bellCursorY_ = curY;
        bellX_ = curX + (midX - curX) * kTowardCenter;
        bellY_ = curY + (midY - curY) * kTowardCenter;

        // 光漏れ: 毎回ちがう隅から、暖色の大きな光を2つにじませる。
        //   1つ目: 選んだ隅の少し外に中心を置いた、大きな楕円。隅に沿って流れる
        //   2つ目: その隅の隣の辺の、どこか外側に置いた、小さめの楕円。1つ目と逆へ流れる
        const float kLeakSpread = 1.5f;   // 光漏れの広がり(楕円の半径に掛ける)
        static const Color warm[] = {Rgb(255, 120, 40), Rgb(255, 70, 110), Rgb(255, 180, 70), Rgb(255, 80, 50),
                                        Rgb(230, 90, 200)};
        const int warmCount = (int)(sizeof(warm) / sizeof(warm[0]));
        int corner = std::min(3, (int)(Random() * 4));
        float sx = (corner & 1) ? 1.0f : -1.0f;       // 隅の向き(右なら +1)
        float sy = (corner & 2) ? 1.0f : -1.0f;       // (下なら +1)
        float cornerX = (corner & 1) ? w : 0.0f, cornerY = (corner & 2) ? h : 0.0f;
        LeakBlob& a = leakBlobs_[0];
        a.x = cornerX + sx * w * 0.08f;
        a.y = cornerY + sy * h * 0.05f;
        a.rx = w * (0.5f + 0.2f * Random()) * kLeakSpread;
        a.ry = h * (0.35f + 0.15f * Random()) * kLeakSpread;
        a.angle = sx * sy * (20.0f + 25.0f * Random());   // 隅から斜めに差し込む
        a.color = warm[std::min(warmCount - 1, (int)(Random() * warmCount))];
        a.seed = Random() * 64.0f;
        leakDrift_[0][0] = -sx * w * 0.12f;                // 隅から内側へ、辺に沿って流れる
        leakDrift_[0][1] = 0;
        LeakBlob& b = leakBlobs_[1];
        bool sideVertical = Random() < 0.5f;               // 隣の辺: 縦の辺か横の辺か
        if(sideVertical) {
            b.x = cornerX + sx * w * 0.06f;
            b.y = cornerY - sy * h * (0.35f + 0.3f * Random());
        } else {
            b.x = cornerX - sx * w * (0.35f + 0.3f * Random());
            b.y = cornerY + sy * h * 0.08f;
        }
        b.rx = w * (0.25f + 0.15f * Random()) * kLeakSpread;
        b.ry = h * (0.25f + 0.15f * Random()) * kLeakSpread;
        b.angle = (Random() - 0.5f) * 60.0f;
        b.color = warm[std::min(warmCount - 1, (int)(Random() * warmCount))];
        b.seed = Random() * 64.0f;
        leakDrift_[1][0] = sideVertical ? 0 : sx * w * 0.08f;
        leakDrift_[1][1] = sideVertical ? sy * h * 0.1f : 0;
    } else if(bellActive_) {
        bellT_ += dt;
    }
    if(bellActive_) {
        BellDraw unused;
        if(BellAt(bellT_, unused)) animating = true;
        else bellActive_ = false;
    }

    // 影のカーソル: 落ち着き待ちの間も、いまのカーソル位置(候補)に薄いカーソルを出して追わせる。
    // 矢印キーの押しっぱなしのように動き続けると、本物のカーソルは落ち着かず止まって見えるため。
    // 落ち着いた位置から離れたら、待たずにすぐ出し、落ち着いたら薄れて消える。
    // 影はアニメーションしない(滑らせず、毎フレーム、そのときカーソルが実際に居るセルに出す)ので、
    // 一瞬しか居ない位置(emacs がモードラインの行番号を書きに行く間など)でも、そのまま出してよい
    bool away = cursorShown && (candCol_ != targetCol_ || candRow_ != targetRow_);
    const float ghostOpacity = 1.0f;   // 描き方(枠は本物と同じ明るさ、中は暗く)は描画の層が決める
    // ただし、ブロックと縦棒の間で形が変わる移動では、1回動いただけなら出さない。影が先に変わった後の形を
    // 見せてしまい、本物の形がなめらかに変わる様子が隠れるため。離れたまま動き続けていれば(押しっぱなし)出す
    awayT_ = away ? awayT_ + dt : -dt;
    const bool movedAgain = awayT_ > candAge_ + 0.01f;
    const bool reshapes = away && InsideLigature(screen, candCol_, candRow_) != (barGoal > 0.0f);
    if(away && (!reshapes || movedAgain || ghostAlpha_ >= ghostOpacity)) {
        ghostAlpha_ = ghostOpacity;
        ghostX_ = (float)(candCol_ * cell_.width);
        ghostY_ = (float)(candRow_ * cell_.height);
        // 影の幅も、本物と同じく全角の文字の上では2セル
        ghostCells_ = 1;
        if(candRow_ >= 0 && candRow_ < screen.Rows() && candCol_ >= 0 && candCol_ + 1 < screen.Columns() &&
           screen.CellAt(candCol_, candRow_).width == 2) ghostCells_ = 2;
        ghostBar_ = InsideLigature(screen, candCol_, candRow_);
    } else if(ghostAlpha_ > 0.0f) {
        // 薄れて消える間は、最後に居たセルのまま
        ghostAlpha_ = std::max(0.0f, ghostAlpha_ - ghostOpacity * dt / 24.0f);   // 24tick(100ms)で消える
    }
    if(ghostAlpha_ > 0.0f) animating = true;
    stats.cursorVisible = cursorShown;
    stats.candCol = candCol_;
    stats.candRow = candRow_;
    stats.targetCol = targetCol_;
    stats.targetRow = targetRow_;
    stats.ghostAlpha = ghostAlpha_;

    return animating;
}

// ---------------------------------------------------------------------------
// ベル: 白い玉がレンズフレアを起こし、画面の縁が光り、隅から光が漏れる(120tick = 0.5秒。玉と縁は 0.4 秒ほどで消え、
// 光漏れがその後もゆっくり残る)。爆風は光より遅れて来て、光が消えた後も画面をゆがませる(全体で 1 秒)
// ---------------------------------------------------------------------------
constexpr float kBellLeakBurst = 0.8f;   // 鳴った瞬間の光漏れの広がり(元の広さに足す割合)

constexpr float kBellTicks = 240.0f;     // 全体の長さ(1 秒。後の半分は、爆風が引いていくだけ)

bool BellAt(float t, BellDraw& out, float bellPeak, float bellRadius) {
    out = BellDraw{};
    const float duration = 120.0f;   // 光が消えるまで
    if(t < 0.0f || t >= kBellTicks) return false;
    out.progress = std::min(1.0f, t / duration);
    // 縁: 8tick で立ち上がり、(1 - u)⁴ でゆっくり引く(0.3 秒ほどで見えなくなり、終わりでちょうど 0)
    const float edgeRise = 8.0f;
    float e = 1.0f - std::clamp((t - edgeRise) / (duration - edgeRise), 0.0f, 1.0f);
    out.edge = t < edgeRise ? t / edgeRise : e * e * e * e;
    // 爆風: 鳴った瞬間に、もう玉へ吸い込まれて縮んだ状態から始め(縮む動きは閃光に隠れる)、0.05 秒で爆発する。
    // 爆発なので、動き始めがいちばん速い: 最初の 1 コマ(4tick)で 8 割ほど膨らみ、0.04 秒で頂点。
    // なめらかに動き始めると、ぬるっとして爆発に見えない。
    // 戻りは 1 本の曲線 (1 - u)⁵: 最大(1.45 倍)から 1.2 倍までは 0.14 秒で勢いよく、だんだんゆっくりになって、
    // 1 秒の終わりでちょうど 0 になる(膨らんだり縮んだりを繰り返すと、ゴムのようで軽く見える)
    const float shockBurst = 12.0f, shockTop = 22.0f;
    const float kPullIn = -0.25f;                                // 縮んでいる量(膨らむ量に対する割合)
    const float left = 1.0f - t / kBellTicks;
    if(t < shockBurst) {
        out.shock = kPullIn;
    } else {
        const float a = std::min(1.0f, (t - shockBurst) / (shockTop - shockBurst));
        out.shock = t < shockTop ? kPullIn + (1.0f - kPullIn) * (1.0f - std::pow(1.0f - a, 3.0f))
                                 : std::pow((kBellTicks - t) / (kBellTicks - shockTop), 5.0f);
        out.shockRush = std::min(1.0f, (t - shockBurst) / 2.0f) * std::exp(-(t - shockBurst) / 18.0f) * left;
    }
    out.haze = std::min(1.0f, t / shockTop) * left * left * left;
    out.seconds = t / 240.0f;
    // 光漏れ: 6tick でにじみ込み、終わり(0.5 秒)でちょうど 0 になるよう (1 - u)³ で引く。
    // 指数で引いて終わりで打ち切ると、薄い光が残ったまま急に消えて見えた(光の量の絵では、薄い光もガンマで持ち上がる)
    const float leakRise = 6.0f;
    float u = std::clamp((t - leakRise) / (duration - leakRise), 0.0f, 1.0f);
    out.leak = t < leakRise ? t / leakRise : (1.0f - u) * (1.0f - u) * (1.0f - u);
    out.leakScale = 1.0f + kBellLeakBurst * std::exp(-t / 48.0f);   // 鳴った瞬間は広く、0.2 秒ほどで元の広さへ
    const float peak = bellPeak;   // 明るさの山(既定 12。花火の火花のふつうの明るさは 1.8)
    // 玉を大きく暗く(半径 3 倍・明るさ 1/9)すると、レンズフレアの元は明るさの山を残して縮めるので、
    // フレアのゴーストがほぼ消えた。フレアを起こすには、小さくまぶしい玉が要る
    // 2tick で立ち上がり、指数で引く(0.3秒ほどでほぼ消える)
    float rise = std::min(1.0f, t / 2.0f);
    out.intensity = t < duration ? peak * rise * std::exp(-std::max(0.0f, t - 2.0f) / 14.0f) : 0.0f;
    // 芯: ぱっと bellRadius(既定 9px)に開き、引きながら少し縮む
    out.radius = bellRadius * rise * (0.6f + 0.4f * std::exp(-t / 30.0f));
    return true;
}

ShockWave BellShockAt(const BellDraw& bell, float w, float h, float scale, float zoom, float size, float daze) {
    ShockWave s;
    if(!bell.active || bell.shock == 0.0f || zoom <= 0.0f || size <= 0.0f) return s;
    s.centerX = bell.cx;
    s.centerY = bell.cy;
    s.reach = 0.6f * std::max(w, h);
    s.zoom = zoom * bell.shock;
    s.size = size * scale;
    s.warp = s.size * 0.5f * zoom * bell.haze;
    s.rush = 0.3f * zoom * bell.shockRush;
    s.daze = std::max(0.0f, daze) * scale * bell.haze;
    s.seed = bell.blobs[0].seed;
    s.seconds = bell.seconds;
    return s;
}

// ---------------------------------------------------------------------------
// セルの大きさの変更
// ---------------------------------------------------------------------------
void VisualTerminal::SetCellMetrics(const CellMetrics& cell) {
    if(!(cell == cell_)) ResetForms();   // フォントが変われば合字の形(字形の番号)も変わる
    float sx = (float)cell.width / cell_.width, sy = (float)cell.height / cell_.height;
    cell_ = cell;
    if(sx == 1.0f && sy == 1.0f) return;
    // 止まっている位置はセルの整数倍の px なので、丸めて新しいセルの位置にぴったり合わせる
    // (少しでもずれると、次の Tick で位置の変化とみなされ、移動の効果が始まってしまう)
    auto X = [sx](float x) { return std::round(x * sx); };
    auto Y = [sy](float y) { return std::round(y * sy); };
    for(auto& kv : glyphs_) {
        VisualGlyph& g = kv.second;
        g.x = X(g.x);
        g.y = Y(g.y);
        g.clipTop = Y(g.clipTop);
        g.clipBottom = Y(g.clipBottom);
        for(AnimState& a : g.anims) {
            a.fromX *= sx;
            a.fromY *= sy;
        }
    }
    cursorX_ = X(cursorX_);
    cursorY_ = Y(cursorY_);
    ghostX_ = X(ghostX_);
    ghostY_ = Y(ghostY_);
    cursorTrail_ = false;
    particles_.clear();
    vanishBurst_ = 0;
    recentFires_.clear();
    bellActive_ = false;
}

// ---------------------------------------------------------------------------
// パーティクル(花火)
// ---------------------------------------------------------------------------
float VisualTerminal::Random() {
    random_ ^= random_ << 13;
    random_ ^= random_ >> 17;
    random_ ^= random_ << 5;
    return (random_ >> 8) * (1.0f / 16777216.0f);
}

// 文字の中心から、火花を放射状に飛ばす。色は花火ごとに1つの色相を選び、少しずつばらつかせる
// 同じ所で続けて発火すると、白い玉が重なってまぶしくなる(流れ続ける出力では、新しい行がいつも最下行の
// 左端に書かれるので、複数行の出現の花火が毎回同じ所から出る。同じセルの打ち直しも同じ)。
// そこで、前の花火から kFireworkCooldown tick 以内に、同じ所(kFireworkSpacing px 以内)で出る花火は出さない(0 を返す)
uint32_t VisualTerminal::SpawnFirework(char32_t ch, int cells, float x, float y) {
    if(config.sparkBrightness <= 0.0f) return 0;   // 花火の明るさ 0%: 見えないので、作らず動かさず描かない
    const float kFireworkCooldown = 16.0f;                    // 1/15 秒
    const float kFireworkSpacing = cell_.width * 0.75f;        // 同じセル(隣のセルの文字は速く打っても出す)
    float cx = cells * cell_.width * 0.5f, cy = cell_.height * 0.5f;
    if(glyphCenter) glyphCenter(ch, cells, cx, cy);
    float x0 = x + cx, y0 = y + cy;
    for(size_t i = 0; i < recentFires_.size();) {
        if(clock_ - recentFires_[i].t >= kFireworkCooldown) {
            recentFires_[i] = recentFires_.back();
            recentFires_.pop_back();
            continue;
        }
        float dx = recentFires_[i].x - x0, dy = recentFires_[i].y - y0;
        if(dx * dx + dy * dy < kFireworkSpacing * kFireworkSpacing) {
            ++stats.fireworksSuppressed;
            return 0;
        }
        ++i;
    }
    recentFires_.push_back({x0, y0, clock_});
    uint32_t burst = nextBurst_++;

    // 大きさ・速さ・重力は既定のセル(8×22)で決めた値に、セルの倍率をかける(飛ぶ範囲が文字に比例する)
    const float s = cell_.Scale();
    const Tuning& tune = config.tune;
    const int count = (int)std::lround(tune.sparkCount);
    float hue = Random() * 360.0f;
    // カラーの絵文字なら、その絵文字の色の火花にする(🍓 なら赤と緑、🌊 なら青と白)。
    // 色は絵文字の中での割合で並んでいる(多い色ほど多くの枠を占める)ので、枠から無作為に選ぶ
    Color palette[8];
    int paletteCount = glyphPalette ? std::clamp(glyphPalette(ch, palette, 8), 0, 8) : 0;
    for(int i = 0; i < count; ++i) {
        Particle p;
        p.x0 = x0;
        p.y0 = y0;
        float angle = (i + Random() * 0.8f) * (6.2831853f / count);
        float speed = (tune.sparkSpeedMin + Random() * tune.sparkSpeedRange) * s;    // px/tick。空気抵抗で 17〜51px ほど進んで止まる(倍率 1)
        p.vx = std::cos(angle) * speed;
        p.vy = std::sin(angle) * speed;
        p.life = tune.sparkLifeMin + Random() * tune.sparkLifeRange;   // 既定 50〜90tick(約0.2〜0.4秒)
        p.size = (tune.sparkSize + Random() * tune.sparkSizeRange) * s;
        p.gravity = 0.0f;   // 打ち上げ花火ではなく、文字から散る火花なので落とさない
        if(paletteCount > 0) {
            // 色を見せる火花: 弱く(白へ飛ばない明るさ)、大きく柔らかく、長く。白い段階も白の混ぜ込みもしない
            p.color = palette[std::min(paletteCount - 1, (int)(Random() * paletteCount))];
            p.tinted = true;
            p.glow = 0.8f;                                  // 1.8 × 0.8 ≈ 1.4(色が白へ飛ぶ手前)
            // 中心からではなく、絵文字を囲む円周の上から外向きに飛ばす(絵文字の絵に重ならず、色が見える)
            float ring = cell_.height * 0.45f;
            p.x0 += std::cos(angle) * ring;
            p.y0 += std::sin(angle) * ring;
            p.size *= 1.4f;
            p.halo = 5.5f;
            p.life = 90.0f + Random() * 70.0f;              // 90〜160tick(約0.4〜0.67秒)
        } else {
            // 文字の花火: 純色の虹色だと派手すぎた。1つの花火は1つの色相の狭い幅(±10 度)にし、白へ 40〜70% 寄せた
            // 淡い色にする。4つに1つは暖かい白(金色がかった白)の火花にして、本物の火花の白く熱い感じを混ぜる
            // (乱数は1つだけ引き、色相のずれと白への寄せ方をそこから作る。引く回数を変えると、ほかの火花の
            // 飛び方まで変わってしまう)
            float r = Random();
            // 色の火花は、生まれたときは白に寄せた淡い色で、冷えるにつれて元の色(純色)へ移る(whiten)
            if(r < tune.sparkWarmWhite) {
                p.color = Rgb(255, 236, 200);
            } else {
                float u = (r - tune.sparkWarmWhite) / std::max(1e-6f, 1.0f - tune.sparkWarmWhite);
                p.whiten = tune.sparkWhitenMin + tune.sparkWhitenRange * (u * 7.31f - std::floor(u * 7.31f));
                p.color = Rainbow(hue + (u - 0.5f) * tune.sparkHueRange, 1.0f);
            }
        }
        p.burst = burst;
        particles_.push_back(p);
    }
    ++stats.fireworks;
    return burst;
}

// 行の文字の上から、上下へ火花を散らす(トリプルクリックで行を選んだとき)。
// 行に沿って並べ、ほぼ縦に飛ばすので、行が光の帯から弾けるように見える。色は選択の青に近い淡い青と、
// 暖かい白
void VisualTerminal::SparkLine(float x0, float x1, float y) {
    if(config.sparkBrightness <= 0.0f || x1 <= x0) return;
    const float s = cell_.Scale();
    const Tuning& tune = config.tune;
    float length = x1 - x0;
    int count = std::clamp((int)(length / (1.5f * s)), 16, 320);   // 1.5px に1粒(倍率 1)
    uint32_t burst = nextBurst_++;
    for(int i = 0; i < count; ++i) {
        Particle p;
        p.x0 = x0 + length * (i + Random()) / count;
        p.y0 = y + cell_.height * (0.3f + 0.4f * Random());
        float speed = (tune.sparkSpeedMin + Random() * tune.sparkSpeedRange) * s * 1.1f;
        float side = (Random() - 0.5f) * 0.7f;            // 横へは少しだけ
        p.vx = speed * side;
        p.vy = speed * (Random() < 0.5f ? -1.0f : 1.0f) * (0.6f + 0.4f * Random());
        p.life = tune.sparkLifeMin + Random() * tune.sparkLifeRange;
        p.size = (tune.sparkSize + Random() * tune.sparkSizeRange) * s;
        p.gravity = 0.0f;
        float r = Random();
        p.color = r < 0.3f ? Rgb(255, 236, 200) : Lerp(Rgb(110, 160, 255), Rgb(190, 215, 255), Random());
        p.whiten = 0.3f;
        p.glow = 1.0f;
        p.burst = burst;
        particles_.push_back(p);
    }
    ++stats.fireworks;
}

// クリックをアプリへ報告したときの小さな火花。打鍵の花火より小さく、少なく、短い。
// 色はカーソルの軌跡に近い青白(打鍵の虹色と区別する)
void VisualTerminal::SparkClick(float x, float y) {
    if(config.sparkBrightness <= 0.0f) return;
    const float s = cell_.Scale();
    const Tuning& tune = config.tune;
    const int count = 14;
    uint32_t burst = nextBurst_++;
    for(int i = 0; i < count; ++i) {
        Particle p;
        p.x0 = x;
        p.y0 = y;
        float angle = (i + Random() * 0.8f) * (6.2831853f / count);
        float speed = (tune.sparkSpeedMin + Random() * tune.sparkSpeedRange) * s * 0.6f;
        p.vx = std::cos(angle) * speed;
        p.vy = std::sin(angle) * speed;
        p.life = (tune.sparkLifeMin + Random() * tune.sparkLifeRange) * 0.7f;
        p.size = (tune.sparkSize + Random() * tune.sparkSizeRange) * s * 0.8f;
        p.gravity = 0.0f;
        p.color = Lerp(Rgb(150, 190, 255), Rgb(235, 240, 255), Random());
        p.whiten = 0.3f;
        p.glow = 0.9f;
        p.burst = burst;
        particles_.push_back(p);
    }
    ++stats.fireworks;
}

// ---------------------------------------------------------------------------
// 合字(リガチャ)
//
// Cascadia Code や Fira Code のようなプログラミング用のフォントは、「->」「!=」「===」などを、
// 文字の数(セルの数)を変えずに、前後の文字に合わせた形へ置き換える(OpenType の calt)。
// 「->」なら「-」が矢印の軸、「>」が矢じりの形になり、並ぶと1本の矢印に見える。「!=」なら「!」が
// 2セル分の幅の ≠ になり、「=」は何も描かない形になる。どちらも1文字 = 1つの形なので、
// 文字ごとの表示の状態(滑る・光る)はそのまま使える。
//
// 行を、半角の文字が同じ書体で続く並びに分け、並びごとに描画側(shapeRun)に形を決めてもらう。
// 結果は並びの中身で覚えておく(同じ行を何度も並べ直さない)。
// 前の更新で形を決めた文字の形が変わったら、その文字を含む合字の全体(形が置き換わっている文字の続き)を光らせる。
// 初めて見る文字は光らせない(cat で合字だらけのファイルを出しても、光らない)
// ---------------------------------------------------------------------------
void VisualTerminal::ResetForms() {
    formCache_.clear();
    joinCache_.clear();
    for(auto& kv : glyphs_) {
        kv.second.form = 0;
        kv.second.formKnown = false;
        kv.second.joinLeft = kv.second.joinRight = 0;
    }
}

bool VisualTerminal::InsideLigature(const TerminalScreen& screen, int col, int row) const {
    if(!shapeRun || row < 0 || row >= screen.Rows() || col < 1 || col >= screen.Columns()) return false;
    const GlyphId left = screen.CellAt(col - 1, row).id, right = screen.CellAt(col, row).id;
    if(!left || !right) return false;
    auto l = glyphs_.find(left), r = glyphs_.find(right);
    if(l == glyphs_.end() || r == glyphs_.end()) return false;
    if(formCacheJoins_) return l->second.joinRight == right;
    // 合字の効果を全部切っているときは、つながりを確かめていない。両方とも置き換わった形なら、つながっているとみなす
    return l->second.form && r->second.form;
}

// animate: 形の変化を合字の出来事として光らせるか。2行以上の書き直し(bulk。emacs のページ送りなど)では光らせない。
// ConPTY は行の書き直しで、前と同じ文字をその場に残すので、残った文字の隣が変わって形が変わる。
// それは打っている途中の合字ではない(画面が入れ替わっただけ)
void VisualTerminal::UpdateForms(const TerminalScreen& screen, bool animate) {
    seamsX.clear();
    if(!shapeRun) return;
    // 合字の効果(ふくらみ・光・火花)が1つも無いなら、合字の形を描くだけでよい。
    // どの文字が同じ合字か(境目ごとの並べ直し)も、形の変化を探すことも要らない
    const LigatureConfig& lc = config.ligature;
    const bool effects = lc.popScale > 0 || lc.split.popScale > 0 || lc.glowIntensity > 0 ||
                         lc.split.glowIntensity > 0 || (lc.rainbow > 0 && lc.glowTicks > 0) ||
                         (lc.split.rainbow > 0 && lc.split.glowTicks > 0) || lc.sparks > 0 || lc.split.sparks > 0;
    if(effects != formCacheJoins_) {   // 覚えている結果は、つながりを確かめたかどうかが違う
        formCache_.clear();
        formCacheJoins_ = effects;
    }
    const int cols = screen.Columns();
    std::vector<char32_t> text(cols);
    std::vector<GlyphId> ids(cols);
    std::vector<uint16_t> forms(cols);
    std::vector<uint8_t> changed(cols);
    std::vector<uint8_t> joinR(cols);   // 右隣と同じ合字につながっている
    std::vector<uint8_t> known(cols);   // 前の更新で形を決めたことがある
    std::vector<uint16_t> oldForms(cols);
    auto styleOf = [](const TerminalCell& c) { return (c.bold ? 1 : 0) | (c.italic ? 2 : 0); };
    for(int y = 0; y < screen.Rows(); ++y) {
        int x = 0;
        while(x < cols) {
            const TerminalCell& first = screen.CellAt(x, y);
            if(first.width != 1) {   // 全角(とその後続のセル)は合字にしない
                if(first.id) {
                    auto it = glyphs_.find(first.id);
                    if(it != glyphs_.end()) {
                        it->second.form = 0;
                        it->second.formKnown = true;
                        it->second.joinLeft = it->second.joinRight = 0;
                    }
                }
                ++x;
                continue;
            }
            // 半角の文字が同じ書体で続く並び(空白も含める。空白をはさむ合字は無いが、並びを分けずに済む)
            const int style = styleOf(first);
            const int start = x;
            int n = 0;
            bool ink = false;
            uint64_t h = 1469598103934665603ull ^ (uint64_t)style;
            while(x < cols) {
                const TerminalCell& c = screen.CellAt(x, y);
                if(c.width != 1 || styleOf(c) != style) break;
                char32_t ch = c.id ? c.ch : U' ';
                text[n] = ch;
                ids[n] = c.id;
                if(ch != U' ') ink = true;
                h = (h ^ (uint64_t)ch) * 1099511628211ull;
                ++n;
                ++x;
            }
            std::fill(forms.begin(), forms.begin() + n, 0);
            std::fill(joinR.begin(), joinR.begin() + n, 0);
            if(n >= 2 && ink) {
                uint64_t key = h ^ ((uint64_t)n << 48);
                auto it = formCache_.find(key);
                if(it == formCache_.end() || (int)it->second.forms.size() != n) {
                    if(formCache_.size() >= 8192) formCache_.clear();   // 覚えすぎない(また並べればよい)
                    ShapedRun shaped;
                    shaped.forms.assign(n, 0);
                    shaped.joinRight.assign(n, 0);
                    shapeRun(text.data(), n, style, shaped.forms.data());
                    // 隣り合う2文字がどちらも置き換わった形でも、同じ合字とは限らない(「===___」は「===」と「___」の
                    // 2つの合字)。そこで、その境目で並びを2つに切って並べ直し、境目の両側の形が変わるかを見る。
                    // 変わるなら、その2文字は同じ合字としてつながっている。切った先は境目から 8 文字まで並べる
                    constexpr int kWindow = 8, kMaxChecks = 32;
                    int checks = 0;
                    std::vector<uint16_t> part(kWindow);
                    for(int b = 1; effects && b < n; ++b) {
                        if(!shaped.forms[b - 1] || !shaped.forms[b]) continue;
                        // 同じ文字の続き(「======」「------」)は、1つの合字とみなす(確かめると、長い区切り線で重い)
                        if(text[b - 1] == text[b] || ++checks > kMaxChecks) {   // 確かめすぎる並びも、つながっているとみなす
                            shaped.joinRight[b - 1] = 1;
                            continue;
                        }
                        const int l = std::max(0, b - kWindow), r = std::min(n, b + kWindow);
                        // 同じ前後の文字なら、答えも同じ(よく似た行が続くときに、並べ直さずに済む)
                        uint64_t jk = 1469598103934665603ull ^ ((uint64_t)style << 8) ^ (uint64_t)(b - l);
                        for(int k = l; k < r; ++k) jk = (jk ^ (uint64_t)text[k]) * 1099511628211ull;
                        jk ^= (uint64_t)shaped.forms[b - 1] << 32 ^ (uint64_t)shaped.forms[b] << 48;
                        auto jit = joinCache_.find(jk);
                        bool joinedHere;
                        if(jit != joinCache_.end()) {
                            joinedHere = jit->second;
                        } else {
                            shapeRun(text.data() + l, b - l, style, part.data());
                            joinedHere = part[b - l - 1] != shaped.forms[b - 1];
                            if(!joinedHere) {
                                shapeRun(text.data() + b, r - b, style, part.data());
                                joinedHere = part[0] != shaped.forms[b];
                            }
                            if(joinCache_.size() >= 8192) joinCache_.clear();
                            joinCache_[jk] = joinedHere;
                        }
                        shaped.joinRight[b - 1] = joinedHere ? 1 : 0;
                    }
                    it = formCache_.insert_or_assign(key, std::move(shaped)).first;
                    ++stats.shapedRuns;
                }
                std::copy(it->second.forms.begin(), it->second.forms.end(), forms.begin());
                std::copy(it->second.joinRight.begin(), it->second.joinRight.end(), joinR.begin());
            }
            for(int i = 0; i < n; ++i) {
                changed[i] = 0;
                known[i] = 0;
                oldForms[i] = 0;
                if(!ids[i]) continue;
                auto it = glyphs_.find(ids[i]);
                if(it == glyphs_.end()) continue;
                VisualGlyph& g = it->second;
                known[i] = g.formKnown ? 1 : 0;
                oldForms[i] = g.form;
                if(g.formKnown && g.form != forms[i]) changed[i] = 1;
                g.form = forms[i];
                g.formKnown = true;
            }
            // 形が変わった文字を含む合字(同じ合字につながっている文字の続き)を光らせる
            auto joined = [&](int j) { return j + 1 < n && ids[j] && ids[j + 1] && joinR[j]; };
            const float w = (float)cell_.width;
            struct Group { int a, b; float left, right; };   // 光らせる合字(並びの中の範囲と、左端・右端の px)
            std::vector<Group> groups;
            for(int i = 0; effects && animate && i < n; ++i) {
                if(!changed[i]) continue;
                int a = i, b = i;
                while(a > 0 && joined(a - 1)) --a;
                while(joined(b)) ++b;
                i = b;
                // 同じ文字の入れ替わりは、形の変化ではない。「==」の手前に文字を入れると、行の書き直しから
                // 文字の移動を求めるときに、2つの「=」のどちらが動いたかを取り違えることがある(右の「=」を
                // その場に残し、左の「=」を右端へ動かす)。すると「=」ごとの形が入れ替わるが、見た目は何も
                // 変わっていない。合字の文字がどれも前からあり、(文字, 形)の組の集まりが前と同じなら、光らせない
                bool allKnown = true;
                std::vector<std::pair<char32_t, uint16_t>> before, after;
                for(int j = a; j <= b; ++j) {
                    if(!known[j]) { allKnown = false; break; }
                    before.push_back({text[j], oldForms[j]});
                    after.push_back({text[j], forms[j]});
                }
                if(allKnown) {
                    std::sort(before.begin(), before.end());
                    std::sort(after.begin(), after.end());
                    if(before == after) {
                        for(int j = a; j <= b; ++j) changed[j] = 0;
                        continue;
                    }
                }
                groups.push_back({a, b, (start + a) * w, (start + b + 1) * w});
            }
            // 継ぎ目: 合字としてつながった・切れた、隣り合う2文字の間。
            // 前の更新でつながっていた相手と比べる。
            // 切れたときは、相手がまだ同じ並びにいればその間(空白をはさんで分かれたなら空白の真ん中)、
            // 相手が消えたなら、残った文字の、相手のいた側の端
            auto indexOf = [&](GlyphId id) {
                for(int k = 0; k < n; ++k)
                    if(ids[k] == id) return k;
                return -1;
            };
            struct Seam { float x; bool split; Color color; };   // 継ぎ目の x(px)、切れたか、火花の色の元(文字の色)
            std::vector<Seam> seams;
            auto addSeam = [&](float sx, bool split, int i) {
                for(const Seam& o : seams)
                    if(std::fabs(o.x - sx) < w * 0.3f) return;
                seams.push_back({sx, split, glyphs_[ids[i]].fg});
            };
            if(!groups.empty()) {
                for(int i = 0; i < n; ++i) {
                    if(!ids[i]) continue;
                    const VisualGlyph& g = glyphs_[ids[i]];
                    const GlyphId newRight = joined(i) ? ids[i + 1] : 0;
                    const GlyphId newLeft = (i > 0 && joined(i - 1)) ? ids[i - 1] : 0;
                    if(newRight && newRight != g.joinRight && (changed[i] || changed[i + 1]))
                        addSeam((start + i + 1) * w, false, i);                           // つながった
                    if(!changed[i]) continue;
                    if(g.joinRight && g.joinRight != newRight) {                          // 右の相手と切れた
                        const int k = indexOf(g.joinRight);
                        if(k > i) addSeam(((start + i + 1) * w + (start + k) * w) * 0.5f, true, i);
                        else if(k < 0) addSeam((start + i + 1) * w, true, i);
                    }
                    if(g.joinLeft && g.joinLeft != newLeft && indexOf(g.joinLeft) < 0)    // 左の相手が消えた
                        addSeam((start + i) * w, true, i);
                }
                // 同じ文字の続き(「-------」)の途中に空白を入れると、どの「-」がどこへ動いたかを取り違えて、隣の相手が
                // 入れ替わって見えることがある。すると、切れただけなのに「つながった」継ぎ目も見つかる。
                // 合字に新しい文字が無く、並びの中のつながりの数が減ったなら、起きたのは切れたことだけとみなす
                int linksBefore = 0, linksAfter = 0;
                bool fresh = false;
                for(int i = 0; i < n; ++i) {
                    if(!ids[i]) continue;
                    if(forms[i] && !known[i]) fresh = true;
                    if(glyphs_[ids[i]].joinRight) ++linksBefore;
                    if(joined(i)) ++linksAfter;
                }
                const bool onlySplit = !fresh && linksAfter < linksBefore;
                if(onlySplit) {
                    // 切れた所も、入れ替わった相手からではなく、並びから求め直す: 右につながっていた文字と、その次に来る、
                    // 左につながっていた文字が、いまはつながっていない所(見つからなければ、相手から求めたものを使う)
                    std::vector<Seam> found;
                    found.swap(seams);
                    for(int i = 0; i < n; ++i) {
                        if(!ids[i] || joined(i) || !glyphs_[ids[i]].joinRight) continue;
                        for(int k = i + 1; k < n; ++k) {
                            if(!ids[k]) continue;
                            const VisualGlyph& r = glyphs_[ids[k]];
                            if(!r.joinLeft && !r.joinRight) continue;   // 間に入った空白や文字
                            if(r.joinLeft) addSeam(((start + i + 1) + (start + k)) * w * 0.5f, true, i);
                            break;
                        }
                    }
                    if(seams.empty()) {
                        seams.swap(found);
                        std::erase_if(seams, [](const Seam& sm) { return !sm.split; });
                    }
                }
                // 合字ごとに、つながったのか切れたのかを決める(つながった継ぎ目が1つでもあれば、つながった)。
                // 継ぎ目が見つからなかった合字は、今も置き換わった形の文字があればつながった扱いで、真ん中から
                const float cy = (float)(y * cell_.height) + cell_.height * 0.5f;
                for(const Group& gr : groups) {
                    bool join = false, split = false;
                    for(const Seam& sm : seams)
                        if(sm.x >= gr.left - w * 0.5f && sm.x <= gr.right + w * 0.5f) (sm.split ? split : join) = true;
                    if(!join && !split && !onlySplit) {
                        for(int j = gr.a; j <= gr.b; ++j)
                            if(forms[j]) join = true;
                        addSeam((gr.left + gr.right) * 0.5f, !join, gr.a);
                    }
                    const bool isSplit = !join;
                    // 支点: つながったときは、つながった継ぎ目(いくつもあればその平均)。長い合字の端に1文字足したとき、
                    // 合字の全体の真ん中ではなく、足した所を中心にふくらませる。切れたとき・継ぎ目が無いときは真ん中
                    float center = (gr.left + gr.right) * 0.5f;
                    if(!isSplit) {
                        float sum = 0.0f;
                        int count = 0;
                        for(const Seam& sm : seams)
                            if(!sm.split && sm.x >= gr.left - w * 0.5f && sm.x <= gr.right + w * 0.5f) { sum += sm.x; ++count; }
                        if(count > 0) center = sum / count;
                    }
                    // 離す向きの基準: つながったときは支点(継ぎ目)。切れたときは、切れた継ぎ目(「- >」と空白で
                    // 分けると、「-」と「>」は別々の範囲になるので、範囲の真ん中ではなく継ぎ目から離す)
                    float spreadCenter = center;
                    if(isSplit) {
                        float sum = 0.0f;
                        int count = 0;
                        for(const Seam& sm : seams)
                            if(sm.split && sm.x >= gr.left - w * 0.5f && sm.x <= gr.right + w * 0.5f) { sum += sm.x; ++count; }
                        if(count > 0) spreadCenter = sum / count;
                        // 2文字以上のかたまりが残ったら、ふくらむ支点も切れ目にする。真ん中を支点にすると、
                        // 切れ目の側へもふくらんで、開くはずの隙間を埋めてしまう
                        if(count > 0 && gr.b > gr.a) center = spreadCenter;
                    }
                    const float merge = config.ligature.MergeTicks();
                    for(int j = gr.a; j <= gr.b; ++j) {
                        VisualGlyph& g = glyphs_[ids[j]];
                        // くっつく前に描く形: いま見えている形。前のつながる途中(まだくっついていない)なら、
                        // そのとき描いていた形。初めて見る文字は、その文字だけのときの形
                        const AnimState& prev = g.Anim(AnimKind::Ligature);
                        const uint16_t shown = (prev.active && !prev.split && prev.t < merge) ? prev.prevForm
                                             : (known[j] ? oldForms[j] : 0);
                        g.Anim(AnimKind::Ligature) = AnimState{};
                        StartAnim(g, AnimKind::Ligature, config, center - (start + j) * w, cell_.height * 0.5f);
                        g.Anim(AnimKind::Ligature).split = isSplit;
                        // 離す向き: 支点より右のセルは右へ、左のセルは左へ(どちらも半セル。隙間は 1 セル × separate)
                        const float side = (start + j + 0.5f) * w - spreadCenter;
                        g.Anim(AnimKind::Ligature).spread = side > 1e-3f ? w * 0.5f : (side < -1e-3f ? -w * 0.5f : 0.0f);
                        g.Anim(AnimKind::Ligature).prevForm = shown;
                        // つないだ文字(いま打った「>」)は、打った文字の効果をやめる。打った瞬間にふくらみ、待つ間に
                        // 縮んで、くっつく瞬間にまたふくらむのは不自然なので、ふくらむのはくっつく瞬間の1回だけにする。
                        // 花火も取り消す(火花はくっつく瞬間に出る)
                        if(!isSplit && g.bornTick == tickCount_ && g.born != AnimKind::Count) {
                            g.Anim(g.born).active = false;
                            g.fireAtStart = false;
                            if(g.bornBurst) {
                                const uint32_t burst = g.bornBurst;
                                particles_.erase(std::remove_if(particles_.begin(), particles_.end(),
                                                                [burst](const Particle& p) { return p.burst == burst; }),
                                                 particles_.end());
                                g.bornBurst = 0;
                            }
                            ++stats.ligatureQuietTyped;
                        }
                    }
                    ++stats.ligatures;
                    if(isSplit) ++stats.ligatureSplits;
                }
                const LigatureConfig& lc = config.ligature;
                for(const Seam& sm : seams) {
                    const int count = sm.split ? lc.split.sparks : lc.sparks;
                    const float rainbow = sm.split ? lc.split.rainbow : lc.rainbow;
                    // つながったときは、火花はくっついた瞬間(つながった形に変わる瞬間)まで待つ。
                    // 切れたときは、すぐ出す(火花を出してから離れる)
                    if(!sm.split && lc.MergeTicks() > 0.0f)
                        pendingSparks_.push_back({sm.x, cy, count, sm.color, rainbow, clock_ + lc.MergeTicks()});
                    else
                        SparkLigature(sm.x, cy, count, sm.color, rainbow);   // 数が 0 なら出さない
                    seamsX.push_back(sm.x);
                }
            }
            for(int i = 0; i < n; ++i) {
                if(!ids[i]) continue;
                auto it = glyphs_.find(ids[i]);
                if(it == glyphs_.end()) continue;
                it->second.joinRight = joined(i) ? ids[i + 1] : 0;
                it->second.joinLeft = (i > 0 && joined(i - 1)) ? ids[i - 1] : 0;
            }
        }
    }
}

// 合字の継ぎ目(x, y)から、上下へ大きめの火花を噴き出す。
// 色は、文字の色 base と虹色を rainbow(0〜1)で混ぜたもの(0 なら文字の色だけ、1 なら虹色)
void VisualTerminal::SparkLigature(float x, float y, int count, Color base, float rainbow) {
    if(count <= 0 || config.sparkBrightness <= 0.0f) return;
    const float s = cell_.Scale();
    const Tuning& tune = config.tune;
    uint32_t burst = nextBurst_++;
    const float hue0 = Random() * 360.0f;
    for(int i = 0; i < count; ++i) {
        Particle p;
        p.x0 = x + (Random() - 0.5f) * cell_.width * 0.3f;
        p.y0 = y + (Random() - 0.5f) * cell_.height * 0.5f;
        const float dir = (i % 2 == 0) ? -1.0f : 1.0f;   // 半分は上へ、半分は下へ
        float speed = (tune.sparkSpeedMin + Random() * tune.sparkSpeedRange) * s * 2.2f;
        p.vx = (Random() - 0.5f) * 0.4f * speed;          // 縦から ±10° くらい
        p.vy = dir * speed;
        p.life = (tune.sparkLifeMin + Random() * tune.sparkLifeRange) * 1.5f;
        p.size = (tune.sparkSize + Random() * tune.sparkSizeRange) * s * 2.2f;   // ふつうの花火より大きい粒
        p.gravity = 0.0f;
        p.color = Lerp(base, Rainbow(hue0 + i * (360.0f / count), 1.0f), std::clamp(rainbow, 0.0f, 1.0f));
        p.whiten = 0.4f;
        p.burst = burst;
        particles_.push_back(p);
    }
    ++stats.fireworks;
    ++stats.ligatureSparks;
}

// カーソルが (x0, y0) から (x1, y1) へ動いた区間に、細かい火花を撒く。
// カーソルはセルの大きさの矩形なので、矩形の中のどこかから出す。火花は進む向きの逆へ少し流れ、すぐ消える。
// 色はカーソルに近い青白い色(花火の虹色とは違う)
void VisualTerminal::SpawnCursorTrail(float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0;
    float length = std::sqrt(dx * dx + dy * dy);
    if(length < 0.5f) return;
    // 粒の間隔・余白・速さ・大きさは既定のセルで決めた値に、セルの倍率をかける
    const float s = cell_.Scale();
    int count = std::min(40, (int)(length / (3.0f * s)) + 1);   // 3px に1粒(倍率 1)
    float ux = dx / length, uy = dy / length;
    for(int i = 0; i < count; ++i) {
        float k = (i + Random()) / count;
        Particle p;
        p.x0 = x0 + dx * k + Random() * cell_.width;         // ブロックの幅のどこか
        p.y0 = y0 + dy * k + 3.0f * s + Random() * (cell_.height - 6.0f * s);
        float back = (0.15f + Random() * 0.35f) * s;        // 進む向きの逆へ
        float side = (Random() - 0.5f) * 0.5f * s;          // 横へのばらつき
        p.vx = -ux * back - uy * side;
        p.vy = -uy * back + ux * side;
        p.life = 24.0f + Random() * 36.0f;                  // 24〜60tick(0.1〜0.25秒)
        p.size = (0.5f + Random() * 0.6f) * s;
        p.gravity *= s;
        p.color = Lerp(Rgb(150, 190, 255), Rgb(235, 240, 255), Random());
        // 軌跡は控えめに光らせる(出力のたびに行頭へ戻るカーソルでも撒くので、花火ほど明るいと
        // HDR で重なって白く飽和する)
        p.glow = 0.4f;
        particles_.push_back(p);
    }
    stats.trailSparks += count;
}

// 生まれてからの時間 t での、火花の位置・大きさ・色・不透明度。
// 空気抵抗(速さが 1tick ごとに drag の割合で減る)。花火の火花は落ちない(重力 0)。軌跡の火花は少し落ちる。
// はじめは白く熱く、すぐに花火の色になり、寿命の終わりへ向けて暗く小さくなる
// 花火の火花の形と光り方の値は tune(tuning.h)。カーソルの軌跡は最初の版の値のまま
static ParticleDraw ParticleAt(const Particle& p, float flash, float brightness, const Tuning& tune) {
    const bool firework = p.burst != 0;
    const float drag = firework ? tune.sparkDrag : 0.035f;      // 1tick あたりの減速
    const float gravity = p.gravity;   // px/tick²
    float t = p.t;
    float travel = (1.0f - std::exp(-drag * t)) / drag;   // 速さ 1 で進む距離
    float life = std::clamp(t / p.life, 0.0f, 1.0f);

    ParticleDraw d;
    d.x = p.x0 + p.vx * travel;
    d.y = p.y0 + p.vy * travel + 0.5f * gravity * t * t;
    d.radius = p.size * (1.0f - 0.6f * life);
    d.alpha = std::pow(1.0f - life, 1.5f);
    if(p.burst != 0) {
        // 花火の火花は物理に合わせる: 熱い粒は冷えながら光を出すので、光の量は半減期で(指数的に)減る。
        // 寿命の終わりで光の量はおよそ 2% になり、最後の 1 割で燃え尽きて 0 になる(急に消えないよう、なめらかに)。
        // 目は明るさの比で感じるので、見た目には一定の速さで暗くなっていく
        const float kDecay = tune.sparkDecay, kBurnOut = tune.sparkBurnOut;
        float end = std::clamp((1.0f - life) / kBurnOut, 0.0f, 1.0f);
        d.alpha = std::exp(-kDecay * life) * end * end * (3.0f - 2.0f * end);
        d.alphaIsLight = true;
    }
    // 最初の 12tick(50ms)は白から色へ。色を見せる火花は、はじめから色のまま
    const float hotTicks = firework ? std::max(0.1f, tune.sparkHot) : 12.0f;
    float hot = p.tinted ? 0.0f : std::clamp(1.0f - t / hotTicks, 0.0f, 1.0f);
    d.halo = p.halo;
    d.firework = p.burst != 0;
    // 花火の火花は、時間とともに飛ぶ向き(いまの速度の向き。減速すると重力で下向きになる)へ細長くなる。
    // 長さを伸ばした分、幅は細くする(面積はおよそ保つ)ので、尾を引く鋭い光の筋に見える。
    // 粒は丸かった頃の半分の面積にし、そのぶん明るさを倍にする(光の総量は同じで、鋭く見える)
    if(d.firework) {
        const float kMaxStretch = tune.sparkStretch, kArea = tune.sparkArea;
        d.radius *= std::sqrt(kArea);
        float slow = std::exp(-drag * t);
        float dx = p.vx * slow, dy = p.vy * slow + gravity * t;
        if(dx * dx + dy * dy > 1e-8f) {
            d.angle = std::atan2(dy, dx) * 57.29578f;
            d.stretch = 1.0f + (kMaxStretch - 1.0f) * std::sqrt(life);
            d.thin = 1.0f / d.stretch;
        }
    }
    // HDR: 火花はふつう 1.8 倍の明るさで光る。生まれた直後の白く熱い玉は、明るさ peak から
    // ふつうの明るさへ移っていく。花火の peak は 1.2 × flash(flash は設定の倍率。既定 100% で 0.3。
    // 0 なら暗い所から明るくなる)。カーソルの軌跡(burst 0)は設定に関わらず、最初の版の 4.8 のまま
    float peak = p.burst != 0 ? 1.2f * flash : 4.8f;
    d.color = Lerp(Lerp(p.color, Rgb(255, 255, 255), p.whiten * (1.0f - life)), Rgb(255, 255, 255), hot);
    const float base = firework ? tune.sparkBase : 1.8f;
    d.intensity = p.glow * (base + (peak - base) * hot);
    if(p.burst != 0) d.intensity *= brightness / tune.sparkArea;   // 小さくした分、明るく   // 花火の明るさ(設定)。軌跡は変えない
    return d;
}

void VisualTerminal::CollectParticles(std::vector<ParticleDraw>& out) const {
    out.clear();
    out.reserve(particles_.size());
    for(const Particle& p : particles_) out.push_back(ParticleAt(p, config.sparkFlash, config.sparkBrightness, config.tune));
}

void VisualTerminal::CollectGlyphs(std::vector<GlyphDraw>& out) const {
    out.clear();
    out.reserve(glyphs_.size());
    auto add = [&](const VisualGlyph& g) {
        GlyphDraw d;
        d.ch = g.ch;
        d.cells = g.cells;
        d.look = LookOf(g);
        d.bold = g.bold;
        d.italic = g.italic;
        d.x = g.x + d.look.offsetX;
        d.y = g.y + d.look.offsetY;
        d.clipped = g.clipped;
        d.clipTop = g.clipTop;
        d.clipBottom = g.clipBottom;
        d.form = g.form;
        if(const AnimState& s = g.Anim(AnimKind::Ligature); s.active) {
            // つながるとき、くっつくまでは、つながる前の形で描く
            if(!s.split && s.t < config.ligature.MergeTicks()) d.form = s.prevForm;
            d.pivot = true;
            d.pivotX = s.fromX;
            d.pivotY = s.fromY;
        }
        // 切り抜きの範囲の外に出切った文字(スクロールで押し出されて流れ去る途中、滑り込む前)は描かない。
        // 大量の出力では、毎フレーム画面まるごとの行が押し出され、見えないまま何フレームも流れ続けるので、
        // 描く文字の数が見えている数の何倍にもなる。拡大の効果ではみ出すぶんは余白に見込む
        if(d.clipped) {
            const float h = (float)cell_.height;
            const float pad = h * std::max(0.0f, d.look.scale - 1.0f) + h * 0.25f;
            if(d.y + h + pad <= d.clipTop || d.y - pad >= d.clipBottom) return;
            // 範囲の中に収まり切っている文字は、切り抜かずに描く(文字ごとの切り抜きは重い。要るのは縁の行だけ)
            if(d.y - pad >= d.clipTop && d.y + h + pad <= d.clipBottom) d.clipped = false;
        }
        out.push_back(d);
    };
    // 消えていく文字を先に描き、そのあとに残っている文字・出現する文字を上に重ねる。
    // glyphs_ は unordered_map で、そのまま回すと順番が決まらず、同じ場所で消える文字と
    // 出現する文字が重なったとき(emacs の行の挿入など)、どちらが上になるかが毎回変わってちらつく
    for(const auto& kv : glyphs_)
        if(kv.second.Dying()) add(kv.second);
    for(const auto& kv : glyphs_)
        if(!kv.second.Dying()) add(kv.second);
}

#include "animation.h"

// ---------------------------------------------------------------------------
// 色の補助
// ---------------------------------------------------------------------------
static COLORREF Lerp(COLORREF a, COLORREF b, float t) {
    float m = std::clamp((1-t) * 4, 0.0f, 1.0f);
    t = std::clamp(t, 0.0f, 1.0f);
    auto mix = [t](int x, int y) { return (int)(x + (y - x) * t + 0.5f); };
    return RGB(mix(GetRValue(a), GetRValue(b))*m, mix(GetGValue(a), GetGValue(b))*m,
               mix(GetBValue(a), GetBValue(b))*m);
}

static COLORREF Rainbow(float degrees, float brightness) {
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
    return RGB((int)((80 + r * 175) * brightness), (int)((80 + g * 175) * brightness), (int)((80 + b * 175) * brightness));
}

// ---------------------------------------------------------------------------
// アニメーションの種別ごとの実装
//
// 1つの種別 = 「長さを答える関数」+「見た目を返す関数」。
//   duration: その効果が続く時間(tick)。0なら効果を始めない
//   look:     効果が始まってからの時間 t(tick)と、効果をかける前の見た目 base から、
//             拡大率・オフセット・色を返す
// 種別を足すときは、AnimKind に1つ足し、関数を2つ書いて kAnimations に1行足す。
// ---------------------------------------------------------------------------
struct Animation {
    const char* name;
    float (*duration)(const AnimationConfig&, const AnimState&);
    GlyphLook (*look)(float t, const AnimState&, const AnimationConfig&, const GlyphLook& base);
};

// 1文字の出現(キー入力): 大きく出て等倍へ戻り、そのあと虹色から元の色へ戻る
static float DurationTyped(const AnimationConfig& c, const AnimState&) {
    return std::max(c.typed.popTicks, c.typed.glowTicks);
}
static GlyphLook LookTyped(float t, const AnimState&, const AnimationConfig& c,
                           const GlyphLook& base) {
    const TypedConfig& p = c.typed;
    GlyphLook look = base;
    // 大きく出て等倍へ戻る
    if(t < p.popTicks)
        look.scale *= 1.0f + p.popScale * (1.0f - t / p.popTicks);
    // 拡大している間は元の色。等倍に戻ったあと、虹色から元の色へ線形に戻る
    if(t > p.popTicks && t < p.glowTicks) {
        float brightness = p.popTicks > 0 ? std::clamp(t / p.popTicks, 0.0f, 1.0f) : 1.0f;
        float glow = 1.0f - (t - p.popTicks) / (p.glowTicks - p.popTicks);
        look.color = Lerp(look.color, Rainbow(t * p.glowHueSpeed, brightness), glow);
    }
    return look;
}

// 1行の数文字の出現(補完、行の書き換えなど): 少しだけ大きく出て等倍へ戻る。光らない
static float DurationBurst(const AnimationConfig& c, const AnimState&) {
    return c.burst.popTicks;
}
static GlyphLook LookBurst(float t, const AnimState&, const AnimationConfig& c,
                           const GlyphLook& base) {
    const BurstConfig& p = c.burst;
    GlyphLook look = base;
    if(t < p.popTicks)
        look.scale *= 1.0f + p.popScale * (1.0f - t / p.popTicks);
    return look;
}

// 2行以上の出現(コマンドの出力など): 拡大も発光もせず、暗い所から元の色へ浮かび上がる
static float DurationBulk(const AnimationConfig& c, const AnimState&) {
    return c.bulk.fadeInTicks;
}
static GlyphLook LookBulk(float t, const AnimState&, const AnimationConfig& c,
                          const GlyphLook& base) {
    const BulkConfig& p = c.bulk;
    GlyphLook look = base;
    if(t < p.fadeInTicks)
        look.color = Lerp(look.color, kDefaultBg, 1.0f - t / p.fadeInTicks);
    return look;
}

// 再表示(代替画面からの復帰など): 入力ではないので、短く浮かび上がるだけ。
// 消えていく側の文字と重なって切り替わる
static float DurationReveal(const AnimationConfig& c, const AnimState&) {
    return c.reveal.fadeInTicks;
}
static GlyphLook LookReveal(float t, const AnimState&, const AnimationConfig& c,
                            const GlyphLook& base) {
    const RevealConfig& p = c.reveal;
    GlyphLook look = base;
    if(t < p.fadeInTicks)
        look.color = Lerp(look.color, kDefaultBg, 1.0f - t / p.fadeInTicks);
    return look;
}

AnimKind ClassifyAppear(int newGlyphs, int newRows) {
    if(newRows >= 2) return AnimKind::Bulk;
    if(newGlyphs <= 1) return AnimKind::Typed;
    return AnimKind::Burst;
}

// 移動: 開始時のずれ(fromX, fromY)から、指数減衰で 0 へ近づく。
// 4tick(60fpsの1フレーム)ごとに、残りのずれの follow の割合だけ縮む
static constexpr float kSnapPx = 0.3f;   // これより小さなずれは 0 とみなす
static float DurationMove(const AnimationConfig& c, const AnimState& s) {
    float d = std::max(std::fabs(s.fromX), std::fabs(s.fromY));
    if(!c.slideEnabled || c.follow >= 1.0f || d < kSnapPx) return 0.0f;
    return kTicksPerFrame60 * std::log(kSnapPx / d) / std::log(1.0f - c.follow);
}
static GlyphLook LookMove(float t, const AnimState& s, const AnimationConfig& c,
                          const GlyphLook& base) {
    GlyphLook look = base;
    if(t >= DurationMove(c, s)) return look;
    float remain = std::pow(1.0f - c.follow, t / kTicksPerFrame60);
    look.offsetX += s.fromX * remain;
    look.offsetY += s.fromY * remain;
    return look;
}

// 消去: 背景色へ溶ける(フェードアウト)
static float DurationVanish(const AnimationConfig& c, const AnimState&) {
    return c.fadeEnabled ? c.fadeTicks : 0.0f;
}
static GlyphLook LookVanish(float t, const AnimState&, const AnimationConfig& c,
                            const GlyphLook& base) {
    GlyphLook look = base;
    look.color = Lerp(look.color, kDefaultBg, t / c.fadeTicks);
    return look;
}

// AnimKind の順に並べる。見た目はこの順に重ねる
static const Animation kAnimations[kAnimKindCount] = {
    {"typed",  DurationTyped,  LookTyped},
    {"burst",  DurationBurst,  LookBurst},
    {"bulk",   DurationBulk,   LookBulk},
    {"reveal", DurationReveal, LookReveal},
    {"move",   DurationMove,   LookMove},
    {"vanish", DurationVanish, LookVanish},
};

GlyphLook AnimateGlyph(AnimKind kind, float t, const AnimState& state,
                       const AnimationConfig& config, const GlyphLook& base) {
    return kAnimations[(int)kind].look(t, state, config, base);
}

static float DurationOf(AnimKind kind, const AnimState& state, const AnimationConfig& c) {
    return kAnimations[(int)kind].duration(c, state);
}

// 種別を開始する。長さが 0 なら始めない。戻り値: 始めたか
static bool StartAnim(VisualGlyph& g, AnimKind kind, const AnimationConfig& c,
                      float fromX = 0, float fromY = 0) {
    AnimState s;
    s.active = true;
    s.fromX = fromX;
    s.fromY = fromY;
    if(DurationOf(kind, s, c) <= 0) {
        g.Anim(kind) = AnimState{};
        return false;
    }
    g.Anim(kind) = s;
    return true;
}

// ---------------------------------------------------------------------------
// FontCache
// ---------------------------------------------------------------------------
const FontCache::Entry& FontCache::Get(HDC dc, int size, FontKind kind) {
    int key = size * 4 + (int)kind;
    auto it = fonts_.find(key);
    if(it != fonts_.end()) return it->second;
    const wchar_t* face = kind == FontKind::Wide   ? kWideFontName
                        : kind == FontKind::Symbol ? kSymbolFontName
                                                   : kNarrowFontName;
    Entry entry;
    entry.font = CreateFontW(size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, face);
    HGDIOBJ old = SelectObject(dc, entry.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    entry.ascent = tm.tmAscent;
    SelectObject(dc, old);
    return fonts_.emplace(key, entry).first->second;
}

void FontCache::Clear() {
    for(auto& kv : fonts_) DeleteObject(kv.second.font);
    fonts_.clear();
}

// ---------------------------------------------------------------------------
// VisualTerminal
// ---------------------------------------------------------------------------
// グリフの見た目: 元の色・等倍・ずれ無しから始め、動いている種別を順に重ねる
GlyphLook VisualTerminal::LookOf(const VisualGlyph& g) const {
    GlyphLook look;
    look.color = g.fg;
    for(int k = 0; k < kAnimKindCount; ++k) {
        const AnimState& s = g.anims[k];
        if(s.active) look = AnimateGlyph((AnimKind)k, s.t, s, config, look);
    }
    return look;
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
        if((int)(g.y / kCellHeight) == cy) xs.push_back((int)(g.x / kCellWidth));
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
    float py = (float)(cy * kCellHeight);
    for(int i = 0; i < n; ++i) {
        // 新しい文字は、その場(カーソルの左)で出現する。滑らせない
        VisualGlyph fresh = states[oldCount + i];
        fresh.x = (float)((p + i) * kCellWidth);
        AssignState(screen.CellAt(p + i, cy).id, fresh, fresh.x, py);
    }
    for(int i = 0; i < oldCount; ++i)
        AssignState(screen.CellAt(p + n + i, cy).id, states[i], (float)((p + n + i) * kCellWidth), py);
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
            if((int)(g.y / kCellHeight) == cy && (int)(g.x / kCellWidth) == x) { found = kv.first; break; }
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
    float py = (float)(cy * kCellHeight);
    for(int x = cx; x <= e; ++x)
        AssignState(screen.CellAt(x, cy).id, states[x - cx + n], (float)(x * kCellWidth), py);
    for(int i = 0; i < n; ++i) {
        // 消える文字は、もとの位置で消える(滑らせない)
        VisualGlyph& g = glyphs_[gone[i]];
        g = states[i];
        g.seen = false;
    }
    ++stats.runShifts;
}

bool VisualTerminal::Tick(const TerminalScreen& screen, float dt) {
    for(auto& kv : glyphs_) kv.second.seen = false;
    stats = TickStats{};

    // 真実(格子)を走査し、GlyphId で表示状態を対応づける。
    // 初めて見るIDのうち、前回の Tick 以降に振られたものは「新しく書かれた」文字、
    // それより古いものは「前からあって、また見えた」文字(代替画面からの復帰など)
    std::vector<GlyphId> written;       // 新しく書かれた文字(種別は全部を数えてから決める)
    int writtenRows = 0, lastRow = -1;
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            if(cell.id == 0) continue;
            float px = (float)(x * kCellWidth);
            float py = (float)(y * kCellHeight);
            auto it = glyphs_.find(cell.id);
            if(it == glyphs_.end()) {
                VisualGlyph g;
                g.x = px;
                g.y = py;
                if(cell.id < seenNextId_) {
                    StartAnim(g, AnimKind::Reveal, config);
                    ++stats.revealed;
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
                StartAnim(g, AnimKind::Move, config, fromX, fromY);
                ++stats.moved;
            }
            VisualGlyph& g = it->second;
            g.ch = cell.ch;
            g.cells = (cell.width == 2) ? 2 : 1;
            g.fg = cell.fg;
            g.seen = true;
        }
    }
    seenNextId_ = screen.NextId();

    // 書き直しによる「ずれ」を移動として扱う。
    // ConPTY は行の途中への挿入・削除を、セルをずらす命令ではなく、行の残りの書き直しで送ってくる。
    // するとずれた文字は新しいIDになり、元の文字は消える。そこで、同じ更新の中で同じ行から消えた
    // 同じ文字(同じ色)を、移ったものとみなし、元の文字の状態を引き継いで滑らせる。
    //   * 行の編集だけが対象: 新しく書かれた文字が rewriteMaxRows 行以下のときだけ行う
    //     (大量の出力で、同じ文字どうしが勝手に横へ飛び交わないように)
    //   * 1つの行では、挿入・削除と同じく「全部が同じだけずれた」ものだけを対応づける。
    //     いちばん多くの文字が当てはまるずれを選び、それに合う文字だけを移動にする
    if(config.rewriteAsMove && !written.empty() && writtenRows <= config.rewriteMaxRows) {
        auto rowOf = [](const VisualGlyph& g) { return (int)(g.y / kCellHeight); };
        auto same = [](const VisualGlyph& a, const VisualGlyph& b) {
            return a.ch == b.ch && a.fg == b.fg && a.cells == b.cells;
        };
        // この更新で消えた文字(行ごと)
        std::unordered_map<int, std::vector<GlyphId>> vanishedByRow;
        for(auto& kv : glyphs_) {
            const VisualGlyph& g = kv.second;
            if(!g.seen && !g.Dying()) vanishedByRow[rowOf(g)].push_back(kv.first);
        }
        if(!vanishedByRow.empty()) {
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
                    // ずれ(px)ごとの票数。いちばん多いずれを採る(同数なら小さいずれ)
                    std::unordered_map<int, int> votes;
                    for(size_t k = i; k < end; ++k) {
                        const VisualGlyph& g = glyphs_[written[k]];
                        for(GlyphId o : olds) {
                            const VisualGlyph& og = glyphs_[o];
                            if(same(og, g) && og.x != g.x) ++votes[(int)(og.x - g.x)];
                        }
                    }
                    int shift = 0, best = 0;
                    for(auto& v : votes) {
                        if(v.second > best || (v.second == best && std::abs(v.first) < std::abs(shift))) {
                            shift = v.first;
                            best = v.second;
                        }
                    }
                    if(best > 0) {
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

    // 新しく書かれた文字の量で、出現の種別を決める(1文字 / 1行の数文字 / 2行以上)
    AnimKind appear = ClassifyAppear((int)written.size(), writtenRows);
    for(GlyphId id : written) StartAnim(glyphs_[id], appear, config);
    stats.written = (int)written.size();
    stats.writtenRows = writtenRows;
    if(!written.empty()) stats.appear = appear;

    // 同じ文字の並びの中での挿入・削除を、カーソルの位置で起きたように見せる
    if(config.runEditAtCursor) {
        ShiftRunInsert(screen, written);
        ShiftRunDelete(screen);
    }

    bool animating = false;
    for(auto it = glyphs_.begin(); it != glyphs_.end();) {
        VisualGlyph& g = it->second;
        if(!g.seen && !g.Dying()) {
            // 格子から消えた: 今見えている位置で止め、ほかの効果をやめて消去へ
            GlyphLook now = LookOf(g);
            g.x += now.offsetX;
            g.y += now.offsetY;
            for(AnimState& s : g.anims) s = AnimState{};
            ++stats.vanished;
            if(!StartAnim(g, AnimKind::Vanish, config)) {
                it = glyphs_.erase(it);
                continue;
            }
        }
        // 時間を進め、終わった種別を外す。消去が終わったグリフは捨てる
        bool erase = false;
        for(int k = 0; k < kAnimKindCount; ++k) {
            AnimState& s = g.anims[k];
            if(!s.active) continue;
            s.t += dt;
            if(s.t >= DurationOf((AnimKind)k, s, config)) {
                s = AnimState{};
                if((AnimKind)k == AnimKind::Vanish) erase = true;
            } else {
                animating = true;
            }
        }
        if(erase) {
            it = glyphs_.erase(it);
            continue;
        }
        ++it;
    }

    // カーソル: 表示中の位置だけを見て、同じ位置に落ち着いたら目標にする
    if(screen.CursorVisible()) {
        hidden_ = 0;
        if(screen.CursorX() != candCol_ || screen.CursorY() != candRow_) {
            candCol_ = screen.CursorX();
            candRow_ = screen.CursorY();
            candAge_ = 0;
        } else {
            candAge_ += dt;
        }
        if((candCol_ != targetCol_ || candRow_ != targetRow_) &&
           candAge_ >= config.cursorSettleTicks) {
            targetCol_ = candCol_;
            targetRow_ = candRow_;
        }
        if(candCol_ != targetCol_ || candRow_ != targetRow_) animating = true;  // 待機中も時間を進める
    } else {
        hidden_ += dt;   // 非表示の間は目標を動かさない
        if(hidden_ < config.cursorHideGraceTicks) animating = true;
    }
    cursorDrawn_ = screen.CursorVisible() || hidden_ < config.cursorHideGraceTicks;

    // カーソルも滑らかに追従(dt に依存しない指数減衰: 4tickあたり config.follow)
    float cx = (float)(targetCol_ * kCellWidth);
    float cy = (float)(targetRow_ * kCellHeight);
    float cursorFollow = (config.cursorSmooth && config.slideEnabled)
        ? 1.0f - std::pow(1.0f - config.follow, dt / kTicksPerFrame60)
        : 1.0f;
    cursorX_ += (cx - cursorX_) * cursorFollow;
    cursorY_ += (cy - cursorY_) * cursorFollow;
    if(std::fabs(cx - cursorX_) < 0.3f) cursorX_ = cx;
    if(std::fabs(cy - cursorY_) < 0.3f) cursorY_ = cy;
    if(cursorX_ != cx || cursorY_ != cy) animating = true;

    return animating;
}

void VisualTerminal::Draw(HDC dc, const RECT& client, const TerminalScreen& screen,
                          FontCache& fonts, const Selection& selection) {
    HBRUSH background = CreateSolidBrush(kDefaultBg);
    FillRect(dc, &client, background);
    DeleteObject(background);

    // セル背景(静的)
    SetBkMode(dc, OPAQUE);
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            bool selected = selection.ContainsCell(screen, x, y);
            if(cell.bg == kDefaultBg && !selected) continue;
            RECT r{x * kCellWidth, y * kCellHeight,
                   (x + 1) * kCellWidth, (y + 1) * kCellHeight};
            SetBkColor(dc, selected ? kSelectionBg : cell.bg);
            ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
        }
    }

    // グリフ: ベースラインと水平中心を固定し、拡大時は上方向へ膨らむ
    SetBkMode(dc, TRANSPARENT);
    SetTextAlign(dc, TA_BASELINE | TA_CENTER);
    const int baseAscent = fonts.Get(dc, kFontHeight).ascent;
    for(const auto& kv : glyphs_) {
        const VisualGlyph& g = kv.second;
        GlyphLook style = LookOf(g);
        float gx = g.x + style.offsetX;
        float gy = g.y + style.offsetY;

        // 全角は2セル幅に収まる専用フォントで描く。ベースラインは半角と共通
        bool wide = g.cells == 2;
        FontKind kind = !wide ? FontKind::Narrow
                      : (g.ch >= 0x1F000 || (g.ch >= 0x2190 && g.ch < 0x2C00)) ? FontKind::Symbol
                      : FontKind::Wide;
        int size = (int)((wide ? kWideFontHeight : kFontHeight) * style.scale + 0.5f);
        float addascent = kFontHeight * (style.scale - 1.0f) / 4;
        SelectObject(dc, fonts.Get(dc, size, kind).font);
        SetTextColor(dc, style.color);

        wchar_t text[2];
        int length = ToUtf16(g.ch, text);
        ExtTextOutW(dc, (int)(gx + g.cells * kCellWidth * 0.5f + 0.5f),
            (int)(gy + baseAscent + 0.5f + addascent), 0, nullptr, text, length, nullptr);
    }

    // カーソル(ビーム)
    if(!cursorDrawn_) return;
    HBRUSH cursorBrush = CreateSolidBrush(RGB(220, 220, 240));
    int cx = (int)(cursorX_ + 0.5f), cy = (int)(cursorY_ + 0.5f);
    RECT cursor{cx, cy + 2, cx + 2, cy + kCellHeight - 2};
    FillRect(dc, &cursor, cursorBrush);
    DeleteObject(cursorBrush);
}

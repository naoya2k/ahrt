// SPDX-License-Identifier: Apache-2.0
// screen_test.cpp — コアロジック(画面の内容、全角・UTF-8 など)をウィンドウ無しで検証する
//   ビルドと実行:  make test(プロジェクトの直下で)
#include "../src/screen.h"
#include "../src/vt_parser.h"
#include "../src/animation.h"
#include "../src/ime.h"
#include "../src/keys.h"
#include "../src/app.h"
#include "../src/recorder.h"
#include "../src/cast.h"
#include "../src/keywords.h"
#include <cstdio>
#include <set>

static int failures = 0;

// テストの VisualTerminal は既定のセル(8×22)のまま使う
static const int kCellWidth = CellMetrics{}.width;
static const int kCellHeight = CellMetrics{}.height;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if(!(cond)) {                                                        \
            std::printf("  FAIL line %d: %s\n", __LINE__, #cond);             \
            ++failures;                                                      \
        }                                                                    \
    } while(0)

struct Term {
    TerminalScreen screen;
    VtParser parser{screen};
    Utf8Decoder utf8;

    void Feed(const std::string& bytes) {
        std::vector<char32_t> text;
        utf8.Feed(bytes, text);
        parser.Feed(text);
    }
    const TerminalCell& At(int x, int y = 0) const { return screen.CellAt(x, y); }

    // 先頭から n セルを「文字(幅)」の形で表示。後続セルは '_'、空白は '.'
    void Dump(int n, int y = 0) const {
        std::printf("  row%d:", y);
        for(int x = 0; x < n; ++x) {
            const TerminalCell& c = At(x, y);
            if(c.width == 0) std::printf(" _");
            else if(c.ch == U' ') std::printf(" .");
            else std::printf(" %s", ToUtf8(c.ch).c_str());
        }
        std::printf("\n");
    }
};

// 全角の不変条件: 先頭(幅2)の右は必ず後続(幅0)で、後続の左は必ず先頭
static bool Consistent(const Term& t) {
    for(int y = 0; y < t.screen.Rows(); ++y) {
        for(int x = 0; x < t.screen.Columns(); ++x) {
            const TerminalCell& c = t.At(x, y);
            if(c.width == 2) {
                if(x + 1 >= t.screen.Columns() || t.At(x + 1, y).width != 0) return false;
                if(c.id == 0) return false;
            }
            if(c.width == 0) {
                if(x == 0 || t.At(x - 1, y).width != 2) return false;
                if(c.id != 0) return false;
            }
        }
    }
    return true;
}

static void Test(const char* name) { std::printf("[%s]\n", name); }

// 既定のシェルは OS の層(win32/settings_store.cpp)が決める。テストでは使わない
const wchar_t* AppSettings::DefaultShell() { return L""; }
const wchar_t* AppSettings::DefaultFont() { return L"Consolas"; }
const wchar_t* AppSettings::DefaultWideFont() { return L"MS Gothic"; }

// シェルへ送ったバイトを溜めるだけの疑似端末(App のテスト用)
struct RecordingPty : Pty {
    std::string sent;
    void Write(const std::string& bytes) override { sent += bytes; }
    void Resize(int, int) override {}
};

// App に端末の出力を流し込む(Display なしで使える所だけをテストする)
// 何も描かない Display(App の、描画を呼ぶ道すじを試すため)
struct NullDisplay : Display {
    void Draw(const TerminalScreen&, const VisualTerminal&, const Selection&) override {}
    void WaitForFrame() override {}
    void ExpectChange() override {}
    void SetTimeScale(float) override {}
    bool CompositionAnimating() const override { return false; }
    bool ExposureAdapting() const override { return false; }
    void SetComposition(const CompositionView&) override {}
    void SetImeOn(bool) override {}
    bool ImeOn() const override { return false; }
    bool SetCellMetrics(const CellMetrics&) override { return false; }
    void SetLook(const DisplayLook&) override {}
    void InkCenter(char32_t, int, float& cx, float& cy) override { cx = cy = 0; }
    int Palette(char32_t, Color*, int) override { return 0; }
    DisplayStats Stats() const override { return {}; }
};

static void FeedApp(App& app, const std::string& bytes) {
    std::vector<char32_t> text;
    Utf8Decoder utf8;
    utf8.Feed(bytes, text);
    app.parser.Feed(text);
}
int main() {
    Test("CharWidth");
    CHECK(CharWidth(U'a') == 1);
    CHECK(CharWidth(U'あ') == 2);
    CHECK(CharWidth(U'漢') == 2);
    CHECK(CharWidth(U'ｱ') == 1);           // 半角カナ
    CHECK(CharWidth(U'　') == 2);          // 全角スペース
    CHECK(CharWidth(U'Ａ') == 2);          // 全角英字
    CHECK(CharWidth(U'─') == 1);           // 曖昧幅は半角
    CHECK(CharWidth(0x3099) == 0);         // 結合濁点
    CHECK(CharWidth(0x20BB7) == 2);        // 𠮷
    CHECK(CharWidth(0x1F600) == 2);        // 😀
    // 絵文字の領域は East Asian Width に従う(ConPTY・wcwidth と同じ)。文字の形が既定のものは半角
    CHECK(CharWidth(0x1F525) == 2);        // 🔥
    CHECK(CharWidth(0x1F389) == 2);        // 🎉
    CHECK(CharWidth(0x1F56F) == 1);        // 🕯
    CHECK(CharWidth(0x1F321) == 1);        // 🌡
    CHECK(CharWidth(0x1F5A5) == 1);        // 🖥
    CHECK(CharWidth(0x1F5A4) == 2);        // 🖤
    CHECK(CharWidth(0x1F6E0) == 1);        // 🛠
    CHECK(CharWidth(0x1F004) == 2);        // 🀄
    CHECK(CharWidth(0x1F170) == 1);        // 🅰
    CHECK(CharWidth(0x1F947) == 2);        // 🥇
    CHECK(CharWidth(0x1FAE0) == 2);        // 🫠
    CHECK(CharWidth(0x3248) == 1);         // ㉈(曖昧幅)
    CHECK(CharWidth(0x200D) == 0);         // ZWJ
    CHECK(CharWidth(0x1160) == 0);         // ハングルの字母の中声
    CHECK(CharWidth(0x00AD) == 1);         // ソフトハイフン
    CHECK(CharWidth(0x1F1EF) == 1);        // 国旗を作る文字(Unicode では N)
    // ConPTY の規則: 幅 0 の文字が無く、国旗を作る文字は 2。ほかは Unicode と同じ
    CHECK(CharWidth(0x301, WidthRule::ConPty) == 1);
    CHECK(CharWidth(0x200D, WidthRule::ConPty) == 1);
    CHECK(CharWidth(0xFE0F, WidthRule::ConPty) == 1);
    CHECK(CharWidth(0x3099, WidthRule::ConPty) == 2);    // 結合濁点(East Asian Width は W)
    CHECK(CharWidth(0x1F1EF, WidthRule::ConPty) == 2);
    CHECK(CharWidth(0x1F56F, WidthRule::ConPty) == 1);
    CHECK(CharWidth(U'あ', WidthRule::ConPty) == 2);
    CHECK(IsDefaultIgnorable(0x200D) && IsDefaultIgnorable(0xFE0F) && IsDefaultIgnorable(0xE0020));
    CHECK(!IsDefaultIgnorable(0x301) && !IsDefaultIgnorable(U'a') && !IsDefaultIgnorable(0x1F1EF));

    Test("文字の幅の規則: 画面と記録");
    {
        // ConPTY は e + ◌́ を 2 桁に置いて、そのまま送ってくる。続く文字を ConPTY と同じ桁に置く
        Term c;
        c.screen.SetWidthRule(WidthRule::ConPty);
        c.Feed("Ae\xcc\x81" "B\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5" "C");
        CHECK(c.At(3).ch == U'B' && c.At(8).ch == U'C');
        c.screen.Reset();   // リセットでは変えない
        CHECK(c.screen.GetWidthRule() == WidthRule::ConPty);
        // Unicode の規則: 結合文字は前の文字に重なる(いまは読み捨て)、国旗の文字は 1 桁
        Term u;
        u.Feed("Ae\xcc\x81" "B\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5" "C");
        CHECK(u.At(2).ch == U'B' && u.At(5).ch == U'C');
        // 記録の規則: 書いてあればそれ、AHRT の古い記録("cell" だけ)は ConPty、ほかは Unicode
        auto rule = [](const char* text) {
            Cast cast;
            std::string error;
            ParseCast(text, cast, error);
            return CastWidthRule(cast);
        };
        const char* head = "{\"version\": 2, \"width\": 80, \"height\": 24}\n";
        CHECK(rule((std::string(head) + "[0.1, \"ahrt\", \"cell 8x19\"]\n").c_str()) == WidthRule::ConPty);
        CHECK(rule((std::string(head) + "[0.1, \"ahrt\", \"widths unicode\"]\n[0.1, \"ahrt\", \"cell 8x19\"]\n").c_str()) == WidthRule::Unicode);
        CHECK(rule((std::string(head) + "[0.1, \"o\", \"hi\"]\n").c_str()) == WidthRule::Unicode);
    }

    Test("Utf8Decoder: 分割入力と不正入力");
    {
        Utf8Decoder d;
        std::vector<char32_t> out;
        std::string s = "あ";               // E3 81 82
        d.Feed(s.substr(0, 1), out);
        CHECK(out.empty());
        d.Feed(s.substr(1), out);
        CHECK(out.size() == 1 && out[0] == U'あ');
        out.clear();
        d.Feed(std::string("\xF0\xA0\xAE\xB7", 4), out);   // 𠮷
        CHECK(out.size() == 1 && out[0] == 0x20BB7);
        out.clear();
        d.Feed(std::string("\xE3\x41", 2), out);           // 途中で壊れた列
        CHECK(out.size() == 2 && out[0] == 0xFFFD && out[1] == U'A');
        out.clear();
        d.Feed(std::string("\xC0\x80\xFF", 3), out);       // 過長表現・不正バイト
        CHECK(!out.empty() && out[0] == 0xFFFD);
    }

    Test("LFは列を変えない(emacsの行番号が消える不具合)");
    {
        Term t;
        t.Feed("ab\ncd");              // LFのみ: 下の行の同じ列(2)から続く
        CHECK(t.At(0, 0).ch == U'a' && t.At(1, 0).ch == U'b');
        CHECK(t.At(2, 1).ch == U'c' && t.At(3, 1).ch == U'd');
        CHECK(t.At(0, 1).ch == U' ');
        t.Feed("\r\nef");              // CR+LF: 行頭から
        CHECK(t.At(0, 2).ch == U'e');
        // 最右列の自動折り返しは、従来どおり行頭へ戻る
        Term u;
        u.Feed(std::string(kColumns, 'x'));
        u.Feed("y");
        CHECK(u.At(0, 1).ch == U'y');
        // 位置指定のあとLFで下へ、同じ列に書く(ConPTYの更新パターン)
        Term v;
        v.Feed("\x1b[4;5H\x0a↵");
        CHECK(v.At(4, 4).ch == U'↵');
    }

    Test("カーソルの表示状態(CSI ? 25 h/l)");
    {
        Term t;
        CHECK(t.screen.CursorVisible());
        t.Feed("\x1b[?25l");
        CHECK(!t.screen.CursorVisible());
        t.Feed("\x1b[?12l");                 // 25を含まない → 変わらない
        CHECK(!t.screen.CursorVisible());
        t.Feed("\x1b[?12;25h");              // 複数指定の中に25
        CHECK(t.screen.CursorVisible());
        t.Feed("\x1b[>25l");                 // '?' 以外の接頭辞は無視
        CHECK(t.screen.CursorVisible());
        t.Feed("\x1b[25l");                  // 接頭辞なし(別の意味) も無視
        CHECK(t.screen.CursorVisible());
    }

    Test("カーソルアニメ: 一瞬だけ飛ぶ位置は無視し、非表示中は動かさない");
    {
        Term t;
        VisualTerminal v;
        int x = -1, y = -1;
        v.Tick(t.screen, 4);
        v.CursorPixel(x, y);
        CHECK(x == 0 && y == 0);

        // モードラインへ一瞬だけ飛んで(1フレーム)、すぐ戻る → 目標は動かない
        t.Feed("\x1b[31;37H");
        v.Tick(t.screen, 4);
        t.Feed("\x1b[5;5H");
        v.Tick(t.screen, 4);
        v.CursorPixel(x, y);
        CHECK(x == 0 && y == 0);

        // 同じ位置に居続ければ、10tick経過後に目標になる
        for(int i = 0; i < 4; ++i) v.Tick(t.screen, 4);
        v.CursorPixel(x, y);
        CHECK(x == 4 * kCellWidth && y == 4 * kCellHeight);

        // 非表示の間は、動いても目標を更新しない
        t.Feed("\x1b[?25l\x1b[20;20H");
        for(int i = 0; i < 6; ++i) v.Tick(t.screen, 4);
        v.CursorPixel(x, y);
        CHECK(x == 4 * kCellWidth && y == 4 * kCellHeight);

        // 表示に戻して落ち着けば、新しい位置へ
        t.Feed("\x1b[?25h");
        for(int i = 0; i < 6; ++i) v.Tick(t.screen, 4);
        v.CursorPixel(x, y);
        CHECK(x == 19 * kCellWidth && y == 19 * kCellHeight);
    }

    Test("カーソルアニメ: 設定0なら即座に追従");
    {
        Term t;
        VisualTerminal v;
        v.config.cursorSettleTicks = 0;
        v.Tick(t.screen, 4);
        t.Feed("\x1b[10;10H");
        v.Tick(t.screen, 4);
        int x, y;
        v.CursorPixel(x, y);
        CHECK(x == 9 * kCellWidth && y == 9 * kCellHeight);
    }

    Test("カーソルアニメ: フレームの間に動いて戻ったら、落ち着いたことにしない");
    {
        Term t;
        VisualTerminal v;
        v.config.cursorSettleTicks = 10;
        v.Tick(t.screen, 20);
        v.Tick(t.screen, 20);   // (1,1) に落ち着く
        // モードラインへ寄って、そこで1フレーム見られる
        t.Feed("\x1b[24;1H");
        v.Tick(t.screen, 20);
        // 次のフレームまでに本文へ戻り、またモードラインへ寄った(見える位置は前のフレームと同じ)
        t.Feed("\x1b[1;1H\x1b[24;1H");
        v.Tick(t.screen, 20);
        int x, y;
        v.CursorPixel(x, y);
        CHECK(x == 0 && y == 0);   // モードラインには落ち着かない
        // 本当に止まったら落ち着く
        v.Tick(t.screen, 20);
        v.Tick(t.screen, 200);
        v.CursorPixel(x, y);
        CHECK(y == 23 * kCellHeight);
    }

    Test("セルの大きさ: 設定したセルで位置が決まる");
    {
        Term t;
        VisualTerminal v;
        CellMetrics cell;
        cell.width = 11;
        cell.height = 27;
        v.SetCellMetrics(cell);
        v.config.cursorSettleTicks = 0;
        t.Feed("AB\x1b[3;7H");
        v.Tick(t.screen, 4);
        int x, y;
        v.CursorPixel(x, y);
        CHECK(x == 6 * 11 && y == 2 * 27);
        std::vector<GlyphDraw> glyphs;
        v.CollectGlyphs(glyphs);
        bool placed = false;
        for(const GlyphDraw& d : glyphs)
            if(d.ch == U'B' && std::fabs(d.x - 11) < 1e-3f && std::fabs(d.y) < 1e-3f) placed = true;
        CHECK(placed);
    }

    Test("出現の効果の強さ: 0 なら色も明るさも変わらない(1 なら変わる)");
    {
        // 打った1文字・数文字・複数行の出現を、強さ 0 と 1 で比べる
        auto run = [](float strength, const char* text) {
            Term t;
            VisualTerminal v;
            v.config.appearStrength = strength;
            v.Tick(t.screen, 4);
            t.Feed(text);
            bool changed = false;
            std::vector<GlyphDraw> list;
            for(int i = 0; i < 200; ++i) {
                v.Tick(t.screen, 4);
                v.CollectGlyphs(list);
                for(const GlyphDraw& d : list)
                    if(d.look.color != kDefaultFg || d.look.intensity != 1.0f) changed = true;
            }
            return changed;
        };
        for(const char* text : {"a", "abcd", "abc\r\ndef\r\nghi"}) {
            CHECK(!run(0.0f, text));
            CHECK(run(1.0f, text));
        }
    }

    Test("ページ送り: 前のページと同じ文字が同じセルに来ても、押し出された文字を引き継がず滑り込む");
    {
        // od -tx1z | less のページ送り: 行の多くが「00」で、アドレスも上の桁は変わらない。
        // 押し出された文字(y はスクロールの前のまま)を、同じセルの色の付け直しとして引き継ぐと、
        // そこだけ滑らずに止まって見える
        Term t;
        VisualTerminal v;
        auto line = [](int i) {
            char b[64];
            snprintf(b, sizeof b, "%07o 00 00 %02x 00", i * 16, i & 0xff);
            return std::string(b);
        };
        for(int i = 0; i < kRows; ++i) t.Feed((i ? "\r\n" : "") + line(i));
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 効果を終わらせる
        for(int i = kRows; i < kRows * 2 - 1; ++i) t.Feed("\r\n" + line(i));   // 1ページ(kRows-1 行)送る
        v.Tick(t.screen, 4);
        CHECK(v.stats.scrollDelta == -(kRows - 1));
        CHECK(v.stats.restyled == 0 && v.stats.recolored == 0);
        int still = 0;
        for(int row = 1; row < kRows; ++row)
            for(int col : {0, 1, 8, 9, 14, 15}) {   // アドレスの上の桁と「00」
                const VisualGlyph* g = v.Find(t.At(col, row).id);
                if(!g || !g->Anim(AnimKind::Move).active || !g->clipped) ++still;
            }
        CHECK(still == 0);
    }

    Test("画面を消して描き直す(emacs の C-l): 偶然同じセルに来た同じ文字だけが止まらない");
    {
        // 端末の emacs の C-l は、画面を消してから、ずらした中身を描き直す。行の頭の「// 」のように、
        // 偶然前と同じ文字が同じセルに来ても、行の大半は新しい文字なので、色の付け直しとはみなさない
        Term t;
        VisualTerminal v;
        // 2種類の行を交互に(一意な行が無いので、スクロールの推定は効かない)。3行ずらすと全部の行が入れ替わる
        auto line = [](int i) { return "// " + std::string(8, (char)('a' + (i + 30) % 2)); };
        auto draw = [&](int shift) {
            std::string s = "\x1b[2J\x1b[H";
            for(int r = 0; r < kRows; ++r) s += (r ? "\r\n" : "") + line(r - shift);
            t.Feed(s);
        };
        draw(0);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 効果を終わらせる
        draw(3);                                              // 3行下へずらして描き直す
        v.Tick(t.screen, 4);
        CHECK(v.stats.restyled == 0 && v.stats.recolored == 0);
        const VisualGlyph* slash = v.Find(t.At(0, 10).id);
        const VisualGlyph* letter = v.Find(t.At(5, 10).id);
        CHECK(slash && letter && slash->bornTick == v.TickCount() && letter->bornTick == v.TickCount());
        CHECK(slash->born == letter->born);
    }

    // アニメーションのテストは、見た目の値(何倍に拡大するか、何色か、何 tick か)を確かめない。
    // 見た目は手で調整していくので、値を確かめるテストは調整のたびに壊れる。代わりに、
    //   * 種別ごとの関数の「約束」(終わったら base のまま、いつか終わる、終わったら戻らない など)
    //   * 文字がどの種別で現れたか(VisualGlyph::born)と、どの更新で現れたか(bornTick)
    //   * 移動・消去が起きたか
    // を確かめる。
    Test("アニメ種別の関数の約束: 終わったら base のまま、いつか終わり、終わったら戻らない");
    {
        AnimationConfig c;
        GlyphLook base;
        base.color = Rgb(200, 200, 200);
        auto sameLook = [](const GlyphLook& a, const GlyphLook& b) {
            return a.scale == b.scale && a.offsetX == b.offsetX && a.offsetY == b.offsetY &&
                   a.color == b.color;
        };
        AnimState moving;
        moving.fromX = -100;
        moving.fromY = 40;
        for(int k = 0; k < kAnimKindCount; ++k) {
            AnimKind kind = (AnimKind)k;
            const AnimState& s = (kind == AnimKind::Move) ? moving : AnimState{};
            bool restarted = false, everFinished = false, sane = true, restIsBase = true;
            for(float t = 0; t <= 2400; t += 0.5f) {   // 10秒まで
                GlyphLook out;
                bool running = AnimateGlyph(kind, t, s, c, base, out);
                if(!std::isfinite(out.scale) || out.scale <= 0 || out.scale > 10 ||
                   !std::isfinite(out.offsetX) || !std::isfinite(out.offsetY)) sane = false;
                if(!running) {
                    everFinished = true;
                    if(!sameLook(out, base)) restIsBase = false;
                } else if(everFinished) {
                    restarted = true;   // 一度終わったのに、また動き出した
                }
            }
            if(!sane || !everFinished || !restIsBase || restarted) std::printf("  種別 %d\n", k);
            CHECK(sane);
            CHECK(everFinished);   // 10秒以内に終わる
            CHECK(restIsBase);
            CHECK(!restarted);
        }

        // 移動は仕組み(見た目ではない): t=0 で開始時のずれから始まり、ずれは小さくなっていく
        GlyphLook m0;
        CHECK(AnimateGlyph(AnimKind::Move, 0, moving, c, base, m0));
        CHECK(std::fabs(m0.offsetX + 100) < 1e-3f && std::fabs(m0.offsetY - 40) < 1e-3f);
        float last = 1e9f;
        bool shrinking = true;
        for(float t = 0; t <= 240; t += 1) {
            GlyphLook out;
            AnimateGlyph(AnimKind::Move, t, moving, c, base, out);
            float d = std::fabs(out.offsetX) + std::fabs(out.offsetY);
            if(d > last + 1e-4f) shrinking = false;
            last = d;
        }
        CHECK(shrinking);

        // 分類: 1文字 / 1行の数文字 / 2行以上
        CHECK(ClassifyAppear(1, 1) == AnimKind::Typed);
        CHECK(ClassifyAppear(5, 1) == AnimKind::Burst);
        CHECK(ClassifyAppear(80, 1) == AnimKind::Burst);
        // 2行以上でも、行が続いていて30文字以内なら数文字の扱い
        CHECK(ClassifyAppear(30, 2, true) == AnimKind::Burst);
        CHECK(ClassifyAppear(31, 2, true) == AnimKind::Bulk);
        CHECK(ClassifyAppear(5, 2, false) == AnimKind::Bulk);   // 間に空いた行がある
    }

    Test("出現の種別: 1回の更新で出た量で分かれ、代替画面からの復帰は再表示になる");
    {
        Term t;
        VisualTerminal v;
        // どの種別で現れたか(効果が終わっていても残る)
        auto bornOf = [&](int x, int y) {
            const VisualGlyph* g = v.Find(t.At(x, y).id);
            return g ? g->born : AnimKind::Count;
        };
        t.Feed("a");
        v.Tick(t.screen, 4);
        CHECK(bornOf(0, 0) == AnimKind::Typed);
        t.Feed("bcd");
        v.Tick(t.screen, 4);
        CHECK(bornOf(1, 0) == AnimKind::Burst && bornOf(3, 0) == AnimKind::Burst);
        CHECK(bornOf(0, 0) == AnimKind::Typed);              // 前からの文字は変わらない
        t.Feed("\r\nxy\r\nz");                               // 2行でも、続いていて30文字以内なら数文字
        v.Tick(t.screen, 4);
        CHECK(bornOf(0, 1) == AnimKind::Burst && bornOf(0, 2) == AnimKind::Burst);
        t.Feed("\r\n" + std::string(20, 'p') + "\r\n" + std::string(20, 'q'));   // 40文字 → 2行以上
        v.Tick(t.screen, 4);
        CHECK(bornOf(0, 3) == AnimKind::Bulk && bornOf(0, 4) == AnimKind::Burst);   // 最後のカーソルの行だけは数文字
        t.Feed("\x1b[3;2H");                                 // カーソルを3行目の z の右へ戻す
        t.Feed("あ");                                        // 全角1文字も1文字
        v.Tick(t.screen, 4);
        CHECK(bornOf(1, 2) == AnimKind::Typed);

        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);  // 効果を終わらせる
        GlyphId a = t.At(0, 0).id;
        t.Feed("\x1b[?1049h\x1b[HALT");
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);  // 主画面の文字は消え終わる
        CHECK(v.Find(a) == nullptr);
        t.Feed("\x1b[?1049l");
        v.Tick(t.screen, 4);
        CHECK(t.At(0, 0).id == a && v.Find(a) != nullptr);
        CHECK(bornOf(0, 0) == AnimKind::Reveal && bornOf(0, 1) == AnimKind::Reveal);
        CHECK(v.stats.revealed > 0 && v.stats.written == 0);
        // 復帰と同じ更新で書かれた文字は、新しい文字として扱う
        t.Feed("\x1b[?1049h\x1b[?1049lQ");
        v.Tick(t.screen, 4);
        CHECK(t.At(3, 2).ch == U'Q' && bornOf(3, 2) == AnimKind::Typed);
    }

    Test("SGR: 太字・斜体・下線の形と色(コロンの下位の値も)。下線は空白のセルにも付く");
    {
        Term t;
        t.Feed("\x1b[1;3;4mA \x1b[22;23;24mB\x1b[4:3mC\x1b[4:0mD\x1b[21mE\x1b[24m"
               "\x1b[4;58;5;196mF\x1b[58:2::1:2:3mG\x1b[59mH\x1b[38:2::10:20:30mI\x1b[0mJ\x1b[4:5;38;2;7;8;9mK");
        CHECK(t.At(0, 0).ch == U'A' && t.At(0, 0).bold && t.At(0, 0).italic && t.At(0, 0).underline == kUnderlineSingle);
        CHECK(t.At(1, 0).ch == U' ' && t.At(1, 0).underline == kUnderlineSingle);   // 空白にも
        CHECK(t.At(2, 0).ch == U'B' && !t.At(2, 0).bold && !t.At(2, 0).italic && t.At(2, 0).underline == kUnderlineNone);
        CHECK(t.At(3, 0).ch == U'C' && t.At(3, 0).underline == kUnderlineCurly);     // 4:3 の「3m」を文字にしない
        CHECK(t.At(4, 0).ch == U'D' && t.At(4, 0).underline == kUnderlineNone);
        CHECK(t.At(5, 0).ch == U'E' && t.At(5, 0).underline == kUnderlineDouble);
        CHECK(t.At(6, 0).ch == U'F' && t.At(6, 0).underlineColored && t.At(6, 0).underlineColor == Rgb(255, 0, 0));
        CHECK(t.At(7, 0).ch == U'G' && t.At(7, 0).underlineColor == Rgb(1, 2, 3));
        CHECK(t.At(8, 0).ch == U'H' && !t.At(8, 0).underlineColored);
        CHECK(t.At(9, 0).ch == U'I' && t.At(9, 0).fg == Rgb(10, 20, 30));
        CHECK(t.At(10, 0).ch == U'J' && t.At(10, 0).underline == kUnderlineNone && t.At(10, 0).fg == kDefaultFg);
        CHECK(t.At(11, 0).ch == U'K' && t.At(11, 0).underline == kUnderlineDashed && t.At(11, 0).fg == Rgb(7, 8, 9));
        // 太字を明るい色で表すとき: 基本の8色だけが明るい8色になる
        CHECK(TerminalScreen::BrightOf(Rgb(205, 49, 49)) == Rgb(241, 76, 76));
        CHECK(TerminalScreen::BrightOf(Rgb(1, 2, 3)) == Rgb(1, 2, 3));
    }

    Test("色の付け直し: 同じセルの同じ文字が色だけ変わったら出現ではない。打ち終えたキーワードだけ光る");
    {
        Term t;
        VisualTerminal v;
        auto glyph = [&](int x, int y) { return v.Find(t.At(x, y).id); };
        auto bornNow = [&](int x, int y, AnimKind k) {
            const VisualGlyph* g = glyph(x, y);
            return g && g->born == k && g->bornTick == v.TickCount();
        };
        t.Feed("int x;\r\nin");
        v.Tick(t.screen, 4);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 効果を終わらせる
        // シンタックスハイライト: 「int」をキーワードの色で書き直す(ID は新しくなる)
        GlyphId before = t.At(0, 0).id;
        t.Feed("\x1b[1;1H\x1b[34mint\x1b[0m");
        CHECK(t.At(0, 0).id != before);
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 3 && v.stats.written == 0 && v.stats.ligatureSparks == 0);
        CHECK(v.stats.appear == AnimKind::Recolor);
        CHECK(bornNow(0, 0, AnimKind::Recolor) && bornNow(2, 0, AnimKind::Recolor));
        CHECK(glyph(0, 0)->Anim(AnimKind::Recolor).active && !glyph(0, 0)->Anim(AnimKind::Burst).active);
        CHECK(!glyph(0, 0)->Anim(AnimKind::Move).active);    // その場で色が変わるだけ
        CHECK(v.Find(before) == nullptr);                    // 古い文字は消えずに引き継がれた(フェードしない)
        CHECK(v.stats.vanished == 0);
        // 波のように左から: 右の文字ほど遅く始まる
        CHECK(glyph(0, 0)->Anim(AnimKind::Recolor).t > glyph(2, 0)->Anim(AnimKind::Recolor).t);

        // 背景色だけの変化(現在行の強調など): 効果なし
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[1;5H\x1b[44mx;\x1b[0m");
        v.Tick(t.screen, 4);
        CHECK(v.stats.restyled == 2 && v.stats.recolored == 0 && v.stats.written == 0 && v.stats.ligatureSparks == 0);
        CHECK(!bornNow(4, 0, AnimKind::Recolor) && !glyph(4, 0)->Anim(AnimKind::Recolor).active);

        // 「in」に「t」を打ったら「int」がキーワードの色になった: i と n は色の付け直し、t だけがキー入力
        t.Feed("\x1b[2;1H\x1b[34mint\x1b[0m");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 2 && v.stats.written == 1);
        CHECK(bornNow(0, 1, AnimKind::Recolor) && bornNow(1, 1, AnimKind::Recolor) && bornNow(2, 1, AnimKind::Typed));
        CHECK(v.stats.fireworks == 1);                       // キー入力の花火だけ

        // キーワードの後に1文字(空白)はさんでも、打ち終えたキーワードとして光る
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[3;1Hreturn");
        v.Tick(t.screen, 4);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[3;1H\x1b[35mreturn\x1b[0m ");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 6 && v.stats.keywords == 6 && bornNow(0, 2, AnimKind::Recolor));

        // キーワードでない単語の色の付け直し(関数名など): 色だけ変わり、効果はつけない
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[1;5H\x1b[33mx\x1b[0m");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 1 && v.stats.keywords == 0 && v.stats.written == 0);
        CHECK(!bornNow(4, 0, AnimKind::Recolor) && !glyph(4, 0)->Anim(AnimKind::Recolor).active);
        CHECK(glyph(4, 0)->fg != glyph(5, 0)->fg);              // 色は新しい色になっている

        // キーワードでも、カーソルから離れた所の色の付け直し(構文が崩れて戻ったなど): 効果なし
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[1;1H\x1b[32mint\x1b[0m\x1b[5;10H");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 3 && v.stats.keywords == 0 && !glyph(0, 0)->Anim(AnimKind::Recolor).active);

        // 表のカーソルの行の強調(csvi など): 行全体の色が変わる。カーソルの左にキーワードがあっても光らない
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[4;1Habc if def");
        v.Tick(t.screen, 4);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[4;1H\x1b[36mabc if def\x1b[0m\x1b[4;7H");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 8 && v.stats.keywords == 0 && !glyph(4, 3)->Anim(AnimKind::Recolor).active);

        // 別の文字に書き換わったら、ふつうの出現
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        t.Feed("\x1b[1;1Hfoo");
        v.Tick(t.screen, 4);
        CHECK(v.stats.recolored == 0 && v.stats.written == 3 && bornNow(0, 0, AnimKind::Burst));
    }

    Test("打った文字の虹色を切る(typedRainbow)と、追加のキーワード(extraKeywords)");
    {
        CHECK((ParseKeywords(L" TODO, sudo\tapt-get ,,sudo x 日本 FIXME") ==
               std::vector<std::string>{"TODO", "sudo", "apt-get", "FIXME"}));   // 重なり・1文字・ASCII 以外は飛ばす
        CHECK(ParseKeywords(L"").empty());

        AnimationConfig c;
        GlyphLook base, out;
        base.color = Rgb(200, 200, 200);
        const float t = c.typed.popTicks + 10;
        AnimState plain, key;
        key.keyword = true;
        CHECK(AnimateGlyph(AnimKind::Typed, t, plain, c, base, out) && out.color != base.color);
        const float rainbowLight = out.intensity;
        c.typedRainbow = false;
        CHECK(AnimateGlyph(AnimKind::Typed, t, plain, c, base, out) && out.color == base.color);
        CHECK(out.intensity > 1.0f && out.intensity < rainbowLight);   // 自分の色のまま、控えめに光る
        CHECK(AnimateGlyph(AnimKind::Typed, 0, plain, c, base, out) && out.scale > 1.5f);   // 拡大は変わらない
        CHECK(AnimateGlyph(AnimKind::Typed, t, key, c, base, out) && out.color != base.color);   // キーワードの文字は虹色

        // s を1文字ずつ打ち、最後の更新で虹色に光らせた文字の数を返す(最後の1文字は Typed のまま虹色になる)
        auto type = [](Term& d, VisualTerminal& w, const std::string& s) {
            for(char ch : s) {
                d.Feed(std::string(1, ch));
                w.Tick(d.screen, 4);
            }
            return w.stats.keywords;
        };
        Term d;
        VisualTerminal w;
        w.config.typedRainbow = false;
        w.config.extraKeywords = {"sudo", "apt-get", "get"};
        d.Feed("$ ");
        w.Tick(d.screen, 4);
        CHECK(type(d, w, "sud") == 0);
        CHECK(!w.Find(d.At(4, 0).id)->Anim(AnimKind::Typed).keyword);
        CHECK(type(d, w, "o") == 3);   // 色が付かなくても、打ち終えた瞬間に s u d が光る
        CHECK(w.Find(d.At(2, 0).id)->Anim(AnimKind::Recolor).active);
        CHECK(w.Find(d.At(5, 0).id)->Anim(AnimKind::Typed).keyword && w.stats.fireworks == 1);
        CHECK(type(d, w, " ") == 0);          // 続けて空白を打っても、もう一度は光らない
        CHECK(type(d, w, "apt-get") == 6);    // 記号入り。get も当てはまるが、長いほう
        CHECK(type(d, w, " xsudo") == 0);     // もっと長い単語の途中
        CHECK(type(d, w, " su") == 0);
        d.Feed("do ");                        // 補完が残りと空白をまとめて足した
        w.Tick(d.screen, 4);
        CHECK(w.stats.keywords == 2 && w.Find(d.At(0, 0).id) != nullptr);
        d.Feed("\r\nls\r\nsudo\r\n$ sudo");   // 複数行の出力では光らない
        w.Tick(d.screen, 4);
        CHECK(w.stats.keywords == 0);
        // 一覧に無ければ光らない
        w.config.extraKeywords.clear();
        CHECK(type(d, w, " sudo") == 0);

        // エディタが色を付けたキーワード: typedRainbow が false でも、最後に打った文字まで虹色
        Term e;
        VisualTerminal u;
        u.config.typedRainbow = false;
        type(e, u, "in");
        e.Feed("\r\x1b[34mint\x1b[0m");
        u.Tick(e.screen, 4);
        CHECK(u.stats.keywords == 2 && u.Find(e.At(2, 0).id)->Anim(AnimKind::Typed).keyword);
    }

    Test("効果ごとの入・切: 花火、レンズフレア、文字出現効果。切っても強さの値は残る");
    {
        struct LookDisplay : NullDisplay {
            DisplayLook look;
            void SetLook(const DisplayLook& l) override { look = l; }
        } display;
        App app;
        app.display = &display;
        auto type = [&](const char* s) {   // 1文字打って、出した花火の数を返す
            FeedApp(app, s);
            app.visual.Tick(app.screen, 4);
            return app.visual.stats.fireworks;
        };
        app.ApplySettings();
        CHECK(display.look.flareIntensity > 0 && app.visual.config.appearStrength == 1.0f && app.visual.config.typed.popScale > 0);
        CHECK(type("a") == 1);
        app.settings.sparksEnabled = app.settings.flareEnabled = app.settings.appearEnabled = false;
        app.ApplySettings();
        CHECK(display.look.flareIntensity == 0 && app.visual.config.appearStrength == 0 && app.visual.config.typed.popScale == 0);
        CHECK(type("b") == 0);
        const VisualGlyph* g = app.visual.Find(app.screen.CellAt(1, 0).id);
        GlyphLook base, out;
        AnimateGlyph(AnimKind::Typed, 0, AnimState{}, app.visual.config, base, out);
        CHECK(g && out.scale == 1.0f);   // 拡大しない
        CHECK(app.settings.sparkBrightness == 100 && app.settings.flareStrength == 100 && app.settings.appearStrength == 100);
        // 合字も同じ設定に従う: 文字出現効果を切れば、離れず、ふくらまず、光らない(効果が始まらない)
        AnimState lig;
        lig.spread = 4.0f;
        CHECK(!AnimateGlyph(AnimKind::Ligature, 0, lig, app.visual.config, base, out));
        CHECK(app.visual.config.ligature.MergeTicks() == 0);
        lig.split = true;
        CHECK(!AnimateGlyph(AnimKind::Ligature, 0, lig, app.visual.config, base, out));
        // 打った文字を虹色にしなければ、合字も自分の色のまま光る
        app.settings.appearEnabled = true;
        app.settings.typedRainbow = false;
        app.ApplySettings();
        CHECK(app.visual.config.ligature.rainbow == 0 && app.visual.config.ligature.glowTicks > 0);
        app.settings.typedRainbow = true;
        app.ApplySettings();
        CHECK(app.visual.config.ligature.rainbow > 0 && app.visual.config.ligature.MergeTicks() > 0);
        app.settings.sparksEnabled = app.settings.flareEnabled = app.settings.appearEnabled = true;
        app.ApplySettings();
        CHECK(display.look.flareIntensity > 0 && type("c") == 1);
    }

    Test("2行以上の出現(Bulk): 既定の光り方と、bulk.* で光らないようにできること");
    {
        AnimationConfig c;
        GlyphLook base, out;
        base.color = Rgb(200, 40, 40);
        auto at = [&](float t) { return AnimateGlyph(AnimKind::Bulk, t, AnimState{}, c, base, out); };
        CHECK(at(0) && out.color == Rgb(255, 255, 255) && out.intensity == 3.0f && out.scale == 1.0f);   // 真っ白で 3 倍
        CHECK(at(20) && out.color == Rgb(255, 255, 255) && std::fabs(out.intensity - 2.0f) < 1e-4f);
        CHECK(at(80) && out.color != Rgb(255, 255, 255) && out.color != base.color && out.intensity == 1.0f);
        CHECK(!at(120));
        c.bulk.intensity = 0;   // 白くはなるが、明るくはならない
        CHECK(at(0) && out.color == Rgb(255, 255, 255) && out.intensity == 1.0f);
        c.bulk.white = 0;       // 何もしない: 初めから元の色
        CHECK(!at(0) && out.color == base.color && out.intensity == 1.0f);
        c.bulk.intensity = 2;   // 元の色のまま光る
        CHECK(at(0) && out.color == base.color && out.intensity == 3.0f);
        c.bulk.holdTicks = c.bulk.fadeTicks = 0;
        CHECK(!at(0));
    }

    Test("調整の値: 既定の値は今までの値と同じ。[tuning] と描き方の節の重ね方、ms の直し方、範囲、一覧の書き漏れ");
    {
        auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        // 既定の値は、AnimationConfig にもともと入っていた値(tick)と同じ
        const Tuning d;
        const AnimationConfig c;
        CHECK(near(d.typedPop, c.typed.popTicks) && near(d.typedPopScale, c.typed.popScale) &&
              near(d.typedGlow, c.typed.glowTicks) && near(d.typedHueSpeed, c.typed.glowHueSpeed));
        CHECK(near(d.burstFlash, c.burst.flashTicks) && near(d.burstFlashIntensity, c.burst.flashIntensity) &&
              near(d.burstStartDelay, c.burst.startDelayTicks));
        CHECK(near(d.recolorHold, c.recolor.holdTicks) && near(d.recolorFade, c.recolor.fadeTicks) &&
              near(d.recolorHueSpeed, c.recolor.hueSpeed));
        CHECK(near(d.bulkHold, c.bulk.holdTicks) && near(d.bulkFade, c.bulk.fadeTicks) &&
              near(d.bulkIntensity, c.bulk.intensity) && near(d.bulkWhite, c.bulk.white) && near(d.revealFadeIn, c.reveal.fadeInTicks) &&
              near(d.eraseFade, c.fadeTicks) && near(d.follow, c.follow) &&
              near(d.cursorSettle, c.cursorSettleTicks) && near(d.cursorHideGrace, c.cursorHideGraceTicks));
        CHECK(near(d.ligaturePop, c.ligature.popTicks) && near(d.ligaturePopScale, c.ligature.popScale) &&
              near(d.ligatureGlow, c.ligature.glowTicks) && near(d.ligatureHueSpeed, c.ligature.hueSpeed) &&
              near(d.ligatureIntensity, c.ligature.glowIntensity) && near(d.ligatureSparks, (float)c.ligature.sparks) &&
              near(d.ligatureRainbow, c.ligature.rainbow) && near(d.ligatureSeparate, c.ligature.separate) &&
              near(d.ligatureHold, c.ligature.holdTicks) && near(d.ligatureHoldScale, c.ligature.holdScale) && near(d.ligatureSnap, c.ligature.snapTicks));
        CHECK(near(d.ligatureSplitPopScale, c.ligature.split.popScale) && near(d.ligatureSplitGlow, c.ligature.split.glowTicks) &&
              near(d.ligatureSplitIntensity, c.ligature.split.glowIntensity) &&
              near(d.ligatureSplitRainbow, c.ligature.split.rainbow) &&
              near(d.ligatureSplitSparks, (float)c.ligature.split.sparks) &&
              near(d.ligatureSplitSeparate, c.ligature.split.separate) && near(d.ligatureSplitSettle, c.ligature.split.settleTicks));
        CHECK(near(d.sparkLifeMin, 50) && near(d.sparkLifeRange, 40) && near(d.sparkHot, 12) && near(d.sparkInterval, 12));
        CHECK(d.burstStartDelay == 30.0f);   // ms から直しても、tick の値がちょうどになる(丸めの誤差で時刻がずれない)
        // 重ね方: 既定 → [tuning] → いまの描き方の節
        TuningValues v;
        CHECK(near(ResolveTuning(v, true).sparkHalo, 1.3f) && near(ResolveTuning(v, false).sparkHalo, 1.0f));
        v.common["spark.decay"] = 5;
        v.linear["spark.decay"] = 6;
        CHECK(near(ResolveTuning(v, true).sparkDecay, 6) && near(ResolveTuning(v, false).sparkDecay, 5));
        v.common["burst.startDelayMs"] = 250;   // ms で書いて tick になる
        CHECK(near(ResolveTuning(v, true).burstStartDelay, 60));
        v.srgb["ghost.fill"] = 7;               // 範囲(0〜1)の外は端にそろえる
        CHECK(near(ResolveTuning(v, false).ghostFill, 1) && near(ResolveTuning(v, true).ghostFill, 0.8f));
        // キーは重ならず、どれも doc/TUNING.md の一覧に載っている
        std::set<std::string> keys;
        for(const TuningEntry& e : TuningEntries()) keys.insert(e.key);
        CHECK(keys.size() == TuningEntries().size());
        std::string doc;
        if(FILE* f = std::fopen("doc/TUNING.md", "rb")) {
            char buffer[4096];
            size_t n;
            while((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) doc.append(buffer, n);
            std::fclose(f);
        }
        CHECK(!doc.empty());
        for(const std::string& key : keys) {
            if(doc.find("`" + key + "`") == std::string::npos) {
                std::printf("  doc/TUNING.md に無いキー: %s\n", key.c_str());
                CHECK(false);
            }
        }
    }

    Test("花火: 明るさ 0 なら火花を作らない(描くものも、動かし続けるものも無い)");
    {
        Term t;
        VisualTerminal v;
        v.config.sparkBrightness = 0;
        t.Feed("a");
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks == 0 && v.ParticleCount() == 0);
    }

    Test("合字: 2行以上の書き直し(emacs のページ送り)で、残った文字の形が変わっても光らない");
    {
        Term t;
        VisualTerminal v;
        v.shapeRun = [&](const char32_t* text, int n, int, uint16_t* forms) {
            for(int i = 0; i < n; ++i) forms[i] = 0;
            for(int i = 0; i + 1 < n; ++i)
                if(text[i] == U'-' && text[i + 1] == U'>') { forms[i] = 200; forms[i + 1] = 201; }
        };
        t.Feed("a-\r\n\r\nb-");
        v.Tick(t.screen, 4);
        v.Tick(t.screen, 4);
        // 離れた2行を同じ更新で書き直す(bulk)。残った「-」の形は変わるが、合字の出来事にはしない
        t.Feed("\x1b[1;3H>\x1b[3;3H>");
        v.Tick(t.screen, 4);
        const VisualGlyph* minus = v.Find(t.screen.CellAt(1, 0).id);
        CHECK(minus && minus->form == 200 && !minus->Anim(AnimKind::Ligature).active);
        CHECK(v.stats.ligatures == 0 && v.seamsX.empty());
    }

    Test("合字: 形が変わった合字は全体の真ん中を支点に光る。初めて出た合字・同じ形のままの文字は光らない");
    {
        Term t;
        VisualTerminal v;
        int calls = 0;
        // 「->」の「-」を 200、「>」を 201 の形にするフォントのつもり
        v.shapeRun = [&](const char32_t* text, int n, int, uint16_t* forms) {
            ++calls;
            for(int i = 0; i < n; ++i) forms[i] = 0;
            for(int i = 0; i + 1 < n; ++i)
                if(text[i] == U'-' && text[i + 1] == U'>') { forms[i] = 200; forms[i + 1] = 201; }
        };
        auto at = [&](int col, int row) { return v.Find(t.screen.CellAt(col, row).id); };
        t.Feed("a-");
        v.Tick(t.screen, 4);
        CHECK(at(1, 0) && at(1, 0)->form == 0 && v.stats.ligatures == 0);
        t.Feed(">");
        v.Tick(t.screen, 4);
        const VisualGlyph* minus = at(1, 0);
        const VisualGlyph* arrow = at(2, 0);
        CHECK(minus && minus->form == 200 && arrow && arrow->form == 201);
        CHECK(v.stats.ligatures == 1);
        // 合字をつないだ「>」は、打った文字の効果(ふくらみ・花火)をしない。ふくらむのはくっつく瞬間の1回だけ
        CHECK(v.stats.ligatureQuietTyped == 1 && !arrow->Anim(AnimKind::Typed).active && v.ParticleCount() == 0);
        // 火花は「-」と「>」の継ぎ目(「-」のセルの右端)から
        CHECK(v.seamsX.size() == 1 && std::fabs(v.seamsX[0] - 2 * kCellWidth) < 1e-3f);
        // 火花は、文字が合体する瞬間(ふくらみ終わり)まで待つので、まだ出ていない
        CHECK(v.stats.ligatureSplits == 0 && !minus->Anim(AnimKind::Ligature).split && v.stats.ligatureSparks == 0);
        // 「-」も「>」も光り、支点は「->」の真ん中(「-」のセルの右端、「>」のセルの左端)。「a」は光らない
        CHECK(minus->Anim(AnimKind::Ligature).active && arrow->Anim(AnimKind::Ligature).active);
        CHECK(!at(0, 0)->Anim(AnimKind::Ligature).active);
        CHECK(std::fabs(minus->Anim(AnimKind::Ligature).fromX - kCellWidth) < 1e-3f);
        CHECK(std::fabs(arrow->Anim(AnimKind::Ligature).fromX - 0.0f) < 1e-3f);
        // くっつくまでは、つながる前の形(その文字だけのときの形 0)で、支点つきで描く
        std::vector<GlyphDraw> list;
        v.CollectGlyphs(list);
        bool pivoted = false;
        for(const GlyphDraw& d : list)
            if(d.ch == U'-' && d.form == 0 && d.pivot) pivoted = true;
        CHECK(pivoted);
        // 待つ間は「-」が左へ、「>」が右へ離れていて、形はつながる前のまま、火花はまだ出ない
        const float hold = v.config.ligature.holdTicks, merge = v.config.ligature.MergeTicks();
        auto offsets = [&](float& minusDx, float& arrowDx, int& minusForm) {
            v.CollectGlyphs(list);
            for(const GlyphDraw& d : list) {
                if(d.ch == U'-') { minusDx = d.x - 1 * kCellWidth; minusForm = d.form; }
                if(d.ch == U'>') arrowDx = d.x - 2 * kCellWidth;
            }
        };
        float minusDx = 0, arrowDx = 0;
        int minusForm = -1;
        v.Tick(t.screen, hold * 0.5f);
        offsets(minusDx, arrowDx, minusForm);
        CHECK(minusDx < -0.5f && arrowDx > 0.5f && minusForm == 0 && v.stats.ligatureSparks == 0);
        // 寄せ終わってくっついた瞬間に、つながった形に変わり、継ぎ目から火花が出る
        v.Tick(t.screen, merge - hold * 0.5f);
        offsets(minusDx, arrowDx, minusForm);
        CHECK(std::fabs(minusDx) < 1e-3f && std::fabs(arrowDx) < 1e-3f && minusForm == 200 && v.stats.ligatureSparks == 1);
        // 待つ間はふくらまず、光らない。寄せながらふくらみ、くっついた瞬間がいちばん大きく、そこから光り始める
        {
            GlyphLook base, out;
            base.color = Rgb(200, 200, 200);
            const float peak = 1.0f + v.config.ligature.popScale;
            const float held = 1.0f + v.config.ligature.holdScale;
            AnimateGlyph(AnimKind::Ligature, 0.0f, minus->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(std::fabs(out.scale - held) < 1e-3f && out.intensity == 1.0f);   // 打った瞬間から少し大きい
            AnimateGlyph(AnimKind::Ligature, hold - 1, minus->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(std::fabs(out.scale - held) < 1e-3f && out.intensity == 1.0f);
            AnimateGlyph(AnimKind::Ligature, merge - 1, minus->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(out.scale > held && out.scale < peak && out.intensity == 1.0f);
            AnimateGlyph(AnimKind::Ligature, merge, minus->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(std::fabs(out.scale - peak) < 1e-3f && out.intensity > 1.0f);
            AnimateGlyph(AnimKind::Ligature, merge + 4, minus->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(out.scale > 1.0f && out.scale < peak);
            // 虹色は、合字の全体で同じ色(「-」と「>」が同じ時刻に同じ色)
            GlyphLook outArrow;
            AnimateGlyph(AnimKind::Ligature, merge + 4, arrow->Anim(AnimKind::Ligature), v.config, base, outArrow);
            CHECK(out.color == outArrow.color && !(out.color == base.color));
        }        // 何も変わらない更新では、並べ直さず(覚えた結果を使い)、光らせない
        int before = calls;
        v.Tick(t.screen, 4);
        CHECK(calls == before && v.stats.ligatures == 0);
        // 合字が崩れた(「>」を消した)ら、残った「-」も形が戻って光る
        t.Feed("\b\x1b[K");
        v.Tick(t.screen, 4);
        CHECK(at(1, 0) && at(1, 0)->form == 0 && v.stats.ligatures == 1);
        // 継ぎ目は、消えた「>」のいた側(「-」の右端)。切れたので、控えめな光(既定では虹色も火花も無し)
        CHECK(v.seamsX.size() == 1 && std::fabs(v.seamsX[0] - 2 * kCellWidth) < 1e-3f);
        CHECK(v.stats.ligatureSplits == 1 && at(1, 0)->Anim(AnimKind::Ligature).split);
        {
            GlyphLook base, out;
            base.color = Rgb(200, 200, 200);
            AnimateGlyph(AnimKind::Ligature, 10.0f, at(1, 0)->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(out.color == base.color && out.intensity > 1.0f);   // 文字の色のまま光る
        }
        // 「->」の間に空白を入れて分けると、空白の真ん中から(「-」「>」の両方が光っても、継ぎ目は1つ)
        t.Feed(">");
        v.Tick(t.screen, 4);
        CHECK(v.stats.ligatures == 1 && v.seamsX.size() == 1);
        t.Feed("\b\x1b[@ ");   // 「>」の前に1文字分あけて、空白を書く(「a- >」)
        v.Tick(t.screen, 4);
        CHECK(at(1, 0)->form == 0 && at(3, 0)->form == 0);
        CHECK(v.stats.ligatures == 2 && v.stats.ligatureSplits == 2 && v.seamsX.size() == 1 &&
              std::fabs(v.seamsX[0] - 2.5f * kCellWidth) < 1e-3f);
        // 切れたときは、火花を出した瞬間に離れ(「-」は左、「>」は右)、settleTicks でもとの位置へ戻る
        {
            GlyphLook base, out;
            const float settle = v.config.ligature.split.settleTicks;
            AnimateGlyph(AnimKind::Ligature, 0.0f, at(1, 0)->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(out.offsetX < -0.5f);
            AnimateGlyph(AnimKind::Ligature, 0.0f, at(3, 0)->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(out.offsetX > 0.5f);
            AnimateGlyph(AnimKind::Ligature, settle, at(3, 0)->Anim(AnimKind::Ligature), v.config, base, out);
            CHECK(std::fabs(out.offsetX) < 1e-3f);
        }
        // 空白を消してつなぎ直すと、また継ぎ目から
        t.Feed("\b\x1b[P");
        v.Tick(t.screen, 4);
        CHECK(at(1, 0)->form == 200 && v.seamsX.size() == 1 && std::fabs(v.seamsX[0] - 2 * kCellWidth) < 1e-3f);

        // 長い合字(「----」)の端に1文字足したら、合字の全体の真ん中ではなく、足した継ぎ目を支点にふくらむ。
        // 離すときは、継ぎ目より左のセルが左へ、右のセルが右へ
        {
            Term tr;
            VisualTerminal vr;
            vr.shapeRun = [&](const char32_t* text, int n, int, uint16_t* forms) {
                for(int i = 0; i < n; ++i) forms[i] = 0;
                for(int i = 0; i < n;) {
                    int e = i;
                    while(e < n && text[e] == U'-') ++e;
                    if(e - i >= 2)
                        for(int k = i; k < e; ++k) forms[k] = (uint16_t)(k == i ? 500 : (k == e - 1 ? 502 : 501));
                    i = (e > i) ? e : i + 1;
                }
            };
            tr.Feed("a----");
            vr.Tick(tr.screen, 4);
            tr.Feed("-");
            vr.Tick(tr.screen, 4);
            CHECK(vr.stats.ligatures == 1 && vr.seamsX.size() == 1 && std::fabs(vr.seamsX[0] - 5 * kCellWidth) < 1e-3f);
            int animated = 0;
            bool pivotAtSeam = true, sides = true;
            for(int col = 1; col <= 5; ++col) {
                const VisualGlyph* g = vr.Find(tr.screen.CellAt(col, 0).id);
                if(!g || !g->Anim(AnimKind::Ligature).active) continue;
                ++animated;
                const AnimState& s = g->Anim(AnimKind::Ligature);
                if(std::fabs(col * kCellWidth + s.fromX - 5 * kCellWidth) > 1e-3f) pivotAtSeam = false;
                if(col <= 4 ? !(s.spread < 0) : !(s.spread > 0)) sides = false;
            }
            CHECK(animated >= 2 && pivotAtSeam && sides);
        }

        // 隣り合う別々の合字(「==」と「__」)は、1つの合字として扱わない。
        // 並びを境目で切って並べ直しても形が変わらなければ、つながっていない
        {
            Term tj;
            VisualTerminal vj;
            vj.shapeRun = [&](const char32_t* text, int n, int, uint16_t* forms) {
                for(int i = 0; i < n; ++i) forms[i] = 0;
                for(int i = 0; i + 1 < n; ++i) {
                    if(text[i] == U'=' && text[i + 1] == U'=' && !forms[i]) { forms[i] = 300; forms[i + 1] = 301; ++i; }
                    else if(text[i] == U'_' && text[i + 1] == U'_' && !forms[i]) { forms[i] = 400; forms[i + 1] = 401; ++i; }
                }
            };
            auto atj = [&](int col) { return vj.Find(tj.screen.CellAt(col, 0).id); };
            tj.Feed("x==_");
            vj.Tick(tj.screen, 4);
            tj.Feed("_");
            vj.Tick(tj.screen, 4);
            CHECK(atj(1)->form == 300 && atj(3)->form == 400 && atj(4)->form == 401);
            CHECK(vj.stats.ligatures == 1 && !atj(1)->Anim(AnimKind::Ligature).active &&
                  !atj(2)->Anim(AnimKind::Ligature).active);
            CHECK(atj(3)->Anim(AnimKind::Ligature).active &&
                  std::fabs(atj(3)->Anim(AnimKind::Ligature).fromX - kCellWidth) < 1e-3f);   // 支点は「__」の真ん中
            CHECK(vj.seamsX.size() == 1 && std::fabs(vj.seamsX[0] - 4 * kCellWidth) < 1e-3f);

            // 「==」の手前に文字を入れて行を書き直すと、2つの「=」のどちらが動いたかが入れ替わることがある。
            // 形の組の集まりは同じなので、光らせない
            Term tk;
            VisualTerminal vk;
            vk.shapeRun = vj.shapeRun;
            tk.Feed("x ==");
            vk.Tick(tk.screen, 4);
            tk.Feed("\b\ba==");   // 「=」の上から「a==」と書き直す(readline の挿入と同じ)
            vk.Tick(tk.screen, 4);
            CHECK(vk.Find(tk.screen.CellAt(3, 0).id)->form == 300 && vk.Find(tk.screen.CellAt(4, 0).id)->form == 301);
            CHECK(vk.stats.ligatures == 0 && vk.seamsX.empty());
        }

        // カーソル: 合字の途中(2文字の間)では細い縦棒、合字の先頭・後ろ・合字の境目ではブロック
        for(int effects = 0; effects < 2; ++effects) {
            Term tc;
            VisualTerminal vc;
            vc.shapeRun = v.shapeRun;
            if(!effects) {   // 合字の効果を全部切っても、形は同じように変わる
                LigatureConfig& lc = vc.config.ligature;
                lc.popScale = lc.split.popScale = lc.glowIntensity = lc.split.glowIntensity = 0;
                lc.rainbow = lc.split.rainbow = 0;
                lc.sparks = lc.split.sparks = 0;
            }
            auto barAt = [&](const char* move) {
                tc.Feed(move);
                for(int i = 0; i < 200; ++i) vc.Tick(tc.screen, 4);
                return vc.CursorBar();
            };
            CHECK(barAt("a->b") == 0.0f);
            CHECK(barAt("\x1b[1;2H") == 0.0f && vc.CursorDrawWidth() == (float)kCellWidth);   // 「-」の上(合字の先頭)
            tc.Feed("\x1b[1;3H");                                                              // 「-」と「>」の間
            vc.Tick(tc.screen, 4);
            CHECK(vc.GhostAlpha() < 1.0f);              // 1回動いただけなら、影は出さない(形の変化を隠すので)
            float last = 0.0f, longest = 0.0f;
            int between = 0;                            // 縦棒へは、何コマもかけて、戻らずに変わる
            for(int i = 0; i < 60; ++i) {
                vc.Tick(tc.screen, 4);
                CHECK(vc.CursorBar() >= last && vc.GhostAlpha() < 1.0f);
                last = vc.CursorBar();
                longest = std::max(longest, vc.CursorStretch());
                if(last > 0.0f && last < 1.0f) ++between;
            }
            CHECK(last == 1.0f && between >= 6);
            CHECK(longest > 5.0f && vc.CursorStretch() == 0.0f);   // いったん伸びて、静止時の長さに戻る
            CHECK(vc.CursorDrawWidth() == vc.CursorBarWidth());
            CHECK(vc.CursorDrawWidth() == vc.CursorBarWidth() && vc.CursorDrawWidth() < kCellWidth * 0.5f);
            CHECK(std::fabs(vc.CursorDrawLeft() + vc.CursorDrawWidth() * 0.5f - 2 * kCellWidth) <= 1.0f);
            CHECK(barAt("\x1b[1;4H") == 0.0f);          // 「b」の上(合字の後ろ)
            // 離れた所から来るときは、落ち着くのを待つ。その間も動き続けていれば影が出て、合字の途中では縦棒になる
            barAt("\x1b[1;12H");
            tc.Feed("\x1b[1;11H");
            vc.Tick(tc.screen, 4);
            tc.Feed("\x1b[1;3H");
            vc.Tick(tc.screen, 4);
            CHECK(vc.GhostAlpha() == 1.0f && vc.GhostBar());
        }
        // カーソル: 縦棒の居る合字に空白を打って切ったら、離れる動きの間は縦棒のまま。済んだらブロックへ戻る
        {
            Term ts;
            VisualTerminal vs;
            vs.shapeRun = [](const char32_t* text, int n, int, uint16_t* forms) {
                auto dash = [&](int i) { return i >= 0 && i < n && text[i] == U'-'; };
                for(int i = 0; i < n; ++i)
                    forms[i] = dash(i) ? (dash(i - 1) && dash(i + 1) ? 501 : dash(i + 1) ? 500 : dash(i - 1) ? 502 : 0) : 0;
            };
            ts.Feed("------\x1b[1;4H");
            for(int i = 0; i < 200; ++i) vs.Tick(ts.screen, 4);
            CHECK(vs.CursorBar() == 1.0f);
            ts.Feed(" ---\b\b\b");   // 真ん中に空白を入れる(readline の挿入と同じ)
            const int hold = (int)(vs.config.ligature.split.glowTicks / 4);
            for(int i = 0; i < hold; ++i) {
                vs.Tick(ts.screen, 4);
                if(i == 0) {
                    CHECK(vs.stats.ligatureSplits > 0);
                    // 分かれた左右とも、切れた扱い(同じ文字の取り違えで、つながったと判定しない)
                    for(int col : {0, 1, 2, 4, 5, 6}) {
                        const AnimState& a = vs.Find(ts.screen.CellAt(col, 0).id)->Anim(AnimKind::Ligature);
                        CHECK(!a.active || a.split);
                        CHECK(!a.active || (col < 3 ? a.spread < 0.0f : a.spread > 0.0f));   // 隙間は、空白を打った所に開く
                        CHECK(!a.active || std::fabs(col * kCellWidth + a.fromX - 3.5f * kCellWidth) < 1e-3f);   // ふくらむ支点も
                    }
                    CHECK(vs.seamsX.size() == 1 && std::fabs(vs.seamsX[0] - 3.5f * kCellWidth) < 1e-3f);
                }
                CHECK(vs.CursorBar() == 1.0f && vs.GhostAlpha() == 0.0f && vs.CursorStretch() == 0.0f);
            }
            CHECK(vs.CursorDrawX() == 4 * kCellWidth);
            bool animating = true;
            int frames = 0;
            while(animating && frames < 500) { animating = vs.Tick(ts.screen, 4); ++frames; }
            CHECK(vs.CursorBar() == 0.0f && !animating);
        }
        // カーソル: 長い合字(「--------」)の中を押しっぱなしで動くとき、影は出ず、縦棒が止まらずに進む
        {
            Term tl;
            VisualTerminal vl;
            vl.shapeRun = [](const char32_t* text, int n, int, uint16_t* forms) {
                for(int i = 0; i < n; ++i) forms[i] = text[i] == U'-' ? 500 : 0;
            };
            tl.Feed("--------\x1b[1;2H");
            for(int i = 0; i < 200; ++i) vl.Tick(tl.screen, 4);
            CHECK(vl.CursorBar() == 1.0f);
            float x = vl.CursorDrawX();
            for(int key = 0; key < 5; ++key) {
                tl.Feed("\x1b[C");
                for(int i = 0; i < 2; ++i) {   // 33ms ごとに1セル
                    vl.Tick(tl.screen, 4);
                    CHECK(vl.CursorDrawX() > x + 0.5f && vl.CursorDrawX() < x + kCellWidth * 0.75f);
                    CHECK(vl.GhostAlpha() == 0.0f && vl.CursorBar() == 1.0f && vl.CursorStretch() == 0.0f);
                    x = vl.CursorDrawX();
                }
            }
        }
        // 一度に出た合字(cat の出力など)は光らない
        Term t2;
        VisualTerminal v2;
        v2.shapeRun = v.shapeRun;
        t2.Feed("x->y\r\nz->w");
        v2.Tick(t2.screen, 4);
        const VisualGlyph* g = v2.Find(t2.screen.CellAt(1, 1).id);
        CHECK(g && g->form == 200 && !g->Anim(AnimKind::Ligature).active && v2.stats.ligatures == 0);
        // 形を忘れたら、次の更新で決め直す(光らない)
        v2.ResetForms();
        v2.Tick(t2.screen, 4);
        g = v2.Find(t2.screen.CellAt(1, 1).id);
        CHECK(g && g->form == 200 && v2.stats.ligatures == 0);
        // 合字の効果を全部切ったら、形は決めるが、光らせず、つながりも確かめない(境目で並べ直さない)
        {
            Term te;
            VisualTerminal ve;
            int shapes = 0;
            ve.shapeRun = [&](const char32_t* text, int n, int style, uint16_t* forms) {
                ++shapes;
                v.shapeRun(text, n, style, forms);
            };
            LigatureConfig& lc = ve.config.ligature;
            lc.popScale = lc.split.popScale = lc.glowIntensity = lc.split.glowIntensity = 0;
            lc.rainbow = lc.split.rainbow = 0;
            lc.sparks = lc.split.sparks = 0;
            te.Feed("a-");
            ve.Tick(te.screen, 4);
            te.Feed(">");
            ve.Tick(te.screen, 4);
            const VisualGlyph* m = ve.Find(te.screen.CellAt(1, 0).id);
            CHECK(m && m->form == 200 && !m->Anim(AnimKind::Ligature).active && ve.stats.ligatures == 0);
            CHECK(shapes == 2);   // 行ごとに1回ずつ並べるだけ
        }
        // 合字を使わない(shapeRun が無い)なら、形はいつも 0
        Term t3;
        VisualTerminal v3;
        t3.Feed("->");
        v3.Tick(t3.screen, 4);
        CHECK(v3.Find(t3.screen.CellAt(0, 0).id)->form == 0);
    }

    Test("花火: 1文字の入力でだけ文字の中心から出て、いつか消え、アニメーションが止まる");
    {
        Term t;
        VisualTerminal v;
        t.Feed("a");
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks == 1 && v.ParticleCount() > 0);
        // 火花は文字の近くから出る(まだ遠くへは行っていない)
        std::vector<ParticleDraw> sparks;
        v.CollectParticles(sparks);
        bool closeBy = true;
        for(const ParticleDraw& p : sparks)
            if(std::fabs(p.x - kCellWidth * 0.5f) > 20 || std::fabs(p.y - kCellHeight * 0.5f) > 20) closeBy = false;
        CHECK(closeBy);
        // 文字の中心を描画側が教えるなら、そこから出る
        v.glyphCenter = [](char32_t, int, float& cx, float& cy) { cx = 3; cy = 5; };
        t.Feed("b");
        v.Tick(t.screen, 0);
        v.CollectParticles(sparks);
        CHECK(std::fabs(sparks.back().x - (kCellWidth + 3)) < 1e-3f && std::fabs(sparks.back().y - 5) < 1e-3f);

        // 複数の文字が一度に出たら、最初に出た行の左端と右端の文字から(2つ)
        v.glyphCenter = nullptr;   // セルの中心から出す
        auto sparksAt = [&](int col, int row) {   // 生まれた直後の火花が、そのセルの中心にあるか
            std::vector<ParticleDraw> all;
            v.CollectParticles(all);
            int n = 0;
            for(const ParticleDraw& p : all)
                if(std::fabs(p.x - (col + 0.5f) * kCellWidth) < 1 &&
                   std::fabs(p.y - (row + 0.5f) * kCellHeight) < 1) ++n;
            return n;
        };
        // 1行の数文字の出現: ひと呼吸(startDelayTicks)おいてから、波が T = 12√n tick で流れ切る。
        // 3文字なら T ≈ 20.8 で、c, d, e はそれぞれ呼吸の後の 0, 6.9, 13.9 tick に始まる。花火は左端(c)と
        // 右端(e)からは必ず出て、真ん中(d)から出るかは 2発目の時刻(ランダム)しだい。前の花火は消えずに並行して残る
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 前の花火を消し終える
        CHECK(v.ParticleCount() == 0);
        t.Feed("cde");   // 2〜4列目
        v.Tick(t.screen, 0);
        CHECK(v.stats.fireworks == 0 && v.stats.appear == AnimKind::Burst);   // 呼吸の間は出ない
        v.Tick(t.screen, v.config.burst.startDelayTicks);
        CHECK(v.stats.fireworks == 1);
        CHECK(sparksAt(2, 0) > 0 && sparksAt(3, 0) == 0 && sparksAt(4, 0) == 0);   // まず c だけ
        int total = 1;
        v.Tick(t.screen, 13);   // e はまだ始まらない(d は始まっている)
        total += v.stats.fireworks;
        CHECK(sparksAt(4, 0) == 0);
        v.Tick(t.screen, 1);    // e の t が 0 をまたぐ
        CHECK(v.stats.fireworks >= 1 && sparksAt(4, 0) > 0);
        total += v.stats.fireworks;
        for(int i = 0; i < 10; ++i) { v.Tick(t.screen, 4); total += v.stats.fireworks; }
        CHECK(total == 2 || total == 3);   // c と e、場合によって d。1文字につき1回だけ
        // 2行以上の出現(30文字を超える): 出力の行と次のプロンプトが同じ更新で届いても、
        // 出力の行(上の行)の両端から、すぐに出る
        t.Feed("\r\n" + std::string(32, 'w') + "\r\n$ ");   // 1行目に w が32個、2行目にプロンプト
        v.Tick(t.screen, 0);
        CHECK(v.stats.fireworks == 2 && v.stats.appear == AnimKind::Bulk);
        CHECK(sparksAt(0, 1) > 0 && sparksAt(31, 1) > 0);
        CHECK(sparksAt(1, 1) == 0 && sparksAt(0, 2) == 0);

        // いつか全部消えて、アニメーションが止まる(10秒以内)
        bool animating = true;
        for(int i = 0; i < 600 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating && v.ParticleCount() == 0);
    }

    Test("消去のフェード: 不透明度で背景へ溶かす。消え始めた瞬間は半分から始めて、0 へ下げる。色は変えない");
    {
        AnimationConfig c;
        AnimState s;
        s.active = true;
        GlyphLook base, out;
        base.color = Rgb(255, 255, 255);
        CHECK(AnimateGlyph(AnimKind::Vanish, 0.0f, s, c, base, out));
        CHECK(std::fabs(out.alpha - 0.5f) < 1e-3f && out.color == base.color);
        AnimateGlyph(AnimKind::Vanish, c.fadeTicks * 0.5f, s, c, base, out);
        CHECK(std::fabs(out.alpha - 0.25f) < 1e-3f);
        CHECK(!AnimateGlyph(AnimKind::Vanish, c.fadeTicks, s, c, base, out));
        c.fadeStart = 1.0f;   // 1 なら元の濃さから
        AnimateGlyph(AnimKind::Vanish, 0.0f, s, c, base, out);
        CHECK(std::fabs(out.alpha - 1.0f) < 1e-3f);
    }

    Test("IME の変換中の文字列: カーソルから並べ、右端を越える全角は次の行へ折り返す");
    {
        std::vector<int> index;
        // サロゲートペアを含む(wchar_t が 32 ビットの所でも同じになるよう、単位を1つずつ並べる)
        const std::wstring utf16{L'あ', (wchar_t)0xD83D, (wchar_t)0xDE00, L'い'};
        std::u32string s = Utf16ToCodepoints(utf16, &index);
        CHECK(s.size() == 3 && s[1] == 0x1F600);
        CHECK(index[0] == 0 && index[1] == 1 && index[2] == 1 && index[3] == 2 && index[4] == 3);

        CompositionView c;
        c.text = U"aあい";
        c.active = true;
        std::vector<CompositionCell> cells;
        LayoutComposition(c, 6, 3, 10, cells);              // 10桁の画面の 6列目から
        CHECK(cells.size() == 4);
        CHECK(cells[0].col == 6 && cells[0].row == 3 && cells[0].cells == 1);
        CHECK(cells[1].col == 7 && cells[1].cells == 2);     // あ: 7〜8列
        CHECK(cells[2].col == 0 && cells[2].row == 4);       // い: 9列目からは入らないので次の行へ
        CHECK(cells[3].col == 2 && cells[3].row == 4);       // 末尾(カーソル)

        // 範囲 [0.5, 3.5) の切れ端: a の後ろ半分、あ の全部(3行目)、い の前半分(4行目)
        std::vector<float> pieces;
        ForEachCompositionPiece(cells, c.text.size(), 0.5f, 3.5f,
            [&](float c0, float c1, int row, float s, float e) {
                pieces.insert(pieces.end(), {c0, c1, (float)row, s, e});
            });
        CHECK(pieces.size() == 15);
        CHECK(pieces[0] == 6.5f && pieces[1] == 7.0f && pieces[2] == 3);
        CHECK(pieces[5] == 7.0f && pieces[6] == 9.0f && pieces[7] == 3);
        CHECK(pieces[10] == 0.0f && pieces[11] == 0.5f && pieces[12] == 4 && pieces[14] == 3.5f);

        // 押しのけ: 3行目8列の文字を 6 セルずらすと、4行目4列へ回る(10桁)
        float col, row;
        ShiftCell(8, 3, 6, 10, col, row);
        CHECK(col == 4 && row == 4);
        ShiftCell(2, 3, 1.5f, 10, col, row);
        CHECK(col == 3.5f && row == 3);
    }

    Test("カーソル: 大きな矩形と小さな矩形を 700ms ごとに交互に出し、5回で止まる。全角の上では2セル");
    {
        Term t;
        VisualTerminal v;
        v.Tick(t.screen, 0);
        CHECK(v.CursorLarge() && v.CursorBlinking() && v.CursorCells() == 1);
        v.Tick(t.screen, 4, 100);                   // 実時間で 100tick(スローでも明滅は実時間で進む)
        CHECK(v.CursorLarge());
        v.Tick(t.screen, 4, 100);                   // 200tick: 小さな矩形
        CHECK(!v.CursorLarge());
        v.Tick(t.screen, 4, 168);                   // 368tick: 大きな矩形
        CHECK(v.CursorLarge());
        bool animating = true;
        for(int i = 0; i < 1000 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating && !v.CursorBlinking() && v.CursorLarge());   // 7秒で止まり、大きな矩形のまま
        v.RestartCursorBlink();                     // キーを押したら、やり直す
        CHECK(v.CursorBlinking());
        t.Feed("あ\b\b");                           // 全角の上へカーソルを戻す
        for(int i = 0; i < 10; ++i) v.Tick(t.screen, 4);
        CHECK(v.CursorCells() == 2);
    }

    Test("花火: 同じ所では 1/15 秒(16tick)に1回まで(流れ続ける出力の左端、同じセルの打ち直し)");
    {
        Term t;
        VisualTerminal v;
        t.Feed("a");
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks == 1);
        t.Feed("\bb");                  // 同じセルに打ち直す(a は消え、b が出る)
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks == 0 && v.stats.fireworksSuppressed >= 1);
        t.Feed("c");                    // 隣のセルなら出る
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks == 1);
        v.Tick(t.screen, 16);           // 時間が過ぎれば、同じ所でもまた出る
        t.Feed("\bd");
        v.Tick(t.screen, 4);
        CHECK(v.stats.fireworks >= 1);

        // 流れ続ける出力: 毎回、最下行の左端から出ようとするが、16tick に1回まで
        Term u;
        VisualTerminal w;
        for(int i = 0; i < kRows; ++i) u.Feed("\r\n");
        int fired = 0;
        for(int i = 0; i < 12; ++i) {   // 4tick ごとに2行ずつ出る(48tick)
            u.Feed(std::string(40, 'x') + "\r\n" + std::string(40, 'y') + "\r\n");
            w.Tick(u.screen, 4);
            fired += w.stats.fireworks;
        }
        // 左端は 48tick で 3回まで、右端も同じ。両端合わせて 6回まで(制限しなければ 24回)
        CHECK(fired <= 6 && fired >= 2);
    }

    Test("影のカーソル: 動いたらすぐ出て、毎回いまカーソルが居るセルに居て、落ち着いたら消える");
    {
        Term t;
        VisualTerminal v;   // 落ち着き待ちは既定(10tick)
        for(int i = 0; i < 2000; ++i) v.Tick(t.screen, 4);   // 効果とカーソルを落ち着かせる
        CHECK(v.GhostAlpha() == 0);

        // 1回の更新で動いただけでも、待たずに出る
        t.Feed("\x1b[1;2H");
        v.Tick(t.screen, 4);
        CHECK(v.GhostAlpha() > 0 && v.GhostDrawX() == 1 * kCellWidth && v.GhostDrawY() == 0);

        // 押しっぱなしの矢印キー(下へ): 1行ずつ動き、そのたびに emacs がモードライン(20行目)の行番号を
        // 書きに行って戻る(ConPTY は別々の更新で送る)。本物は落ち着かない。影はアニメーションしないので、
        // モードラインに居るフレームはモードラインに、本文の行に居るフレームは本文の行に出る
        auto go = [&](int row, int col) {
            t.Feed("\x1b[" + std::to_string(row) + ";" + std::to_string(col) + "H");
            v.Tick(t.screen, 4);
        };
        int x0, y0, x1, y1;
        v.CursorPixel(x0, y0);
        for(int row = 2; row <= 12; ++row) {
            go(20, 37);
            CHECK(v.GhostAlpha() > 0 && v.GhostDrawX() == 36 * kCellWidth && v.GhostDrawY() == 19 * kCellHeight);
            go(row, 2);
            CHECK(v.GhostAlpha() > 0 && v.GhostDrawX() == 1 * kCellWidth && v.GhostDrawY() == (row - 1) * kCellHeight);
        }
        go(1, 12);
        v.CursorPixel(x1, y1);
        CHECK(x1 == x0);                                    // 本物の目標は動いていない
        CHECK(v.GhostAlpha() > 0);                          // 影が出ている
        CHECK(v.GhostDrawX() == 11 * kCellWidth && v.GhostDrawY() == 0);   // 影は今のセルにちょうど居る(滑らない)
        // 行を飛ぶ移動でも、途中の行には出ず、行き先のセルに居る
        t.Feed("\x1b[10;12H");
        v.Tick(t.screen, 1);
        CHECK(v.GhostDrawX() == 11 * kCellWidth && v.GhostDrawY() == 9 * kCellHeight);

        // 止まると、本物が落ち着いて追いつき、影は消え、アニメーションも止まる
        bool animating = true;
        for(int i = 0; i < 1000 && animating; ++i) animating = v.Tick(t.screen, 4);   // カーソルの明滅(7秒)も待つ
        v.CursorPixel(x1, y1);
        CHECK(x1 == 11 * kCellWidth && v.GhostAlpha() == 0 && !animating);

    }

    Test("1行の数文字の出現: 左から時間差で始まり(流れ切る時間は √文字数 に比例)、始まるまでは効果なし");
    {
        Term t;
        VisualTerminal v;
        const float D = v.config.burst.startDelayTicks;   // 始まるまでのひと呼吸
        t.Feed("abcd");   // 1行の数文字 → Burst。T = 12√4 = 24、1文字 6tick ずつ(ひと呼吸の後)
        v.Tick(t.screen, 0);
        CHECK(v.stats.appear == AnimKind::Burst);
        auto tOf = [&](AnimKind k, int x, int y) { return v.Find(t.At(x, y).id)->Anim(k).t; };
        CHECK(std::fabs(tOf(AnimKind::Burst, 0, 0) + D) < 1e-3f &&
              std::fabs(tOf(AnimKind::Burst, 1, 0) + D + 6) < 1e-3f &&
              std::fabs(tOf(AnimKind::Burst, 3, 0) + D + 18) < 1e-3f);

        // 長い行ほど1文字あたりは短く、全体は √n に比例: 100文字なら右端は呼吸の後の約119tick(0.5秒)後
        Term l;
        VisualTerminal vl;
        l.Feed(std::string(100, 'x'));
        vl.Tick(l.screen, 0);
        float lastT = vl.Find(l.At(99, 0).id)->Anim(AnimKind::Burst).t;
        CHECK(std::fabs(lastT + D + 12.0f * 10.0f * 99 / 100) < 1e-2f);
        // 花火は左端と、2発目を 1〜12tick のどこかに置いて以後およそ 12tick おきと、右端だけ。
        // 約119tick の波なら 10〜12 発になる
        int fireworks = vl.stats.fireworks;
        for(int i = 0; i < 40; ++i) { vl.Tick(l.screen, 4); fireworks += vl.stats.fireworks; }
        CHECK(fireworks >= 10 && fireworks <= 12);

        // 2発目の時刻はランダム: 同じ文字列を何度出しても、毎回同じ所から出るとは限らない
        std::set<int> secondColumns;
        for(int round = 0; round < 8; ++round) {
            vl.Tick(l.screen, 0);
            l.Feed("\x1b[1;1H\x1b[2K" + std::string(40, round % 2 ? 'y' : 'z'));   // 毎回新しい文字にする
            std::vector<int> fired;
            vl.Tick(l.screen, 0);
            for(int i = 0; i < (int)D + 30 && fired.size() < 2; ++i) {   // 1tick ずつ進め、1発目(左端)と2発目の時刻を見る
                vl.Tick(l.screen, 1);
                if(vl.stats.fireworks > 0) fired.push_back(i);
            }
            if(fired.size() == 2) secondColumns.insert(fired[1] - fired[0]);
            for(int i = 0; i < 1000; ++i) vl.Tick(l.screen, 4);
        }
        CHECK(secondColumns.size() >= 2);

        // 2行以上の出現(30文字を超える)は遅らせない
        t.Feed("\r\n" + std::string(20, 'd') + "\r\n" + std::string(20, 'f'));
        v.Tick(t.screen, 0);
        CHECK(v.stats.appear == AnimKind::Bulk);
        CHECK(tOf(AnimKind::Bulk, 0, 1) == 0 && tOf(AnimKind::Bulk, 1, 1) == 0 &&
              tOf(AnimKind::Bulk, 1, 2) == 0);

        // t がマイナスのあいだは効果なし(元の見た目のまま)で、続いている扱い
        GlyphLook base, out;
        base.color = Rgb(10, 20, 30);
        AnimState s;
        CHECK(AnimateGlyph(AnimKind::Burst, -5, s, v.config, base, out));
        CHECK(out.color == base.color && out.scale == base.scale && out.alpha == base.alpha);

        // 全角も1文字と数える
        Term w;
        VisualTerminal vw;
        w.Feed("あいう");
        vw.Tick(w.screen, 0);
        CHECK(std::fabs(vw.Find(w.At(4, 0).id)->Anim(AnimKind::Burst).t + D + 12.0f * std::sqrt(3.0f) * 2 / 3) < 1e-3f);
    }

    Test("カーソルの軌跡: 動いたら距離にかかわらず、滑っていく間に通った長さに応じて火花を撒く");
    {
        Term t;
        VisualTerminal v;
        v.config.cursorSettleTicks = 0;
        auto settle = [&] { for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4); };
        v.Tick(t.screen, 4);

        // 1セルだけの移動でも撒く(通った長さ 8px ぶんの、数粒だけ)
        t.Feed("\x1b[1;2H");
        int sparks = 0;
        for(int i = 0; i < 20; ++i) { v.Tick(t.screen, 4); sparks += v.stats.trailSparks; }
        int oneCellSparks = sparks;
        CHECK(oneCellSparks > 0 && oneCellSparks <= 8);
        settle();

        // 動かなければ撒かない
        sparks = 0;
        for(int i = 0; i < 20; ++i) { v.Tick(t.screen, 4); sparks += v.stats.trailSparks; }
        CHECK(sparks == 0 && v.ParticleCount() == 0);

        // 大きく動くと、滑っていく間に撒き、撒いた火花は通った線の近くにある
        t.Feed("\x1b[10;60H");
        sparks = 0;
        int ticksWithSparks = 0;
        bool alongPath = true;   // 撒いた直後の火花は、出発点(1,0)と目的地(59,9)の間にある
        for(int i = 0; i < 40; ++i) {
            v.Tick(t.screen, 4);
            sparks += v.stats.trailSparks;
            if(v.stats.trailSparks > 0) {
                ++ticksWithSparks;
                std::vector<ParticleDraw> all;
                v.CollectParticles(all);
                for(const ParticleDraw& p : all)
                    // 火花は進む向きの逆へ少し流れる(空気抵抗で最大 15px ほど)ので、そのぶんの余裕を見る
                    if(p.x < 1 * kCellWidth - 20 || p.x > 59 * kCellWidth + 20 ||
                       p.y < -20 || p.y > 10 * kCellHeight + 20) alongPath = false;
            }
        }
        CHECK(sparks > oneCellSparks * 10 && ticksWithSparks >= 2);   // 遠いほど多く、動いている間ずっと
        CHECK(alongPath);

        // 着いたら撒くのをやめ、いつか全部消えてアニメーションが止まる
        bool animating = true;
        for(int i = 0; i < 600 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating && v.ParticleCount() == 0);
        settle();
    }

    Test("消去の花火: 消えた文字の最後の1つからだけ出て、次の消去の花火で前のは終わる");
    {
        Term t;
        VisualTerminal v;
        auto settle = [&] { for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4); };
        auto sparksAround = [&](float cx, float cy) {   // 生まれた直後の火花がこの点のまわりにあるか
            std::vector<ParticleDraw> sparks;
            v.CollectParticles(sparks);
            int n = 0;
            for(const ParticleDraw& p : sparks)
                if(std::fabs(p.x - cx) < 3 && std::fabs(p.y - cy) < 3) ++n;   // t=0 なので中心にいる
            return n;
        };
        t.Feed("abcdef");
        settle();
        CHECK(v.ParticleCount() == 0);

        // 1文字消す(Backspace): その文字から1つ
        t.Feed("\b\x1b[K");
        v.Tick(t.screen, 0);
        CHECK(v.stats.vanishFireworks == 1 && v.stats.fireworks == 1);
        CHECK(sparksAround(5 * kCellWidth + kCellWidth * 0.5f, kCellHeight * 0.5f) > 0);
        size_t one = v.ParticleCount();

        // 続けてもう1文字: 前の花火は終わり、新しい花火だけになる
        t.Feed("\b\x1b[K");
        v.Tick(t.screen, 0);
        CHECK(v.stats.vanishFireworks == 1 && v.ParticleCount() == one);
        CHECK(sparksAround(4 * kCellWidth + kCellWidth * 0.5f, kCellHeight * 0.5f) > 0);
        CHECK(sparksAround(5 * kCellWidth + kCellWidth * 0.5f, kCellHeight * 0.5f) == 0);
        settle();

        // 複数を同時に消す: 最後(読む順でいちばん後ろ)の文字からだけ
        t.Feed("\r\x1b[K");   // abcd を消す
        v.Tick(t.screen, 0);
        CHECK(v.stats.vanished == 4 && v.stats.vanishFireworks == 1 && v.ParticleCount() == one);
        CHECK(sparksAround(3 * kCellWidth + kCellWidth * 0.5f, kCellHeight * 0.5f) > 0);

        // 入力の花火は消去の花火を終わらせない(別々)
        t.Feed("x");
        v.Tick(t.screen, 0);
        CHECK(v.ParticleCount() == one * 2);
        settle();
        CHECK(v.ParticleCount() == 0);
    }

    Test("行の書き直しによる挿入・削除は、残りの文字の移動として扱う(光らない)");
    {
        Term t;
        VisualTerminal v;
        // この更新で現れた文字か
        auto newNow = [&](int x, int y) {
            const VisualGlyph* g = v.Find(t.At(x, y).id);
            return g && g->bornTick == v.TickCount();
        };
        auto bornOf = [&](int x, int y) {
            const VisualGlyph* g = v.Find(t.At(x, y).id);
            return g ? g->born : AnimKind::Count;
        };
        auto moving = [&](int x, int y) {
            const VisualGlyph* g = v.Find(t.At(x, y).id);
            return g && g->Anim(AnimKind::Move).active;
        };
        auto settle = [&] { for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4); };
        t.Feed("$ abcdefgh");
        settle();

        // "abc|defgh" に X を挿入: ConPTY は「X」と、ずれた残り「defgh」を書き直して送る
        t.Feed("\x1b[1;6HXdefgh\x1b[1;7H");
        v.Tick(t.screen, 4);
        CHECK(t.At(5).ch == U'X' && newNow(5, 0) && bornOf(5, 0) == AnimKind::Typed);  // 挿入した1文字だけが出現
        for(int x = 6; x <= 10; ++x) CHECK(!newNow(x, 0) && moving(x, 0));

        settle();
        // X を削除: 残りを1つ左へ書き直し、行末を消す
        t.Feed("\x1b[1;6Hdefgh\x1b[K\x1b[1;6H");
        v.Tick(t.screen, 4);
        for(int x = 5; x <= 9; ++x) CHECK(!newNow(x, 0) && moving(x, 0));
        CHECK(t.At(10).ch == U' ');

        // 同じ文字が並んでいても、いちばん近いものへ対応づける
        t.Feed("\r\x1b[2Kaaaa");
        settle();
        t.Feed("\rbaaaa");
        v.Tick(t.screen, 4);
        CHECK(newNow(0, 0) && bornOf(0, 0) == AnimKind::Typed);
        for(int x = 1; x <= 4; ++x) CHECK(!newNow(x, 0));

        // 同じ文字の並びの後ろに別の文字が続くとき(「AAAAAB」の前に空白を入れる)、並びの中の A は
        // 書き直されず、新しく書かれるのは並びの右端の A だけ。それも出現させず、並び全体を1つ右へ滑らせる
        t.Feed("\r\x1b[2KAAAAABCD");
        settle();
        t.Feed("\r AAAAABCD");
        v.Tick(t.screen, 4);
        CHECK(v.stats.written == 0);
        for(int x = 1; x <= 8; ++x) CHECK(!newNow(x, 0) && moving(x, 0));
        settle();
        // 空白を消す(並び全体が1つ左へ滑る)
        t.Feed("\rAAAAABCD\x1b[K");
        v.Tick(t.screen, 4);
        CHECK(v.stats.written == 0);
        for(int x = 0; x <= 7; ++x) CHECK(!newNow(x, 0) && moving(x, 0));

        // 大量の書き直し(3行以上)では、同じ文字があっても移動にしない(横へ飛び交わない)
        // (新しく書かれる文字が30文字を超えるように、長い行を4行にする。1行に約12文字が新しくなる)。
        // 行ごと同じだけずれた書き直しは横スクロールになるので、どのずれでもそろわない並びにする
        const std::string before = "00 ff 00 ff 00 ff 00 ff 00 ff 00 ff";
        const std::string after  = "0f f0 0f f0 0f f0 0f f0 0f f0 0f f0";
        t.Feed("\x1b[2;1H" + before + "\r\n" + before + "\r\n" + before + "\r\n" + before);
        settle();
        t.Feed("\x1b[2;1H" + after + "\r\n" + after + "\r\n" + after + "\r\n" + after);
        v.Tick(t.screen, 4);
        CHECK(v.stats.rewrittenMoves == 0 && v.stats.appear == AnimKind::Bulk);

        // 1行の中でずれがそろわないもの(別の文字列への書き換え)は、そろったものだけ移動にする
        settle();
        t.Feed("\x1b[2;1H\x1b[2K0f0f0f");
        settle();
        t.Feed("\x1b[2;1Hf0f0f0");   // 1つ右へずれた、とも、1つ左へずれた、とも読める
        v.Tick(t.screen, 4);
        CHECK(v.stats.rewrittenMoves == 5);   // どちらか一方のずれ(5文字)だけ
        CHECK(v.stats.written == 1);

        // 背景色だけ変えて同じ行を書き直した(emacs のリージョンの強調): 同じ文字がくり返す行でも、
        // たまたま合うずれで滑らせず、その場のまま
        settle();
        t.Feed("\x1b[3;1H\x1b[2K    case 0: r = 1; g = f; b = 0; break;");
        settle();
        t.Feed("\x1b[3;1H\x1b[44m    case 0: r = 1; g = f; b = 0; break;\x1b[0m");
        v.Tick(t.screen, 4);
        CHECK(v.stats.rewrittenMoves == 0 && v.stats.moved == 0 && v.stats.written == 0);
        CHECK(v.stats.restyled == 24);

        // 設定で無効にすれば、従来どおり新しい文字として出る
        v.config.rewriteAsMove = false;
        settle();
        t.Feed("\x1b[1;1Hcbaaaa");
        v.Tick(t.screen, 4);
        CHECK(newNow(1, 0) && bornOf(1, 0) == AnimKind::Burst);
    }

    Test("同じ文字の並びの中の挿入・削除は、カーソルの位置で起きたように見せる");
    {
        Term t;
        VisualTerminal v;
        auto glyphAt = [&](int x) { return v.Find(t.At(x, 0).id); };
        // この更新で現れた文字か(並びの中では、表示の状態ごと入れ替わる)
        auto newNow = [&](const VisualGlyph* g) { return g && g->bornTick == v.TickCount(); };
        auto settle = [&] { for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4); };
        t.Feed("$ echoooo");          // o は 5〜8
        settle();

        // h と o の間に o を挿入: ConPTY は右端(9)に o を1つ書き、カーソルを 6 へ置くだけ
        t.Feed("\x1b[1;10Ho\x1b[1;7H");
        v.Tick(t.screen, 4);
        CHECK(v.stats.runShifts == 1);
        CHECK(newNow(glyphAt(5)) && glyphAt(5)->born == AnimKind::Typed);   // 挿入した位置で出現
        for(int x = 6; x <= 9; ++x) {
            CHECK(!newNow(glyphAt(x)));                     // 右端は新しくない
            CHECK(glyphAt(x) && glyphAt(x)->Anim(AnimKind::Move).active);   // 1つ右へ滑る
        }
        CHECK(!glyphAt(5)->Anim(AnimKind::Move).active);    // 新しい o は滑ってこない
        settle();

        // カーソル 6 で Backspace: ConPTY は右端(9)を消し、カーソルを 5 へ置くだけ
        GlyphId tail = t.At(9, 0).id;
        t.Feed("\x1b[1;10H\x1b[K\x1b[1;6H");
        v.Tick(t.screen, 4);
        CHECK(v.stats.runShifts == 1);
        // 消すのは削除した位置(消去の効果が無い見た目なら、すぐ捨てられていてもよい)
        const VisualGlyph* gone = v.Find(tail);
        CHECK(!gone || (gone->Dying() && gone->x == 5 * kCellWidth));
        for(int x = 5; x <= 8; ++x) CHECK(glyphAt(x) && glyphAt(x)->Anim(AnimKind::Move).active);
        settle();

        // 並びの右端で打つ・消すのは、ふつうの入力・削除(入れ替えない)
        t.Feed("\x1b[1;10Ho");
        v.Tick(t.screen, 4);
        CHECK(v.stats.runShifts == 0 && newNow(glyphAt(9)));
        settle();
        t.Feed("\x1b[1;10H\x1b[K");
        v.Tick(t.screen, 4);
        CHECK(v.stats.runShifts == 0);
    }

    Test("特殊キー: 修飾キーつきも xterm と同じ形で送る");
    {
        auto key = [](Key vk, bool shift = false, bool alt = false, bool control = false, bool app = false) {
            KeyModifiers m;
            m.shift = shift;
            m.alt = alt;
            m.control = control;
            return SpecialKeySequence(vk, m, app);
        };
        CHECK(key(Key::Left) == "\x1b[D");
        CHECK(key(Key::Left, false, false, false, true) == "\x1bOD");   // アプリケーションモード
        CHECK(key(Key::Left, false, false, true) == "\x1b[1;5D");       // Ctrl+←
        CHECK(key(Key::Right, false, false, true, true) == "\x1b[1;5C"); // 修飾つきはモードによらない
        CHECK(key(Key::Up, true) == "\x1b[1;2A");                       // Shift+↑
        CHECK(key(Key::Home) == "\x1b[H" && key(Key::End, false, false, true) == "\x1b[1;5F");
        CHECK(key(Key::Delete) == "\x1b[3~" && key(Key::Delete, false, false, true) == "\x1b[3;5~");
        CHECK(key(Key::PageUp) == "\x1b[5~" && key(Key::PageDown, true, true, true) == "\x1b[6;8~");
        CHECK(key(Key::F1) == "\x1bOP" && key(Key::F4) == "\x1bOS" && key(Key::F1, true) == "\x1b[1;2P");
        CHECK(key(Key::F5) == "\x1b[15~" && key(Key::F10) == "\x1b[21~" && key(Key::F12) == "\x1b[24~");
        CHECK(key(Key::F12, false, true) == "\x1b[24;3~");
        CHECK(key(Key::Tab) == "\t" && key(Key::Tab, true) == "\x1b[Z");
        CHECK(key(Key::Backspace) == "\x7f" && key(Key::Backspace, false, false, true) == "\x08");
        CHECK(key(Key::Enter) == "\r" && key(Key::Escape) == "\x1b");
        CHECK(key(Key::Enter, false, true).empty());   // Alt+Enter などは文字の入力の側に任せる
        CHECK(key(Key::None).empty());                // 特殊キーではない
    }

    Test("絵文字: カラーで描く文字と、光る絵文字の光り方の約束");
    {
        CHECK(IsColorEmoji(0x1F525) && IsColorEmoji(0x2B50) && IsColorEmoji(0x2705));   // 🔥 ⭐ ✅
        CHECK(!IsColorEmoji(0x2192) && !IsColorEmoji(0x2605) && !IsColorEmoji(U'A'));  // → ★ は記号のまま
        CHECK(EmojiLightOf(0x1F525) && EmojiLightOf(0x26A1) && !EmojiLightOf(0x1F353)); // 🔥 ⚡ は光る、🍓 は光らない
        // 光る絵文字ぜんぶで: 出る前は 1、山は 1 を超える、決まった時間で steady に落ち着き、値は壊れない
        for(char32_t c = 0x2000; c < 0x1FB00; ++c) {
            const EmojiLight* l = EmojiLightOf(c);
            if(!l) continue;
            CHECK(EmojiGlow(*l, -10.0f) == 1.0f);
            float top = 0;
            bool sane = true;
            for(float t = 0; t < kEmojiLightTicks; t += 1.0f) {
                float v = EmojiGlow(*l, t);
                if(!(v >= 0.0f && v < 20.0f)) sane = false;
                top = std::max(top, v);
            }
            CHECK(sane);
            CHECK(top > 1.5f);
            CHECK(EmojiGlow(*l, kEmojiLightTicks) == l->steady && EmojiGlow(*l, 1e6f) == l->steady);
            // 終わりの直前も steady に近い(落ち着くところで跳ねない)
            CHECK(std::fabs(EmojiGlow(*l, kEmojiLightTicks - 1.0f) - l->steady) < 0.1f);
        }
    }

    Test("絵文字: 光る絵文字は出た瞬間に明るく光り、落ち着くと止まる");
    {
        Term t;
        VisualTerminal v;
        t.Feed("\xF0\x9F\x94\xA5");   // 🔥
        v.Tick(t.screen, 0.0f);
        float peak = 0;
        for(int i = 0; i < 30; ++i) {
            v.Tick(t.screen, 4.0f);
            std::vector<GlyphDraw> list;
            v.CollectGlyphs(list);
            for(const GlyphDraw& d : list) if(d.ch == 0x1F525) peak = std::max(peak, d.look.intensity);
        }
        CHECK(peak > 1.5f);
        bool animating = true;
        for(int i = 0; i < 400 && animating; ++i) animating = v.Tick(t.screen, 4.0f);
        CHECK(!animating);   // 落ち着いたら描き直しも要らない
        std::vector<GlyphDraw> list;
        v.CollectGlyphs(list);
        bool settled = false;
        for(const GlyphDraw& d : list) if(d.ch == 0x1F525) settled = d.look.intensity == 1.0f;
        CHECK(settled);
    }

    Test("絵文字の花火: 数文字の出現では全部の絵文字から、2行以上の出現では下の行から6個まで");
    {
        Term t;
        VisualTerminal v;
        const std::string straw = "\xF0\x9F\x8D\x93";   // 🍓(光らない絵文字でも花火は出る)
        t.Feed(straw + straw + straw + straw);          // 1行の数文字 → Burst
        int total = 0;
        for(int i = 0; i < 60; ++i) { v.Tick(t.screen, i == 0 ? 0.0f : 4.0f); total += v.stats.fireworks; }
        CHECK(total == 4);                                  // 両端だけでなく、4つ全部から1回ずつ
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);  // 花火を消し終える
        CHECK(v.ParticleCount() == 0);

        // 2行以上: 1行目と2行目に絵文字が10個ずつ、3行目に w が32個、4行目にプロンプト(カーソルの行)
        std::string row;
        for(int i = 0; i < 10; ++i) row += straw;
        t.Feed("\r\n" + row + "\r\n" + row + "\r\n" + std::string(32, 'w') + "\r\n$ ");
        v.Tick(t.screen, 0);
        CHECK(v.stats.appear == AnimKind::Bulk);
        CHECK(v.stats.fireworks == 2 + 6);                  // w の行の両端と、絵文字6個
        std::vector<ParticleDraw> all;
        v.CollectParticles(all);
        int row1 = 0, row2 = 0, row3 = 0, row4 = 0;
        for(const ParticleDraw& p : all) {
            int r = (int)(p.y / kCellHeight);
            if(r == 1) ++row1;
            if(r == 2) ++row2;
            if(r == 3) ++row3;
            if(r == 4) ++row4;
        }
        CHECK(row2 > 0 && row1 == 0);                       // 下の行の絵文字から選ぶ
        CHECK(row3 > 0 && row4 == 0);                       // 両端の花火は w の行から(プロンプトの行は外す)
    }

    Test("ベル: BEL と画面を光らせる要求(CSI ? 5 h/l)で鳴り、画面がしばらく光って止まる");
    {
        Term t;
        CHECK(t.screen.Bells() == 0);
        t.Feed("a\ab");                       // BEL は文字にならず、ベルを1回鳴らす
        CHECK(t.screen.Bells() == 1 && t.At(0).ch == U'a' && t.At(1).ch == U'b');
        t.Feed("\x1b[?5l");                   // ConPTY は h を飲み込み l だけを流す: l だけでも鳴る
        CHECK(t.screen.Bells() == 2);
        t.Feed("\x1b[?5h\x1b[?5l");           // h と l の両方が届いたら、1回だけ
        CHECK(t.screen.Bells() == 3);
        t.Feed("\x1b]0;title\a");             // OSC の終わりの BEL はベルではない
        CHECK(t.screen.Bells() == 3);

        VisualTerminal v;
        for(int i = 0; i < 100; ++i) v.Tick(t.screen, 4);   // それまでのベルを見終える
        CHECK(!v.Bell().active);
        t.Feed("\a");
        v.Tick(t.screen, 0);
        CHECK(v.stats.bells == 1 && v.Bell().active);
        v.Tick(t.screen, 4);
        BellDraw d = v.Bell();
        CHECK(d.active && d.intensity > 1 && d.radius > 0 && d.edge > 0 && d.leak > 0);
        CHECK(d.blobs[0].rx > 0 && d.blobs[1].rx > 0);      // 光漏れの光が2つ
        {   // 爆風: 縮んだ状態から始まり、0.05 秒で爆発して 0.09 秒までに膨らみきり、後は戻るだけ(行き来しない)。光が消えた後も残り、1 秒でちょうど 0。強さ 0 では出ない
            float peak = 0, peakAt = 0, last = 0, low = 0;
            int turns = 0;
            for(float at = 1; at < 240; at += 1) {
                BellDraw b;
                CHECK(BellAt(at, b));
                b.active = true;
                ShockWave s = BellShockAt(b, 800, 500, 1, 0.3f, 140, 8);
                if(s.zoom > peak) { peak = s.zoom; peakAt = at; }
                if(at > peakAt && last > 0 && s.zoom > last) ++turns;
                low = std::min(low, s.zoom);
                last = s.zoom;
                CHECK(at < 40 || s.zoom >= 0);   // 縮むのは始まりだけ
                CHECK(BellShockAt(b, 800, 500, 1, 0, 140, 8).zoom == 0);
            }
            CHECK(turns == 0);
            CHECK(peak > 0.2f && peakAt > 18 && peakAt < 26);
            CHECK(low < -0.05f && low > -0.1f);
            BellDraw early, late;   // 戻りは、はじめ勢いよく、後はゆっくり
            CHECK(BellAt(peakAt + 30, early) && early.shock > 0.35f && early.shock < 0.5f);
            CHECK(BellAt(peakAt + 90, late) && late.shock > 0.03f);
            BellDraw b;
            CHECK(BellAt(5, b) && b.shock < 0);
            CHECK(BellAt(16, b) && b.shock > 0.6f);   // 動き始めがいちばん速い(最初の 1 コマでほとんど膨らむ)
            CHECK(BellAt(150, b) && b.intensity == 0 && b.edge == 0 && b.leak == 0 && b.shock > 0);   // 光はもう無い
            CHECK(BellAt(239, b) && b.shock < 0.001f && b.haze < 0.001f && !BellAt(240, b));
        }
        CHECK(d.cursorX < d.cx && d.cursorY < d.cy);         // カーソルの玉と、中央へ寄った玉
        // 玉はカーソル(左上)から画面の中央へ寄った所
        CHECK(d.cx > kCellWidth * 2 && d.cx < kColumns * kCellWidth * 0.5f &&
              d.cy > kCellHeight && d.cy < kRows * kCellHeight * 0.5f);
        bool animating = true;
        for(int i = 0; i < 100; ++i) v.Tick(t.screen, 4);
        CHECK(!v.Bell().active);                 // 1秒で終わる
        for(int i = 0; i < 1000 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating);                       // カーソルの明滅も止まれば、アニメーションが止まる
    }

    Test("スクロール: 画面全体をスクロールしてから範囲の外を書き直した(ConPTY)ときは、動いた範囲だけを滑らせる");
    {
        // vim で窓を上下に分け、上の窓だけをスクロールしたとき、ConPTY は画面全体を1行スクロールしてから、
        // 下の窓を元どおりに書き直して送ってくる。下の窓は動いていないので、滑らせない
        // (同じ文字の上に運ばれて ID が残った文字も、その場に置く)
        const int split = kRows / 2;
        auto top = [](int i) { return "top line " + std::to_string(i); };
        auto bottom = [](int i) { return "bottom window " + std::to_string(i % 3); };
        Term t;
        VisualTerminal v;
        for(int y = 0; y < kRows; ++y) t.Feed((y ? "\r\n" : "") + (y < split ? top(y) : bottom(y)));
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 効果を終わらせる
        t.Feed("\x1b[" + std::to_string(kRows) + ";1H\r\n");   // 画面全体を1行スクロール
        t.Feed("\x1b[" + std::to_string(split) + ";1H\x1b[K" + top(split));   // 上の窓の空いた行
        for(int y = split; y < kRows; ++y)                     // 下の窓を元どおりに
            t.Feed("\x1b[" + std::to_string(y + 1) + ";1H\x1b[K" + bottom(y));
        v.Tick(t.screen, 4);
        CHECK(v.stats.scrollNarrowed == 1);
        const VisualGlyph* up = v.Find(t.At(0, 0).id);             // 上の窓の文字は滑る
        CHECK(up && up->Anim(AnimKind::Move).active);
        int sliding = 0;
        for(int y = split; y < kRows; ++y)
            for(int x = 0; x < kColumns; ++x) {
                const VisualGlyph* g = t.At(x, y).id ? v.Find(t.At(x, y).id) : nullptr;
                if(g && g->Anim(AnimKind::Move).active) ++sliding;
            }
        CHECK(sliding == 0);

        // 本当に画面全体がスクロールしたとき(下に新しい行が出ただけ)は、絞らない
        Term u;
        VisualTerminal w;
        for(int y = 0; y < kRows; ++y) u.Feed((y ? "\r\n" : "") + top(y));
        for(int i = 0; i < 1000; ++i) w.Tick(u.screen, 4);
        u.Feed("\r\n" + top(kRows));
        w.Tick(u.screen, 4);
        CHECK(w.stats.scrollNarrowed == 0 && w.stats.scrollDelta == -1);
    }

    Test("スクロールの推定: 左右に分けた窓の片方だけのページ送りは、行をまるごと滑らせない");
    {
        // emacs の C-x 3 で右の窓だけを C-v。ConPTY は右の窓の列だけを書き直して送ってくる。
        // 前に画面全体のページ送りでページの大きさを覚えていると、行が一致しなくても、ページ送りの
        // キーの手がかりで滑らせていた(左の窓まで滑る)
        Term t;
        VisualTerminal v;
        auto at = [](int y, int x) { return "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H"; };
        auto full = [](int i) { return "full width line number " + std::to_string(i) + " with some text"; };
        for(int y = 0; y < kRows; ++y) t.Feed(at(y, 0) + full(y));
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        // 画面全体のページ送り(重なる行が残るので、行の一致から推定でき、ページの大きさを覚える)
        const int page = kRows - 3;
        v.HintPage(+1);
        for(int y = 0; y < kRows; ++y) t.Feed(at(y, 0) + "\x1b[K" + full(y + page));
        v.Tick(t.screen, 4);
        CHECK(v.stats.inferredScroll && v.stats.scrollDelta == -page);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);

        // 左右に分ける: 左の窓(0〜39 列)と右の窓(40 列〜)
        const int half = kColumns / 2;
        auto left = [](int i) { return "left window " + std::to_string(i); };
        auto right = [](int i) { return "right window line " + std::to_string(i); };
        t.Feed("\x1b[2J");
        for(int y = 0; y < kRows; ++y) t.Feed(at(y, 0) + left(y) + at(y, half) + right(y));
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        // 右の窓だけを、重なる行の無いページへ送る(右の窓の列だけを書き直す)
        v.HintPage(+1);
        for(int y = 0; y < kRows; ++y) t.Feed(at(y, half) + "\x1b[K" + right(y + 100));
        v.Tick(t.screen, 4);
        CHECK(!v.stats.inferredScroll && v.stats.inferSplit);
        int sliding = 0;
        for(int y = 0; y < kRows; ++y)
            for(int x = 0; x < half; ++x) {
                const VisualGlyph* g = t.At(x, y).id ? v.Find(t.At(x, y).id) : nullptr;
                if(g && g->Anim(AnimKind::Move).active) ++sliding;
            }
        CHECK(sliding == 0);   // 左の窓は動かない
    }

    Test("スクロール: 押し出された行は範囲の外へ流れ去り、空いた所の行は外から滑り込む");
    {
        Term t;
        // 端末のスクロールは記録される(範囲と行数)
        uint64_t before = t.screen.ScrollCount();
        for(int i = 0; i < kRows - 1; ++i) t.Feed("line" + std::to_string(i) + "\r\n");
        t.Feed("last");                                   // 最下行まで埋まった(まだスクロールしていない)
        CHECK(t.screen.ScrollCount() == before);
        t.Feed("\r\n");
        std::vector<ScrollEvent> events;
        t.screen.ScrollsSince(before, events);
        CHECK(events.size() == 1 && events[0].top == 0 && events[0].bottom == kRows - 1 && events[0].delta == -1);

        Term u;
        VisualTerminal v;
        for(int i = 0; i < kRows - 1; ++i) u.Feed("line" + std::to_string(i) + "\r\n");
        u.Feed("last");
        for(int i = 0; i < 1000; ++i) v.Tick(u.screen, 4);   // 効果を終わらせる
        GlyphId top = u.At(0, 0).id;                           // "line0" の l
        u.Feed("\r\nNEW");                                     // 1行スクロールして、空いた最下行に書く
        v.Tick(u.screen, 4);
        CHECK(v.stats.scrollDelta == -1);
        CHECK(v.stats.scrolledOut == 5 && v.stats.vanished == 0 && v.stats.vanishFireworks == 0);
        const VisualGlyph* gone = v.Find(top);
        CHECK(gone && gone->exiting && gone->clipped && gone->Anim(AnimKind::Move).active);
        CHECK(gone->y == -kCellHeight);                        // 範囲の外の行へ向かっている
        CHECK(gone->clipTop == 0 && gone->clipBottom == kRows * kCellHeight);
        const VisualGlyph* in = v.Find(u.At(0, kRows - 1).id);   // "NEW" の N
        CHECK(v.stats.scrolledIn == 3 && in && in->clipped && in->Anim(AnimKind::Move).active);
        CHECK(in->Anim(AnimKind::Move).fromY == kCellHeight);  // 1行下(範囲の外)から滑り込む
        // 残る行は、ふつうに1行上へ滑る(切り抜かない)
        const VisualGlyph* stay = v.Find(u.At(0, 0).id);       // いまの最上行("line1")
        CHECK(stay && !stay->clipped && stay->Anim(AnimKind::Move).active);

        bool animating = true;
        for(int i = 0; i < 600 && animating; ++i) animating = v.Tick(u.screen, 4);
        CHECK(!animating && v.Find(top) == nullptr);          // 流れ去り終えたら捨てる
        CHECK(!v.Find(u.At(0, kRows - 1).id)->clipped);         // 滑り込み終えたら切り抜きを外す
    }

    Test("スクロール: 切り抜きの外に出切った文字は描かず、流れ去る文字は出切ったら動き終わる前に捨てる");
    {
        Term u;
        VisualTerminal v;
        for(int i = 0; i < kRows - 1; ++i) u.Feed("line" + std::to_string(i) + "\r\n");
        u.Feed("last");
        for(int i = 0; i < 1000; ++i) v.Tick(u.screen, 4);   // 効果を終わらせる
        GlyphId top = u.At(0, 0).id;                           // "line0" の l
        u.Feed("\r\nA1\r\nA2\r\nA3\r\nA4\r\nZ5");            // 5行スクロール
        v.Tick(u.screen, 0);
        GlyphId z = u.At(0, kRows - 1).id;                     // 5行下から滑り込む Z
        std::vector<GlyphDraw> list;
        v.CollectGlyphs(list);
        bool zDrawn = false, outside = false;
        for(const GlyphDraw& d : list) {
            if(d.ch == U'Z') zDrawn = true;
            // 縁から 1/4 セルまでは、はみ出すインクのぶんとして描く
            if(d.clipped && (d.y + kCellHeight * 1.25f <= d.clipTop || d.y - kCellHeight * 0.25f >= d.clipBottom))
                outside = true;
        }
        CHECK(!zDrawn && !outside);                            // まだ範囲の外: 描かない
        int ticks = 0;
        while(v.Find(top) && ticks < 600) { v.Tick(u.screen, 1); ++ticks; }
        CHECK(v.Find(top) == nullptr && ticks < 600);
        const VisualGlyph* in = v.Find(z);
        CHECK(in && in->Anim(AnimKind::Move).active);           // ほかの文字はまだ動いている: 出切った所で捨てた
        for(int i = 0; i < 600; ++i) v.Tick(u.screen, 4);
        v.CollectGlyphs(list);
        bool zNow = false;
        for(const GlyphDraw& d : list) if(d.ch == U'Z' && !d.clipped) zNow = true;
        CHECK(zNow);                                           // 滑り込み終えたら、切り抜かずに描く
    }

    Test("スクロール: 同じ更新でスクロールの前に書かれた行も、書かれた所から滑る(ls の1行目)");
    {
        Term u;
        VisualTerminal v;
        for(int i = 0; i < kRows - 1; ++i) u.Feed("line" + std::to_string(i) + "\r\n");
        for(int i = 0; i < 1000; ++i) v.Tick(u.screen, 4);   // 最下行は空でカーソルがいる
        // 空の最下行に1行目を書き、続く3回の改行で押し上げる(画面がいっぱいのときの ls の出力)
        u.Feed("FIRST\r\nB\r\nC\r\nD");
        v.Tick(u.screen, 4);
        CHECK(v.stats.scrollDelta == -3);
        const VisualGlyph* first = v.Find(u.At(0, kRows - 4).id);   // "FIRST" の F(空いた所の外)
        CHECK(first && first->ch == U'F' && first->Anim(AnimKind::Move).active && first->clipped);
        CHECK(first && first->Anim(AnimKind::Move).fromY == 3 * kCellHeight);   // 書かれた最下行から
        const VisualGlyph* b = v.Find(u.At(0, kRows - 3).id);       // 空いた所の行は、これまでどおり
        CHECK(b && b->ch == U'B' && b->Anim(AnimKind::Move).fromY == 3 * kCellHeight);
        CHECK(v.stats.scrolledIn == 5 + 3);                          // FIRST と B C D
        for(int i = 0; i < 1000; ++i) v.Tick(u.screen, 4);
        // 同じ更新でも、スクロールの後に空いた所の外へ書かれた文字は滑らない
        u.Feed("\r\nE\x1b[3;1HY");
        v.Tick(u.screen, 4);
        const VisualGlyph* y = v.Find(u.At(0, 2).id);
        CHECK(y && y->ch == U'Y' && !y->Anim(AnimKind::Move).active && !y->clipped);
    }

    Test("スクロールバッファ: 押し出された行が残り、さかのぼって見られる");
    {
        Term t;
        for(int i = 0; i < kRows + 4; ++i) t.Feed("line" + std::to_string(i) + "\r\n");
        // 最下行(空)にカーソル。line0〜line4 が押し出された
        CHECK(t.screen.HistorySize() == 5);
        CHECK(t.At(4, 0).ch == U'5');                       // いまの最上行は line5
        GlyphId line5 = t.At(0, 0).id;
        uint64_t before = t.screen.ScrollCount();
        CHECK(t.screen.ScrollView(3) == 3);                 // 3行さかのぼる
        CHECK(t.screen.ViewOffset() == 3);
        CHECK(t.At(4, 0).ch == U'2' && t.At(4, 3).ch == U'5');   // 上3行はスクロールバッファ、画面は3行下に
        CHECK(t.At(0, 3).id == line5);                      // 画面の文字は同じ ID のまま
        std::vector<ScrollEvent> events;
        t.screen.ScrollsSince(before, events);              // 画面全体が3行下へずれた、と記録する
        CHECK(events.size() == 1 && events[0].top == 0 && events[0].bottom == kRows - 1 && events[0].delta == 3);
        CHECK(t.screen.ScrollView(100) == 2 && t.screen.ViewOffset() == 5);   // いちばん古い行で止まる
        CHECK(t.screen.CursorY() == kRows - 1);             // カーソルは画面の中の位置のまま

        // さかのぼって見ている間に出力が来ても、見ている行は動かない(記録もしない)
        t.screen.ScrollView(-2);                            // 3行さかのぼった所
        before = t.screen.ScrollCount();
        t.Feed("more1\r\nmore2\r\n");
        CHECK(t.screen.HistorySize() == 7 && t.screen.ViewOffset() == 5);
        CHECK(t.At(4, 0).ch == U'2' && t.At(0, 3).id == line5);
        CHECK(t.screen.ScrollCount() == before);
        t.screen.ScrollViewToBottom();
        CHECK(t.screen.ViewOffset() == 0 && t.At(0, kRows - 3).ch == U'm');

        // 範囲を区切ったスクロール(emacs など)と、代替画面では残さない
        Term u;
        u.Feed("\x1b[1;10r\x1b[10;1H");
        for(int i = 0; i < 5; ++i) u.Feed("x\r\n");
        CHECK(u.screen.HistorySize() == 0);
        u.Feed("\x1b[r\x1b[?1049h");
        for(int i = 0; i < kRows + 3; ++i) u.Feed("alt\r\n");
        CHECK(u.screen.HistorySize() == 0 && u.screen.ScrollView(1) == 0);

        // ED 3 はスクロールバッファだけを消す。RIS(ESC c)はすべてを初期状態に戻す
        t.screen.ScrollView(2);
        t.Feed("\x1b[3J");
        CHECK(t.screen.HistorySize() == 0 && t.screen.ViewOffset() == 0 && t.At(0, 0).ch == U'l');
        t.Feed("\x1b[?1000h\x1b[?1006h\x1b[?1h\x1b[?1007l");
        CHECK(t.screen.MouseTracking() == 1000 && t.screen.MouseSgr() && t.screen.AppCursorKeys() &&
              !t.screen.AlternateScroll());
        t.Feed("\x1b[?1003h");
        CHECK(t.screen.MouseTracking() == 1003);
        t.Feed("\x1b[?1000l");                              // 別のモードを切っても、いまのモードは残る
        CHECK(t.screen.MouseTracking() == 1003);
        t.Feed("\x1b" "c");
        CHECK(t.screen.MouseTracking() == 0 && !t.screen.MouseSgr() && !t.screen.AppCursorKeys() &&
              t.screen.AlternateScroll() && t.At(0, 0).id == 0 && t.screen.CursorY() == 0);

        // リサイズで行が減るとき、上から捨てる行はスクロールバッファへ
        Term r;
        for(int i = 0; i < 10; ++i) r.Feed("row" + std::to_string(i) + "\r\n");
        r.screen.Resize(kColumns, 5);
        CHECK(r.screen.HistorySize() == 6 && r.At(3, 0).ch == U'6');
    }

    Test("スクロールバッファ: さかのぼると、戻ってくる行は外から滑り込み、去る行は外へ流れる");
    {
        Term t;
        VisualTerminal v;
        for(int i = 0; i < kRows + 4; ++i) t.Feed("line" + std::to_string(i) + "\r\n");
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        GlyphId bottomRow = t.At(0, kRows - 2).id;          // 最後の行(line35)
        t.screen.ScrollView(2);
        v.Tick(t.screen, 4);
        CHECK(v.stats.scrollDelta == 2 && v.stats.written == 0 && v.stats.vanished == 0);
        CHECK(v.stats.revealed == 2 * 5);                   // 戻ってきた2行(line3, line4)は再表示
        const VisualGlyph* in = v.Find(t.At(0, 0).id);
        CHECK(in && in->born == AnimKind::Reveal && in->clipped && in->Anim(AnimKind::Move).active &&
              in->Anim(AnimKind::Move).fromY == -2 * kCellHeight);   // 上(範囲の外)から滑り込む
        const VisualGlyph* out = v.Find(bottomRow);
        CHECK(out && out->exiting);                         // 下へ流れ去る
        CHECK(v.stats.fireworks == 0 && v.stats.vanishFireworks == 0);
        // 流れ去る途中で戻しても、消えずに戻ってくる
        t.screen.ScrollViewToBottom();
        v.Tick(t.screen, 4);
        out = v.Find(bottomRow);
        CHECK(out && !out->exiting);
        bool animating = true;
        for(int i = 0; i < 600 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating && v.Find(bottomRow) != nullptr);
    }

    Test("スクロールの推定: 書き直しで送られたスクロール(emacs のページ送り)も、滑らせて流す");
    {
        Term t;
        VisualTerminal v;
        auto text = [](int n) { return "text line " + std::to_string(100 + n) + " of the buffer"; };
        auto draw = [&](int first) {   // 1〜20行目に text(first)〜、21行目にモードライン(動かない)
            for(int r = 0; r < 20; ++r)
                t.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + text(first + r) + "\x1b[K");
            t.Feed("\x1b[21;1H-- modeline --");
        };
        draw(0);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);   // 効果を終わらせる
        // 1行目 "text line 100 ..." の末尾の 0(13列目)。書き直しで別の数字になるので、押し出される側になる
        // (行頭の t などは、同じ文字で上書きされて ID が残り、新しい中身の側になる)
        GlyphId oldTop = t.At(12, 0).id;
        draw(5);                                               // 5行上へスクロールした中身を書き直しで送る
        v.Tick(t.screen, 4);
        CHECK(v.stats.inferredScroll && v.stats.scrollDelta == -5);
        // 残った行(1〜15行目)の文字は、5行下から滑ってくる。古い中身なので出現の効果はない
        const VisualGlyph* kept = v.Find(t.At(0, 0).id);
        CHECK(kept && kept->Anim(AnimKind::Move).active && kept->Anim(AnimKind::Move).fromY == 5 * kCellHeight);
        CHECK(kept->bornTick != v.TickCount() || kept->born == AnimKind::Count);
        // 空いた側(16〜20行目)は新しい中身: 外から滑り込み、範囲で切り抜く
        const VisualGlyph* in = v.Find(t.At(0, 19).id);
        CHECK(in && in->clipped && in->Anim(AnimKind::Move).active && in->clipBottom == 20 * kCellHeight);
        // 押し出された行(もとの1〜5行目)は、フェードせず範囲の外へ流れ去る
        const VisualGlyph* out = v.Find(oldTop);
        CHECK(out && out->exiting && out->clipped && out->clipTop == 0);
        CHECK(v.stats.vanished == 0 && v.stats.vanishFireworks == 0 && v.stats.scrolledOut > 0);
        // モードラインは動かない
        const VisualGlyph* mode = v.Find(t.At(3, 20).id);
        CHECK(mode && !mode->Anim(AnimKind::Move).active);
        bool animating = true;
        for(int i = 0; i < 600 && animating; ++i) animating = v.Tick(t.screen, 4);
        CHECK(!animating && v.Find(oldTop) == nullptr);

        // 一致する行が1行だけでも、大きな書き直しで、十分に長く、前後に1行しかない行なら受け入れる
        // (実際の emacs のページ送りで、前後で一致したのが1行だけだったため)
        draw(5);
        for(int i = 0; i < 1000; ++i) v.Tick(t.screen, 4);
        draw(24);   // 1行だけ重なる: 前の 20行目(text(24))が、新しい 1行目になる
        v.Tick(t.screen, 4);
        CHECK(v.stats.inferVotes == 1 && v.stats.inferredScroll && v.stats.scrollDelta == -19);

        // 手がかりの行が無いページ送り(重なって残る行が ``` のような、何度も出てくる短い行だけ)は、
        // 直前のページ送りのキーを手がかりにする。範囲はモードラインのような帯で区切る
        {
            Term d;
            VisualTerminal w;
            auto docLine = [&](int n) { return n % 2 ? std::string("```") : text(n); };
            auto page = [&](int first) {   // 1〜20行目に文章、21行目にモードライン(反転。行番号で毎回変わる)
                for(int r = 0; r < 20; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + docLine(first + r) + "\x1b[K");
                d.Feed("\x1b[21;1H\x1b[7m-- modeline L" + std::to_string(first) + std::string(80, '-') + "\x1b[m");
            };
            page(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            page(19);   // 19行送る: 重なって残るのは ``` の1行だけ(何度も出てくるので票にならない)
            w.Tick(d.screen, 4);
            CHECK(!w.stats.inferredScroll);   // 手がかりが無ければ推定しない
            page(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            w.HintPage(+1);                   // PageDown を送った
            page(19);
            w.Tick(d.screen, 4);
            CHECK(w.stats.inferredScroll && w.stats.inferFromHint && w.stats.scrollDelta == -19);
            CHECK(w.stats.inferTop == 0 && w.stats.inferBottom == 19);   // モードライン(21行目)は入らない
            const VisualGlyph* mode = w.Find(d.At(3, 20).id);
            CHECK(mode && !mode->Anim(AnimKind::Move).active);
        }

        // 縞模様(Csvi): 背景色は画面の行に付いたまま、文字だけが1行ずれる書き直しも、スクロールとみなす
        {
            Term d;
            VisualTerminal w;
            auto rows = [&](int first) {   // 偶数行は暗い背景。中身は first 番目から
                for(int r = 0; r < 20; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + (r % 2 ? "\x1b[48;5;235m" : "\x1b[m") +
                           text(first + r) + "\x1b[K\x1b[m");
            };
            rows(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            rows(1);
            w.Tick(d.screen, 4);
            CHECK(w.stats.inferredScroll && w.stats.scrollDelta == -1);
        }
        // 上下に分けた窓(上 11 行、下 10 行)で、低いほうをページ送り。重なって残る行が空の行と短い行だけでも、キーの手がかりで
        // 下の窓だけを滑らせる。ページの大きさは窓ごとに違う(上は 9 行、下は 8 行)
        {
            Term d;
            VisualTerminal w;
            auto bar = [&](int row, int n) {
                d.Feed("\x1b[" + std::to_string(row + 1) + ";1H\x1b[7m" + std::string(70, '-') + " L" + std::to_string(n) + "\x1b[K\x1b[m");
            };
            auto upper = [&](int first) {
                for(int r = 0; r < 11; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";1Hupper window line " + std::to_string(first + r) + "\x1b[K");
                bar(11, first);
            };
            auto lower = [&](int first) {
                for(int r = 0; r < 10; ++r) {
                    int k = first + r;
                    d.Feed("\x1b[" + std::to_string(r + 13) + ";1H" + (k % 8 >= 2 ? std::string(k % 7 * 3 + 2, 'a' + k / 8) + " text" : k % 16 == 0 ? "{" : k % 16 == 9 ? "}" : "") + "\x1b[K");
                }
                bar(22, first);
            };
            upper(0);
            lower(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            w.HintPage(+1);
            upper(9);
            w.Tick(d.screen, 4);
            CHECK(w.stats.inferredScroll && w.stats.scrollDelta == -9 && w.stats.inferBottom <= 10);
            for(int i = 0; i < 200; ++i) w.Tick(d.screen, 4);
            for(int first : {8, 16, 8}) {
                int delta = d.At(0, 14).ch == U'c' ? 8 : -8;   // 16 行目からなら、前のページへ
                w.HintPage(delta > 0 ? -1 : +1);
                lower(first);
                w.Tick(d.screen, 4);
                CHECK(w.stats.inferFromHint && w.stats.scrollDelta == delta && w.stats.inferTop == 12 && w.stats.inferBottom == 21);
                for(int i = 0; i < 200; ++i) w.Tick(d.screen, 4);
            }
        }
        // 短い帯: emacs で空の行で Enter を押すと、下の `return 0;` と `}` の2行だけが1行下がる。`}` は短くて票に
        // ならないので1票だけだが、帯がそっくり動き、空いた側も書き直されているので、スクロールとみなす
        {
            Term d;
            VisualTerminal w;
            const char* src[] = {"#include <stdio.h>", "", "int main(int argc, char **argv) {", "»   switch () {",
                                 "»   »   ", "»   default:", "»   »   break;", "»   }", "»   ", "»   return 0;", "}"};
            for(int r = 0; r < 11; ++r) d.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + src[r]);
            d.Feed("\x1b[23;1H\x1b[7m-UU-:---  F1  hoge.c      All   L9     (C/*l ws Abbrev)\x1b[m\x1b[24;1HWrote /tmp/hoge.c");
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            // ConPTY が送ってきたとおり: 9行目を消し、10行目を »   だけにして、その下に return 0; と } を書き直す
            d.Feed("\x1b[9;1H\x1b[K\x1b[10;5H\x1b[K\r\n»   return 0;\r\n}\x1b[23;2H\x1b[7m**\x1b[m\r\n\x1b[K\x1b[10;5H");
            w.Tick(d.screen, 4);
            CHECK(w.stats.inferredScroll && w.stats.scrollDelta == 1);
            const VisualGlyph* ret = w.Find(d.At(4, 10).id);   // 11行目の return の r は、1行上から滑ってくる
            CHECK(ret && ret->Anim(AnimKind::Move).active);
        }
        // 同じ行が並ぶ所(ローグの部屋)で @ が1行下がっただけなら、部屋の行がずれたとはみなさない
        {
            Term d;
            VisualTerminal w;
            auto room = [&](int at) {   // 17〜21行目が部屋の床。at 行目に @
                for(int r = 16; r < 21; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";60H" + (r == at ? "|@........|" : "|.........|"));
                d.Feed("\x1b[16;60H-----------\x1b[22;60H-----------");
            };
            room(17);
            d.Feed("\x1b[24;1HLevel: 6  Gold: 696  Hp: 18(26)");
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            room(18);
            d.Feed("\x1b[24;1HLevel: 6  Gold: 699  Hp: 19(26)");
            w.Tick(d.screen, 4);
            CHECK(!w.stats.inferredScroll);
        }
        // 中身がまったく別のものに変わったとき(重なる行が無い)は、スクロールとみなさない
        t.Feed("\x1b[2J");
        for(int r = 0; r < 20; ++r) t.Feed("\x1b[" + std::to_string(r + 1) + ";1Hcompletely different " + std::to_string(r));
        v.Tick(t.screen, 4);
        CHECK(!v.stats.inferredScroll);
    }

    Test("横スクロールの推定: 行を全部書き直して列がずれたら(Csvi の列の移動)、行ごと横に滑らせる");
    {
        auto cell = [](int n) { std::string s = "c" + std::to_string(1000 + n); return s + std::string(10 - s.size(), ' '); };
        auto table = [&](Term& d, int firstCol, bool stripe) {   // 20 行 × 8 列。各セルは 10 桁
            for(int r = 0; r < 20; ++r) {
                std::string line;
                for(int k = 0; k < 8; ++k) line += cell((firstCol + k) * 100 + r);   // 縦にずらしても一致しない中身
                d.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + (stripe && r % 2 ? "\x1b[48;5;235m" : "\x1b[m") + line + "\x1b[K\x1b[m");
            }
        };
        {
            Term d;
            VisualTerminal w;
            table(d, 0, true);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            table(d, 1, true);   // 1 列ぶん右へ: 中身は 10 桁左へ
            w.Tick(d.screen, 4);
            CHECK(w.stats.hScroll == 10 && w.stats.hScrollRows == 20 && !w.stats.inferredScroll);
            const VisualGlyph* g = w.Find(d.At(0, 5).id);   // 前は 11 桁目にあった文字: 右から滑ってくる
            CHECK(g && g->Anim(AnimKind::Move).active && g->Anim(AnimKind::Move).fromX == 10 * kCellWidth);
            CHECK(w.stats.vanishFireworks == 0);
        }
        {   // 設定で切れる
            Term d;
            VisualTerminal w;
            w.config.inferHScroll = false;
            table(d, 0, false);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            table(d, 1, false);
            w.Tick(d.screen, 4);
            CHECK(w.stats.hScroll == 0);
        }
        {   // 一部だけが横に動いた(テトリスのブロック): 壁などはずらさずに合うので、横スクロールとみなさない
            Term d;
            VisualTerminal w;
            auto board = [&](int pos) {
                for(int r = 0; r < 10; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";1H|" + std::string(pos, '.') + "[]" + std::string(20 - pos, '.') + "|  score line " + std::to_string(r));
            };
            board(4);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            board(6);
            w.Tick(d.screen, 4);
            CHECK(w.stats.hScroll == 0);
        }
    }
    Test("スクロールの推定: くり返しの多い表、すかすかの行、一部だけ動く画面");
    {
        // 4種類の行が不規則にくり返す表(Csvi の取引履歴など)を、1行ずらして書き直す: 縦のスクロール
        {
            Term d;
            VisualTerminal w;
            const int kinds[] = {1, 2, 3, 2, 0, 1, 2, 2, 1, 3, 2, 1, 2, 2, 1, 0, 2, 3, 1, 2};
            auto row = [&](int n) { return "stock " + std::to_string(7000 + kinds[n % 20] * 111) + "   \"   \"   \""; };
            auto draw = [&](int first) {
                for(int r = 0; r < 16; ++r) d.Feed("\x1b[" + std::to_string(r + 2) + ";1H" + row(first + r) + "\x1b[K");
            };
            d.Feed("\x1b[1;1Hheader line");
            draw(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            draw(1);
            w.Tick(d.screen, 4);
            CHECK(w.stats.inferredScroll && w.stats.scrollDelta == -1);
        }
        // 空白の多い行(" と数字だけ)の表を、列の幅だけ横にずらして書き直す: 横のスクロール
        {
            Term d;
            VisualTerminal w;
            auto table = [&](int firstCol) {
                for(int r = 0; r < 12; ++r) {
                    std::string line;
                    for(int k = 0; k < 6; ++k) {
                        int col = firstCol + k;
                        std::string cell = col < 4 ? "\"" : std::to_string(100 * col + r);
                        line += cell + std::string(12 - cell.size(), ' ');
                    }
                    d.Feed("\x1b[" + std::to_string(r + 1) + ";1H" + line + "\x1b[K");
                }
            };
            table(0);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            table(1);
            w.Tick(d.screen, 4);
            CHECK(w.stats.hScroll == 12);
        }
        // 動かない景色の中で、小さな絵が3行ぶん1桁動く(ASCII アートのアニメーション): 横スクロールではない
        {
            Term d;
            VisualTerminal w;
            for(int r = 0; r < 12; ++r) d.Feed("\x1b[" + std::to_string(r + 1) + ";1H~~~ water ~~~ line " + std::to_string(r) + " ~~~");
            auto fish = [&](int x) {
                for(int r = 0; r < 3; ++r)
                    d.Feed("\x1b[" + std::to_string(r + 14) + ";1H\x1b[2K\x1b[" + std::to_string(r + 14) + ";" + std::to_string(x + 1) + "H><((('>");
            };
            fish(10);
            for(int i = 0; i < 1000; ++i) w.Tick(d.screen, 4);
            fish(11);
            w.Tick(d.screen, 4);
            CHECK(w.stats.hScroll == 0);
        }
    }
    Test("代替画面 1049: 保存・切り替え・消去・復元");
    {
        Term t;
        t.Feed("main\r\nline2");
        GlyphId mainId = t.At(0).id;
        CHECK(t.screen.CursorX() == 5 && t.screen.CursorY() == 1);
        t.Feed("\x1b[?1049h");
        CHECK(t.screen.AlternateScreen());
        CHECK(t.At(0).ch == U' ' && t.At(0).id == 0);      // 代替画面は空
        CHECK(t.screen.CursorX() == 5 && t.screen.CursorY() == 1);   // カーソルはそのまま
        t.Feed("\x1b[H\x1b[31malt");
        CHECK(t.At(0).ch == U'a' && t.At(0).id != mainId);
        t.Feed("\x1b[?1049l");
        CHECK(!t.screen.AlternateScreen());
        CHECK(t.At(0).ch == U'm' && t.At(0).id == mainId);  // 主画面は元のまま(IDも)
        CHECK(t.At(0, 1).ch == U'l');
        CHECK(t.screen.CursorX() == 5 && t.screen.CursorY() == 1);   // カーソルを復元
        t.Feed("x");
        CHECK(t.At(5, 1).ch == U'x' && t.At(5, 1).fg == kDefaultFg); // 色も復元
        // もう一度入ると、前回の代替画面の内容は消えている
        t.Feed("\x1b[?1049h");
        CHECK(t.At(0).ch == U' ');
        t.Feed("\x1b[?1049l");
        // 二重の h / l は何もしない
        t.Feed("\x1b[?1049l");
        CHECK(t.At(0).ch == U'm');
    }

    Test("代替画面 47 / 1047 と、カーソルの保存(ESC 7/8, CSI s/u, ?1048)");
    {
        Term t;
        t.Feed("abc\x1b[?47hXY\x1b[?47l");
        CHECK(t.At(0).ch == U'a');
        t.Feed("\x1b[?47h");
        CHECK(t.At(3).ch == U'X');                          // 47 は消さない
        t.Feed("\x1b[?47l\x1b[?1047h");
        CHECK(t.At(3).ch == U'X');                          // 1047 は入るときは消さない
        t.Feed("\x1b[?1047l\x1b[?1047h");
        CHECK(t.At(3).ch == U' ');                          // 出るときに消している
        t.Feed("\x1b[?1047l");

        t.Feed("\x1b[3;4H\x1b" "7\x1b[10;10H\x1b" "8");
        CHECK(t.screen.CursorX() == 3 && t.screen.CursorY() == 2);
        t.Feed("\x1b[5;6H\x1b[s\x1b[1;1H\x1b[u");
        CHECK(t.screen.CursorX() == 5 && t.screen.CursorY() == 4);
        t.Feed("\x1b[7;8H\x1b[?1048h\x1b[1;1H\x1b[?1048l");
        CHECK(t.screen.CursorX() == 7 && t.screen.CursorY() == 6);
    }

    Test("リサイズ: 内容を保ち、はみ出しは切り、カーソルの行を残す");
    {
        Term t;
        t.Feed("hello\r\nあいう");
        GlyphId h = t.At(0).id;
        t.screen.Resize(120, 40);
        CHECK(t.screen.Columns() == 120 && t.screen.Rows() == 40);
        CHECK(t.At(0).ch == U'h' && t.At(0).id == h);
        CHECK(t.At(0, 1).ch == U'あ' && Consistent(t));
        CHECK(t.At(119, 39).ch == U' ');

        // 全角が右端で切れる: 先頭だけ残らない
        t.screen.Resize(5, 40);   // 「う」(4〜5列目)が右端で切れる
        CHECK(t.At(2, 1).ch == U'い' && t.At(3, 1).width == 0);
        CHECK(t.At(4, 1).ch == U' ' && t.At(4, 1).width == 1);
        CHECK(Consistent(t));

        // 行が減ってカーソルが外に出るなら、上の行を捨てる
        t.screen.Resize(80, 40);
        t.Feed("\x1b[30;1Hbottom");
        t.screen.Resize(80, 10);
        CHECK(t.screen.CursorY() == 9);
        CHECK(t.At(0, 9).ch == U'b');
        CHECK(Consistent(t));

        // 新しい大きさで動く(スクロール領域・最右列の折り返し・CSI r の既定値)
        t.Feed("\x1b[r\x1b[10;1H");
        t.Feed(std::string(80, 'z') + "q");
        CHECK(t.At(0, 9).ch == U'q' && t.At(79, 8).ch == U'z');
        CHECK(Consistent(t));
    }

    Test("リサイズ: 代替画面に居ても両方の画面がそろう");
    {
        Term t;
        t.Feed("\x1b[20;1Hmain\x1b[?1049h\x1b[Halt");
        t.screen.Resize(50, 10);
        CHECK(t.At(0).ch == U'a');
        t.Feed("\x1b[?1049l");
        // 戻り先のカーソル(20行目)が残るように主画面も上を捨てている
        CHECK(t.screen.CursorY() == 9 && t.screen.CursorX() == 4);
        CHECK(t.At(0, 9).ch == U'm');
        CHECK(Consistent(t));
    }

    Test("リサイズ: Visual層も新しい大きさで走査する");
    {
        Term t;
        VisualTerminal v;
        t.screen.Resize(30, 6);
        t.Feed("\x1b[6;30Hz");
        v.Tick(t.screen, 4);   // 範囲外を読まない(落ちない)
        Selection s;
        s.Set(0, 0, 99, 40);   // 古い大きさの選択でも、画面の外は読まない
        CHECK(SelectionText(t.screen, s).size() > 0);
    }

    Test("全角は2セル: 先頭+後続");
    {
        Term t;
        t.Feed("あいう");
        t.Dump(8);
        CHECK(t.At(0).ch == U'あ' && t.At(0).width == 2 && t.At(0).id != 0);
        CHECK(t.At(1).width == 0 && t.At(1).id == 0);
        CHECK(t.At(2).ch == U'い' && t.At(4).ch == U'う');
        CHECK(t.screen.CursorX() == 6);
        CHECK(Consistent(t));
    }

    Test("サロゲートペアと絵文字は2セル");
    {
        Term t;
        t.Feed("a𠮷b😀c");
        t.Dump(8);
        CHECK(t.At(1).ch == 0x20BB7 && t.At(1).width == 2);
        CHECK(t.At(3).ch == U'b');
        CHECK(t.At(4).ch == 0x1F600 && t.At(4).width == 2);
        CHECK(t.At(6).ch == U'c');
        CHECK(Consistent(t));
    }

    Test("右端: 全角は折り返して、最右列は空白");
    {
        Term t;
        t.Feed(std::string(kColumns - 1, 'a'));
        t.Feed("あ");
        t.Dump(3, 1);
        CHECK(t.At(kColumns - 1, 0).ch == U' ');
        CHECK(t.At(0, 1).ch == U'あ' && t.At(0, 1).width == 2);
        CHECK(Consistent(t));
    }

    Test("右端ぴったりに全角が収まるとき(98,99列)は折り返さない");
    {
        Term t;
        t.Feed(std::string(kColumns - 2, 'a'));
        t.Feed("あ");
        CHECK(t.At(kColumns - 2, 0).ch == U'あ');
        CHECK(t.At(kColumns - 1, 0).width == 0);
        t.Feed("b");   // 保留されていた折り返しが起きて、次の行の先頭へ
        CHECK(t.At(0, 1).ch == U'b');
        CHECK(Consistent(t));
    }

    Test("全角の先頭を半角で上書き → 残りの半分も空白");
    {
        Term t;
        t.Feed("あい\rx");
        t.Dump(6);
        CHECK(t.At(0).ch == U'x' && t.At(0).width == 1);
        CHECK(t.At(1).ch == U' ' && t.At(1).width == 1);
        CHECK(t.At(2).ch == U'い');
        CHECK(Consistent(t));
    }

    Test("全角の後続を半角で上書き → 先頭も空白");
    {
        Term t;
        t.Feed("あい\r\x1b[Cx");
        t.Dump(6);
        CHECK(t.At(0).ch == U' ' && t.At(0).width == 1);
        CHECK(t.At(1).ch == U'x');
        CHECK(Consistent(t));
    }

    Test("後続セルへの空白は全角を壊さない(ConPTYの履歴再描画)");
    {
        Term t;
        t.Feed("あい");
        GlyphId id = t.At(0).id;
        t.Feed("\x1b[1;2H ");               // あ の右半分へ空白
        t.Dump(6);
        CHECK(t.At(0).ch == U'あ' && t.At(0).width == 2 && t.At(0).id == id);
        CHECK(t.At(1).width == 0);
        CHECK(t.At(2).ch == U'い');
        CHECK(Consistent(t));
        // 同じ操作で、後続セルへ全角を重ねるときは従来どおり先頭を壊す
        t.Feed("\x1b[1;2Hう");
        CHECK(t.At(0).ch == U' ' && t.At(1).ch == U'う');
        CHECK(Consistent(t));
        // 全角の消去(先頭から空白2つ)は従来どおり消える
        Term u;
        u.Feed("あい\r  ");
        CHECK(u.At(0).ch == U' ' && u.At(0).width == 1 && u.At(1).width == 1);
        CHECK(u.At(2).ch == U'い');
        CHECK(Consistent(u));
    }

    Test("履歴再描画の再現: 先頭の「あ」は消えない");
    {
        // 実際のConPTYのシーケンス(history_trace.bin)と同じ形:
        // 「echo あああ...」の行へ、CUP→CUF→CUF のあと " いうえお..." を書く
        Term t;
        t.Feed("~')\xEF\xBE\x89 echo ");
        for(int i = 0; i < 20; ++i) t.Feed("あ");
        t.Feed("\x1b[1;9H\x1b[1C\x1b[2C いうえお 漢字\x1b[K");
        t.Dump(26);
        CHECK(t.At(10).ch == U'あ' && t.At(10).width == 2);
        CHECK(t.At(12).ch == U'い' && t.At(14).ch == U'う');
        CHECK(Consistent(t));
    }

    Test("全角を全角で半分ずらして上書き");
    {
        Term t;
        t.Feed("あいう\r\x1b[Cえ");   // 1列目から「え」→ あ・い の半分ずつを壊す
        t.Dump(8);
        CHECK(t.At(0).ch == U' ');
        CHECK(t.At(1).ch == U'え' && t.At(1).width == 2);
        CHECK(t.At(3).ch == U' ');
        CHECK(t.At(4).ch == U'う');
        CHECK(Consistent(t));
    }

    Test("同じ全角の再描画ではIDを維持(再発光しない)");
    {
        Term t;
        t.Feed("あ");
        GlyphId before = t.At(0).id;
        t.Feed("\rあ");
        CHECK(t.At(0).id == before);
        t.Feed("\rい");
        CHECK(t.At(0).id != before);
    }

    Test("EL: 全角を切る位置からの消去は全角ごと消す");
    {
        Term t;
        t.Feed("あいう\x1b[2G\x1b[K");   // カーソルは1列目(あの後続)
        t.Dump(8);
        CHECK(t.At(0).ch == U' ' && t.At(1).ch == U' ' && t.At(2).ch == U' ');
        CHECK(Consistent(t));
    }

    Test("EL 1: 先頭までの消去が全角の先頭で終わるなら後続も消す");
    {
        Term t;
        t.Feed("あいう\x1b[3G\x1b[1K");   // カーソルは2列目(いの先頭)まで消去
        t.Dump(8);
        CHECK(t.At(0).ch == U' ' && t.At(2).ch == U' ' && t.At(3).ch == U' ');
        CHECK(t.At(4).ch == U'う');
        CHECK(Consistent(t));
    }

    Test("ECH: 全角の片方だけ消そうとしても整合する");
    {
        Term t;
        t.Feed("あいう\x1b[2G\x1b[X");
        t.Dump(8);
        CHECK(t.At(0).ch == U' ' && t.At(1).ch == U' ');
        CHECK(t.At(2).ch == U'い');
        CHECK(Consistent(t));
    }

    Test("DCH: 文字の削除で全角が孤立しない");
    {
        Term t;
        t.Feed("あいう\r\x1b[P");    // 1セル削除(あの先頭を消す)
        t.Dump(8);
        CHECK(Consistent(t));
        CHECK(t.At(1).ch == U'い');
    }
    {
        Term t;
        t.Feed("aあい\r\x1b[2P");   // 'a'と「あ」の先頭の2セルを削除 → 「あ」の後続が孤立しない
        t.Dump(8);
        CHECK(Consistent(t));
        CHECK(t.At(0).ch == U' ' || t.At(0).ch == U'い');
    }
    {
        Term t;
        t.Feed("あいう\x1b[2G\x1b[P");  // 後続の位置から削除
        t.Dump(8);
        CHECK(Consistent(t));
    }

    Test("ICH: 文字の挿入で全角が割れない");
    {
        Term t;
        t.Feed("あい\x1b[2G\x1b[@");
        t.Dump(8);
        CHECK(Consistent(t));
    }
    {
        Term t;
        t.Feed("ab\r\x1b[@");       // 先頭に挿入 → 文字が右へずれる(IDは維持)
        GlyphId a = t.At(1).id;
        CHECK(t.At(1).ch == U'a' && a != 0);
        CHECK(Consistent(t));
    }
    {
        Term t;   // 右端に全角があって押し出される場合
        t.Feed(std::string(kColumns - 2, 'a'));
        t.Feed("あ");
        t.Feed("\r\x1b[@");
        CHECK(Consistent(t));
    }

    Test("スクロール: 全角もIDも崩れずに動く");
    {
        Term t;
        t.Feed("あ\r\n");
        GlyphId id = t.At(0, 0).id;
        for(int i = 0; i < kRows; ++i) t.Feed("\r\n");
        CHECK(t.At(0, 0).id != id);   // 画面外へ出た
        Term u;
        u.Feed("\x1b[2;1Hあ");
        id = u.At(0, 1).id;
        u.Feed("\x1b[1;1H\x1bM");     // 逆改行で下へスクロール
        CHECK(u.At(0, 2).id == id && u.At(0, 2).width == 2 && u.At(1, 2).width == 0);
        CHECK(Consistent(u));
    }

    Test("結合文字は読み捨て(崩れない)");
    {
        Term t;
        t.Feed("か\xE3\x82\x99き");   // か + 結合濁点 + き
        t.Dump(6);
        CHECK(t.At(0).ch == U'か' && t.At(2).ch == U'き');
        CHECK(Consistent(t));
    }

    Test("選択: テキスト抽出(行末の空白は削る、改行はCRLF)");
    {
        Term t;
        t.Feed("hello   \r\nworld");
        Selection s;
        s.Set(0, 0, 4, 1);
        CHECK(SelectionText(t.screen, s) == L"hello\nworld");
        s.Set(4, 1, 0, 0);   // 逆向きにドラッグしても同じ
        CHECK(SelectionText(t.screen, s) == L"hello\nworld");
        s.Set(1, 0, 3, 0);   // 1行の一部
        CHECK(SelectionText(t.screen, s) == L"ell");
        s.Set(2, 0, 2, 0);   // 1セルだけ
        CHECK(SelectionText(t.screen, s) == L"l");
        CHECK(SelectionText(t.screen, Selection{}) == L"");   // 未選択
    }

    Test("選択: 自動折り返しの行は改行を入れずにつなぐ");
    {
        Term t;
        t.Feed(std::string(kColumns, 'a') + "bcd\r\nxyz");
        CHECK(t.screen.RowWrapped(0));
        CHECK(!t.screen.RowWrapped(1));
        Selection s;
        s.Set(0, 0, 2, 1);
        CHECK(SelectionText(t.screen, s) == std::wstring(kColumns, L'a') + L"bcd");
        s.Set(0, 0, 2, 2);   // 明示的な改行(CRLF)は残す
        CHECK(SelectionText(t.screen, s) == std::wstring(kColumns, L'a') + L"bcd\nxyz");
    }

    Test("選択: 全角が入りきらず空けた最右列は、折り返しの連結で取り除く");
    {
        Term t;
        t.Feed(std::string(kColumns - 1, 'a') + "あい");
        CHECK(t.screen.RowWrapped(0));
        Selection s;
        s.Set(0, 0, 3, 1);
        CHECK(SelectionText(t.screen, s) == std::wstring(kColumns - 1, L'a') + L"あい");
    }

    Test("選択: 折り返しの記録はスクロールで一緒に動き、消去で消える");
    {
        Term t;
        t.Feed("\r\n" + std::string(kColumns, 'a') + "b");   // 2行目→3行目へ折り返す
        CHECK(t.screen.RowWrapped(1));
        t.Feed("\x1b[S");                                     // 1行上へスクロール
        CHECK(t.screen.RowWrapped(0) && !t.screen.RowWrapped(1));
        t.Feed("\x1b[1;1H\x1b[2K");
        CHECK(!t.screen.RowWrapped(0));
    }

    Test("選択: 全角の途中から始まっても、全角を割らない");
    {
        Term t;
        t.Feed("あいう");
        Selection s;
        s.Set(1, 0, 2, 0);   // あの後続セルから、いの先頭セルまで
        CHECK(SelectionText(t.screen, s) == L"あい");
        s.Set(0, 0, 0, 0);   // あの先頭だけ → 全角1文字
        CHECK(SelectionText(t.screen, s) == L"あ");
        // ハイライト: 全角の片方だけが塗られない
        s.Set(0, 0, 0, 0);
        CHECK(s.ContainsCell(t.screen, 1, 0));    // 後続セルも
        s.Set(1, 0, 1, 0);
        CHECK(s.ContainsCell(t.screen, 0, 0));    // 先頭セルも
        CHECK(!s.ContainsCell(t.screen, 2, 0));
    }

    Test("選択: サロゲートペアは1文字としてコピーされる");
    {
        Term t;
        t.Feed("a𠮷b");
        Selection s;
        s.Set(0, 0, 3, 0);
        CHECK(SelectionText(t.screen, s) == L"a\U00020BB7b");
    }

    Test("選択: ダブルクリックで語を選ぶ");
    {
        Term t;
        t.Feed("ls  /usr/local/bin  x\r\n日本語 abc");
        Selection s;
        SelectWordAt(t.screen, 8, 0, s);
        CHECK(SelectionText(t.screen, s) == L"/usr/local/bin");
        SelectWordAt(t.screen, 0, 0, s);
        CHECK(SelectionText(t.screen, s) == L"ls");
        SelectWordAt(t.screen, 3, 0, s);     // 空白の上 → 空白1つ(コピーすると空)
        CHECK(s.active && SelectionText(t.screen, s).empty());
        SelectWordAt(t.screen, 3, 1, s);     // 全角の後続セルをクリック → 語全体
        CHECK(SelectionText(t.screen, s) == L"日本語");
        SelectWordAt(t.screen, 8, 1, s);
        CHECK(SelectionText(t.screen, s) == L"abc");
    }

    Test("マウスの報告: クリック・ドラッグ・ホバーをモードに合わせて送る");
    {
        App app;
        RecordingPty pty;
        app.pty = &pty;
        KeyModifiers none;
        // 求められていなければ送らない(端末の範囲選択になる)
        CHECK(!app.MouseButton(0, true, 4, 2, none, 0, 0) && pty.sent.empty());

        FeedApp(app, "\x1b[?1000h\x1b[?1006h");   // 押した・離した、SGR 形式
        CHECK(app.MouseButton(0, true, 4, 2, none, 0, 0));
        CHECK(app.MouseButton(0, false, 4, 2, none, 0, 0));
        CHECK(pty.sent == "\x1b[<0;5;3M\x1b[<0;5;3m");   // 1 から数える。離したら m
        pty.sent.clear();
        KeyModifiers ctrl;
        ctrl.control = true;
        app.MouseButton(2, true, 0, 0, ctrl, 0, 0);       // 右 + Ctrl(16)
        CHECK(pty.sent == "\x1b[<18;1;1M");
        pty.sent.clear();
        app.MouseMove(5, 2, 0, none);                       // 1000 では動きは送らない
        CHECK(pty.sent.empty());

        FeedApp(app, "\x1b[?1002h");                        // ボタンを押しての移動(ドラッグ)
        app.MouseButton(0, true, 1, 1, none, 0, 0);
        pty.sent.clear();
        CHECK(app.MouseMove(1, 1, 0, none) && pty.sent.empty());   // 同じセルの中の動きは送らない
        app.MouseMove(2, 1, 0, none);
        CHECK(pty.sent == "\x1b[<32;3;2M");                 // 左 + 動き(32)
        pty.sent.clear();
        app.MouseMove(3, 1, -1, none);                      // ボタンなしの動きは、1002 では送らない
        CHECK(pty.sent.empty());

        FeedApp(app, "\x1b[?1003h");                        // ボタンなしの移動も(ホバー)
        app.MouseMove(4, 1, -1, none);
        CHECK(pty.sent == "\x1b[<35;5;2M");                 // ボタンなし(3)+ 動き(32)
        pty.sent.clear();
        app.MouseMove(500, -3, -1, none);                   // 窓の外: 端のセルにそろえる
        CHECK(pty.sent == "\x1b[<35;" + std::to_string(kColumns) + ";1M");
        pty.sent.clear();

        KeyModifiers shift;
        shift.shift = true;                                 // Shift を押していれば、端末の操作に
        CHECK(!app.MouseButton(0, true, 1, 1, shift, 0, 0) && !app.MouseMove(6, 1, -1, shift) && pty.sent.empty());

        app.ime.active = true;                              // IME で変換中は送らない(ホイールも)
        CHECK(!app.MouseButton(0, true, 1, 1, none, 0, 0) && !app.MouseMove(7, 1, -1, none));
        app.Wheel(1, 1, 1, false, false);
        CHECK(pty.sent.empty());
        app.ime.active = false;

        FeedApp(app, "\x1b[?1006l");                        // 従来の形: 32 を足したバイト。離しはボタン 3
        app.MouseButton(1, true, 2, 3, none, 0, 0);
        app.MouseButton(1, false, 2, 3, none, 0, 0);
        CHECK(pty.sent == std::string("\x1b[M") + char(32 + 1) + char(32 + 3) + char(32 + 4) +
                          "\x1b[M" + char(32 + 3) + char(32 + 3) + char(32 + 4));
        pty.sent.clear();

        FeedApp(app, "\x1b[?1003l\x1b[?9h");                // X10: 押したときだけ、修飾なし
        app.MouseButton(0, true, 0, 0, ctrl, 0, 0);
        app.MouseButton(0, false, 0, 0, ctrl, 0, 0);
        CHECK(pty.sent == std::string("\x1b[M") + char(32) + char(33) + char(33));
    }

    Test("OSC 52: アプリがクリップボードに書く(BEL / ST、分かれて届く、日本語)。読み出しと壊れた中身は無視");
    {
        Term t;
        std::vector<std::string> got;
        t.parser.clipboardWrite = [&](const std::string& s) { got.push_back(s); };
        t.Feed("a\x1b]52;c;aGVsbG8=\x07" "b");                    // "hello"、終わりは BEL
        CHECK(got.size() == 1 && got[0] == "hello");
        CHECK(t.At(0).ch == U'a' && t.At(1).ch == U'b');          // 前後の文字はふつうに出る
        t.Feed("\x1b]52;;5pel5pys6Kqe\x1b\\");                    // "日本語"、宛先なし、終わりは ST
        CHECK(got.size() == 2 && got[1] == "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
        t.Feed("\x1b]52;p;d29y");                                 // 分かれて届く
        t.Feed("bGQ=\x07");
        CHECK(got.size() == 3 && got[2] == "world");
        t.Feed("\x1b]52;c;?\x07");                                // 読み出しの要求: 答えない
        t.Feed("\x1b]52;c;not*base64\x07");                       // base64 でない
        t.Feed("\x1b]52;c;\x07");                                 // 空
        t.Feed("\x1b]0;title\x07\x1b]8;;http://x\x07");           // ほかの OSC は読み捨てる
        CHECK(got.size() == 3);
        std::string big = "\x1b]52;c;" + std::string(VtParser::kOscMax, 'A') + "\x07";
        t.Feed(big);                                              // 上限を超えたものは捨てる
        CHECK(got.size() == 3);
        t.Feed("\x1b]52;c;eA==\x07");                             // その後もふつうに使える
        CHECK(got.size() == 4 && got[3] == "x");

        App app;
        std::vector<std::wstring> clip;
        app.setClipboard = [&](const std::wstring& s) { clip.push_back(s); };
        FeedApp(app, "\x1b]52;c;5pel5pys6Kqe\x07");
        CHECK(clip.size() == 1 && clip[0] == L"日本語");
        FeedApp(app, "\x1b]52;c;YQpiDQpj\x07");                  // "a\nb\r\nc": 改行は送られたまま(CR LF にするのは OS の層)
        CHECK(clip.size() == 2 && clip[1] == L"a\nb\r\nc");
        app.settings.clipboardWrite = false;                      // 設定で切ると入れない
        FeedApp(app, "\x1b]52;c;aGVsbG8=\x07");
        CHECK(clip.size() == 2);
    }

    Test("閉じる前の確認: 動いているプログラムの名前。重なりを除き、多ければ省き、設定で切れる");
    {
        struct BusyPty : RecordingPty {
            std::vector<std::string> names;
            std::vector<std::string> RunningPrograms() override { return names; }
        } busy;
        App app;
        CHECK(app.ProgramsEndedByClose().empty());                // シェルが無い
        app.pty = &busy;
        CHECK(app.ProgramsEndedByClose().empty());                // シェルが待っているだけ
        busy.names = {"vim", "sleep", "vim", "\xe6\x97\xa5\xe6\x9c\xac"};
        CHECK(app.ProgramsEndedByClose() == L"vim, sleep, 日本");
        busy.names = {"a", "b", "c", "d", "e", "f"};
        CHECK(app.ProgramsEndedByClose() == L"a, b, c, d, e, f");
        busy.names.push_back("g");
        CHECK(app.ProgramsEndedByClose() == L"a, b, c, d, e, f, …");
        app.settings.confirmClose = false;
        CHECK(app.ProgramsEndedByClose().empty());
    }

    Test("OSC 0 / 2: タイトル。制御文字を除き、リセットで空に。形の文字列の置き換え");
    {
        App app;
        int notified = 0;
        app.titleChanged = [&] { ++notified; };
        FeedApp(app, "\x1b]0;/home/chika\x07");
        CHECK(app.AppTitle() == L"/home/chika" && notified == 1);
        FeedApp(app, "\x1b]2;vim \xe6\x97\xa5\xe6\x9c\xac\x1b\\");   // ST で終わる、日本語
        CHECK(app.AppTitle() == L"vim 日本" && notified == 2);
        FeedApp(app, "\x1b]2;vim \xe6\x97\xa5\xe6\x9c\xac\x07");     // 同じなら知らせない
        CHECK(notified == 2);
        FeedApp(app, "\x1b]1;icon\x07");                              // アイコン名は読み捨てる
        CHECK(app.AppTitle() == L"vim 日本");
        FeedApp(app, "\x1b]0;a\x7f" "b\xc2\x85" "c\x07");              // DEL と C1 は取り除く
        CHECK(app.AppTitle() == L"abc");
        FeedApp(app, "\x1b]0;" + std::string(400, 'x') + "\x07");     // 長すぎる分は切る
        CHECK(app.AppTitle().size() == kTitleMax);
        FeedApp(app, "\x1b" "c");                                     // RIS で空に
        CHECK(app.AppTitle().empty());
        FeedApp(app, "\x1b]0;t\x07");
        app.ResetTerminal();                                          // 端末のリセットでも空に
        CHECK(app.AppTitle().empty());

        const std::vector<std::pair<std::wstring, std::wstring>> v = {
            {L"title", L"/home"}, {L"size", L"80×24"}, {L"app", L"AHRT"}, {L"hdr", L""}};
        CHECK(FormatTitle(L"{title}{hdr}", v) == L"/home");
        CHECK(FormatTitle(L"{title} - {app}  [{size}]", v) == L"/home - AHRT  [80×24]");
        CHECK(FormatTitle(L"{unknown} {title", v) == L"{unknown} {title");   // 知らない名前と閉じていない { はそのまま
    }

    Test("文字にならない Ctrl のキー: C-M-a は ESC ^A、C-M-% などは設定で modifyOtherKeys の形");
    {
        App app;
        RecordingPty pty;
        app.pty = &pty;
        KeyModifiers ctrlAlt, ctrlAltShift, ctrl, ctrlShift;
        ctrlAlt.control = ctrlAlt.alt = true;
        ctrlAltShift = ctrlAlt;
        ctrlAltShift.shift = true;
        ctrl.control = true;
        ctrlShift = ctrl;
        ctrlShift.shift = true;
        CHECK(app.KeyWithoutChar(U'a', ctrlAlt) && pty.sent == "\x1b\x01");   // C-M-a
        pty.sent.clear();
        CHECK(app.KeyWithoutChar(U'F', ctrlAltShift) && pty.sent == "\x1b\x06");   // 大文字も同じ制御文字
        pty.sent.clear();
        CHECK(app.KeyWithoutChar(U'@', ctrlAlt) && pty.sent == std::string("\x1b") + '\0');
        pty.sent.clear();
        // 表せないキーは、設定が無効なら送らない(bash に余計な文字が入らないように)
        CHECK(!app.KeyWithoutChar(U'%', ctrlAltShift) && pty.sent.empty());
        CHECK(!app.KeyWithoutChar(U';', ctrl) && pty.sent.empty());
        app.settings.modifyOtherKeys = true;
        CHECK(app.KeyWithoutChar(U'%', ctrlAltShift) && pty.sent == "\x1b[27;8;37~");   // C-M-%(Shift も数える)
        pty.sent.clear();
        CHECK(app.KeyWithoutChar(U';', ctrl) && pty.sent == "\x1b[27;5;59~");           // C-;
        pty.sent.clear();
        CHECK(app.KeyWithoutChar(U'%', ctrlShift) && pty.sent == "\x1b[27;6;37~");      // C-%
        pty.sent.clear();
        CHECK(app.KeyWithoutChar(U'a', ctrlAlt) && pty.sent == "\x1b\x01");            // 表せるキーは従来の形のまま
        pty.sent.clear();
        KeyModifiers alt;
        alt.alt = true;
        CHECK(!app.KeyWithoutChar(U'%', alt) && pty.sent.empty());   // Ctrl なしは扱わない(WM_SYSCHAR で届く)
    }

    Test("選択: トリプルクリックで行(折り返しでつながった論理行)を選ぶ");
    {
        Term t;
        std::string longLine(kColumns + 10, 'a');            // 1行と10文字(折り返す)
        t.Feed("first line  \r\n" + longLine + "\r\nlast");
        Selection s;
        SelectLineAt(t.screen, 0, s);
        CHECK(SelectionText(t.screen, s) == L"first line");    // 行末の空白は削る
        SelectLineAt(t.screen, 2, s);                          // 折り返された後半をクリック → 論理行の全体
        CHECK(s.anchorY == 1 && s.caretY == 2);
        CHECK(SelectionText(t.screen, s) == std::wstring(kColumns + 10, L'a'));   // 改行なしでつなぐ
        SelectLineAt(t.screen, 1, s);
        CHECK(SelectionText(t.screen, s) == std::wstring(kColumns + 10, L'a'));
        SelectLineAt(t.screen, 3, s);
        CHECK(SelectionText(t.screen, s) == L"last");
    }

    Test("選択: クリックだけでは選択にならず、ドラッグで選択になる");
    {
        Selection s;
        s.Begin(3, 2);
        CHECK(!s.active && s.dragging);
        s.Update(3, 2);
        CHECK(!s.active);
        s.Update(5, 2);
        CHECK(s.active);
        CHECK(s.Contains(4, 2) && !s.Contains(6, 2) && !s.Contains(2, 2));
        s.Update(3, 2);          // 元の位置へ戻したら選択なし
        CHECK(!s.active);
        s.Begin(10, 1);
        s.Update(2, 3);          // 複数行: 途中の行は全部含む
        CHECK(s.Contains(0, 2) && s.Contains(kColumns - 1, 2));
        CHECK(!s.Contains(9, 1) && s.Contains(10, 1));
        s.Clear();
        CHECK(!s.active && !s.dragging);
    }

    Test("選択: 見る位置や画面が動いても、選んだ文字に付いていく");
    {
        App app; NullDisplay display; app.display = &display; app.Start();
        const int rows = app.screen.Rows();
        for(int i = 0; i < rows + 20; ++i) app.OnOutput("L" + std::to_string(i) + "\r\n");
        const int top = (int)app.screen.TopLine();   // いちばん上に見えている行(L の番号と同じ)
        CHECK(top == 21);
        app.selection.Set(0, 2, 2, 3);
        const std::wstring picked = app.SelectedText();
        CHECK(picked == L"L23\nL24");
        app.ScrollViewBy(10);                         // さかのぼっても、選択は同じ文字
        CHECK(app.selection.active && app.selection.anchorY == 12 && app.SelectedText() == picked);
        app.ScrollViewBy(-10);
        app.OnOutput("a\r\nb\r\nc\r\nd\r\n");         // 出力で上へ流れて、見えなくなっても
        CHECK(app.selection.caretY == -1 && app.SelectedText() == picked);
        app.screen.SetHistoryLimit(5);                // 選んだ行が、上限で捨てられた
        app.OnOutput("e\r\nf\r\ng\r\nh\r\n");
        CHECK(app.SelectedText() == L"L24");
        app.OnOutput("i\r\n");
        CHECK(app.SelectedText().empty());
        app.selection.Set(0, 0, 3, 1);
        app.OnOutput("\x1b[?1049h");                  // 代替画面へ移ったら解除
        CHECK(!app.selection.active);
    }

    Test("ミニマップ: 決まった行数だけを見せ、見ている所が外へ出たときだけずれる");
    {
        MinimapWindow m;
        auto top = [&](int viewTop, int total = 10032, long long base = 0, bool hold = false) {
            m.Update(base, total, viewTop, 32, 2000, hold); return m.first; };
        CHECK(top(500, 532) == 0 && !m.Partial());        // 少なければ全部
        CHECK(top(10000) == 8032 && m.Partial());         // 最新の行まで
        CHECK(top(8032) == 8032);                         // 中で動く間は、ずれない
        CHECK(top(8000) == 8000);                         // 外へ出たら、入るところまで
        CHECK(top(9000) == 8000);                         // 戻っても、ついてこない
        CHECK(top(10000) == 8032);                        // 最新まで戻れば、元の位置
        CHECK(top(9000, 10132) == 8132);                  // 最新を見せているときは、出力を追う
        CHECK(top(9000, 10232, 0, true) == 8132);         // ドラッグ中は追わない
        CHECK(top(4000, 10232) == 4000);
        CHECK(top(3990, 10232, 10) == 3990);              // 古い 10 行が捨てられても、同じ行を見せる
        CHECK(top(0) == 0);
        for(float t : {0.0f, 0.3f, 1.0f}) {               // 中のどこを押しても、地図は動かない
            const int v = m.ViewTopAt(t, 32);
            CHECK(top(v) == 0);
        }
        CHECK(m.JumpTo(0.5f, 32) == 5000 && m.first == 4016 && top(5000) == 4016);
        m.Reset();
        CHECK(top(9999) == 8032);
        CHECK(top(5, 20) == 0 && m.count == 20);          // 画面より少なくても壊れない
    }

    Test("ミニマップ: 端からはみ出してドラッグすると、地図ごとその先へ動く");
    {
        App app; NullDisplay display; app.display = &display; app.Start();
        app.UseVirtualClock();
        const int rows = app.screen.Rows();
        for(int i = 0; i < 6000; ++i) app.OnOutput("L\r\n");
        auto draw = [&] {
            const int viewTop = app.screen.HistorySize() - app.screen.ViewOffset();
            app.minimap.Update(app.screen.TopLine() - viewTop, app.screen.HistorySize() + rows, viewTop, rows, 2000, true);
        };
        auto run = [&](int frames) { for(int i = 0; i < frames; ++i) { app.AdvanceVirtualClock(1.0 / 60); app.Frame(true); draw(); } };
        app.ScrollViewBy(10); draw(); run(1);
        const int first = app.minimap.first;
        app.DragMinimap(350, 700); draw(); run(30);       // 中を押しても、地図は動かない
        CHECK(app.minimap.first == first && !app.MinimapPushing() && app.screen.ViewOffset() > 900);
        app.DragMinimap(-1, 700);
        CHECK(app.MinimapPushing() && app.WantsFrame());
        run(60);
        CHECK(app.minimap.first < first - 300 && app.minimap.first > first - 900);
        run(600);
        CHECK(app.minimap.first == 0 && !app.MinimapPushing());
        app.DragMinimap(710, 700); run(900);              // 下へ。いまの画面までは戻り切らない
        CHECK(app.screen.ViewOffset() == 1 && !app.MinimapPushing());
        app.StopMinimapDrag();
        app.DragMinimapBar(0.0f); draw();
        CHECK(app.screen.ViewOffset() == app.screen.HistorySize() && app.minimap.first == 0);
    }

    Test("選択: 端までドラッグすると、自動でスクロールして続きを選ぶ");
    {
        App app; NullDisplay display; app.display = &display; app.Start();
        app.UseVirtualClock();
        const int rows = app.screen.Rows(), height = rows * app.cell.height;
        for(int i = 0; i < rows + 100; ++i) app.OnOutput("L" + std::to_string(i) + "\r\n");
        auto run = [&](int frames) { for(int i = 0; i < frames; ++i) { app.AdvanceVirtualClock(1.0 / 60); app.Frame(true); } };
        run(1);
        const int anchorLine = (int)app.screen.TopLine() + 3;
        app.selection.Begin(3, 3);
        run(30);
        CHECK(app.screen.ViewOffset() == 0);
        app.DragSelection(0, app.cell.height + 1, height);   // 窓の中では動かない
        run(30);
        CHECK(app.screen.ViewOffset() == 0 && !app.AutoScrolling());
        app.DragSelection(0, 0, height);                     // 上端
        CHECK(app.AutoScrolling() && app.WantsFrame());
        run(60);
        const int slow = app.screen.ViewOffset();
        CHECK(slow >= 10 && slow <= 40);
        CHECK(app.selection.caretY == 0 && app.selection.anchorY == 3 + slow);
        app.DragSelection(0, -3 * app.cell.height, height);   // 離れるほど速い
        run(600);
        CHECK(app.screen.ViewOffset() == app.screen.HistorySize() && !app.AutoScrolling());
        const std::wstring all = app.SelectedText();
        CHECK(all.rfind(L"L0\nL1\n", 0) == 0);
        const std::wstring end = L"\nL" + std::to_wstring(anchorLine);
        CHECK(all.size() > end.size() && all.compare(all.size() - end.size(), end.size(), end) == 0);
        app.DragSelection(0, height + 5 * app.cell.height, height);   // 下へ戻ると、いまの画面で止まる
        run(600);
        CHECK(app.screen.ViewOffset() == 0 && !app.AutoScrolling() && app.selection.caretY == rows - 1);
        app.ScrollViewBy(20);
        CHECK(app.AutoScrolling());
        app.StopAutoScroll();
        CHECK(!app.AutoScrolling());
        // 押しただけで動かしていないときは、出力でずれても選択にならない
        app.selection.Begin(2, 2);
        app.ScrollViewBy(-20);
        app.OnOutput("x\r\ny\r\n");
        CHECK(!app.selection.active);
    }

    Test("選択: 選んだ後に、両端をつかんで動かす・Shift+クリックで近いほうの端を動かす");
    {
        App app; NullDisplay display; app.display = &display; app.Start();
        app.OnOutput("0123456789\r\nabcdefghij\r\n\xE3\x81\x82\xE3\x81\x84x\r\n");
        const int w = app.cell.width, h = app.cell.height, height = app.screen.Rows() * h;
        app.selection.Set(2, 0, 4, 1);
        CHECK(app.SelectedText() == L"23456789\nabcde");
        CHECK(app.SelectionEndAt(2 * w, h / 2) == Selection::kStart);
        CHECK(app.SelectionEndAt(5 * w + 2, h + h / 2) == Selection::kEnd);
        CHECK(app.SelectionEndAt(5 * w, h / 2) == Selection::kNoEnd);        // 行が違う
        CHECK(app.SelectionEndAt(7 * w, h + h / 2) == Selection::kNoEnd);    // 遠い
        app.GrabSelectionEnd(Selection::kStart);
        CHECK(app.SelectedText() == L"23456789\nabcde");                     // つかんだだけでは変わらない
        CHECK(!app.DragSelection(2 * w + 1, h / 2, height));
        CHECK(app.DragSelection(6 * w - 1, h / 2, height) && app.SelectedText() == L"6789\nabcde");
        app.DragSelection(8 * w, h + h / 2, height);                         // もう片方の端を越えた
        CHECK(app.SelectedText() == L"efgh");
        app.DragSelection(4 * w, h + h / 2, height);
        CHECK(app.selection.active && app.SelectedText() == L"e");           // 1 文字だけでも消えない
        app.StopAutoScroll();
        app.selection.dragging = false;
        app.GrabSelectionEnd(Selection::kEnd);
        app.DragSelection(0, 2 * h + h / 2, height);                         // 行頭まで = 前の行の終わりまで
        CHECK(app.SelectedText() == L"efghij");
        app.selection.Set(0, 2, 1, 2);                                       // 全角の後ろの端は、右半分の右
        CHECK(app.SelectedText() == L"あ" && app.SelectionEndAt(2 * w, 2 * h + 1) == Selection::kEnd);
        app.selection.Set(3, 0, 6, 0);
        app.selection.ExtendNearest(1, 0, app.screen.Columns());
        CHECK(app.SelectedText() == L"123456");
        app.selection.ExtendNearest(8, 0, app.screen.Columns());
        CHECK(app.SelectedText() == L"12345678");
        app.selection.ExtendNearest(3, 0, app.screen.Columns());             // 中を押したら、近いほうが縮む
        CHECK(app.SelectedText() == L"345678");
        app.ClearSelection();
        CHECK(app.SelectionEndAt(3 * w, 1) == Selection::kNoEnd);
    }

    Test("ペースト: 改行・制御文字・ブラケット");
    {
        CHECK(PasteText(L"a\r\nb\nc\rd", false) == "a\rb\rc\rd");
        CHECK(PasteText(L"a\tb", false) == "a\tb");
        CHECK(PasteText(L"x\x1b[201~y", false) == "x[201~y");       // ESC は取り除く
        CHECK(PasteText(L"a\x07" L"b\x7f" L"c", false) == "abc");     // BEL・DEL
        CHECK(PasteText(L"あ\U00020BB7", false) == "\xE3\x81\x82\xF0\xA0\xAE\xB7");
        CHECK(PasteText(L"a\xD800" L"b", false) == "ab");              // 対にならないサロゲート
        CHECK(PasteText(L"ab", true) == "\x1b[200~ab\x1b[201~");
        CHECK(PasteText(L"", false).empty());
    }

    Test("ブラケットペーストの要求(CSI ? 2004 h/l)");
    {
        Term t;
        CHECK(!t.screen.BracketedPaste());
        t.Feed("\x1b[?2004h");
        CHECK(t.screen.BracketedPaste());
        t.Feed("\x1b[?2004l");
        CHECK(!t.screen.BracketedPaste());
    }

    Test("同期出力(CSI ? 2026 h/l): 囲まれている間だけ立ち、h のたびに数え、リセットで消える");
    {
        Term t;
        CHECK(!t.screen.SyncOutput() && t.screen.SyncBegins() == 0);
        t.Feed("\x1b[?2026hAB");
        CHECK(t.screen.SyncOutput() && t.screen.SyncBegins() == 1);
        t.Feed("\x1b[?2026l");
        CHECK(!t.screen.SyncOutput());
        t.Feed("\x1b[?2026h\x1b[?2026h");   // 続けて h: 新しい画面の始まりとして数える
        CHECK(t.screen.SyncOutput() && t.screen.SyncBegins() == 3);
        t.Feed("\x1b" "c");                  // RIS
        CHECK(!t.screen.SyncOutput());
    }

    Test("ランダム入力でも不変条件が保たれる");
    {
        Term t;
        unsigned seed = 12345;
        auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
        const char* pieces[] = {"あ", "い", "漢", "a", "b", "𠮷", "😀", "\r", "\n", "\b",
                                "\x1b[@", "\x1b[3@", "\x1b[P", "\x1b[3P", "\x1b[K", "\x1b[1K",
                                "\x1b[2K", "\x1b[X", "\x1b[2X", "\x1b[5G", "\x1b[99G", "\x1b[100G",
                                "\x1b[2C", "\x1b[3D", "\x1b[L", "\x1b[M", "\x1b[S", "\x1b[T"};
        bool ok = true;
        for(int i = 0; i < 20000 && ok; ++i) {
            t.Feed(pieces[rnd() % (sizeof(pieces) / sizeof(*pieces))]);
            if(!Consistent(t)) {
                std::printf("  不変条件が壊れた(step %d)\n", i);
                ok = false;
            }
        }
        CHECK(ok);
    }

    Test("記録: JSON の文字列、切れた UTF-8、asciicast v2 の行");
    {
        CHECK(Recorder::JsonString("a\"b\\c") == "\"a\\\"b\\\\c\"");
        CHECK(Recorder::JsonString("\x1b[1m\r\n\t") == "\"\\u001b[1m\\r\\n\\t\"");
        CHECK(Recorder::JsonString("\xe3\x81\x82") == "\"\xe3\x81\x82\"");          // あ はそのまま
        CHECK(Recorder::JsonString("x\xff" "y") == "\"x\\ufffdy\"");               // 正しくないバイト
        CHECK(Recorder::JsonString("\xed\xa0\x80") == "\"\\ufffd\\ufffd\\ufffd\"");  // サロゲート
        CHECK(Recorder::IncompleteUtf8Tail("ab") == 0);
        CHECK(Recorder::IncompleteUtf8Tail("a\xe3") == 1);
        CHECK(Recorder::IncompleteUtf8Tail("a\xe3\x81") == 2);
        CHECK(Recorder::IncompleteUtf8Tail("a\xe3\x81\x82") == 0);
        CHECK(Recorder::IncompleteUtf8Tail("\xf0\x9f\x98") == 3);

        const char* path = "bin/recorder_test.cast";
        Recorder rec;
        Recorder::Clock::time_point t0{};
        double seconds = 0;
        rec.now = [&] { return t0 + std::chrono::duration_cast<Recorder::Clock::duration>(std::chrono::duration<double>(seconds)); };
        rec.Output("lost");   // 始める前は書かない
        rec.Start(std::fopen(path, "wb"), 80, 25, 1700000000, "");
        CHECK(rec.Active());
        seconds = 0.5;
        rec.Output("a\xe3\x81");   // あ が 2 回に分かれて届く
        seconds = 0.75;
        rec.Output("\x82" "b");
        seconds = 1;
        rec.Resize(100, 30);
        rec.Mark("enter");
        rec.Stop();
        CHECK(!rec.Active());
        std::FILE* in = std::fopen(path, "rb");
        std::string text;
        for(int ch; in && (ch = std::fgetc(in)) != EOF;) text += (char)ch;
        if(in) std::fclose(in);
        std::remove(path);
        CHECK(text ==
              "{\"version\": 2, \"width\": 80, \"height\": 25, \"timestamp\": 1700000000, \"env\": {\"TERM\": \"xterm-256color\"}}\n"
              "[0.500000, \"o\", \"a\"]\n"
              "[0.750000, \"o\", \"\xe3\x81\x82" "b\"]\n"
              "[1.000000, \"r\", \"100x30\"]\n"
              "[1.000000, \"ahrt\", \"enter\"]\n");
    }

    Test("記録: いまの画面を描く出力(Snapshot)を流すと、同じ画面になる");
    {
        Term a;
        a.Feed("plain \x1b[1;31mred bold\x1b[0m \x1b[3;4:3;48;2;1;2;3mx\x1b[0m\r\n");
        a.Feed("\xe6\x97\xa5\xe6\x9c\xac \x1b[44m  \x1b[0m end\r\n\r\n\x1b[7mrev\x1b[0m");
        a.Feed("\x1b[5;7H");
        Term b;
        b.Feed(Recorder::Snapshot(a.screen));
        bool same = true;
        for(int y = 0; y < a.screen.Rows(); ++y)
            for(int x = 0; x < a.screen.Columns(); ++x) {
                const TerminalCell &p = a.At(x, y), &q = b.At(x, y);
                if(p.ch != q.ch || p.fg != q.fg || p.bg != q.bg || p.width != q.width || p.bold != q.bold ||
                   p.italic != q.italic || p.underline != q.underline) {
                    if(same) std::printf("  differs at %d,%d\n", x, y);
                    same = false;
                }
            }
        CHECK(same);
        CHECK(b.screen.CursorX() == 6 && b.screen.CursorY() == 4);
        Term alt;
        alt.Feed("\x1b[?1049h\x1b[?25lA");
        Term c;
        c.Feed(Recorder::Snapshot(alt.screen));
        CHECK(c.screen.AlternateScreen() && !c.screen.CursorVisible() && c.At(0, 0).ch == U'A');
    }

    Test("記録: App が出力・大きさ・Enter を書く");
    {
        const char* path = "bin/recorder_app_test.cast";
        App app;
        FeedApp(app, "before");
        app.StartRecording(std::fopen(path, "wb"), 0);
        app.OnOutput("hi");
        app.ResizeToClient(50 * app.cell.width, 20 * app.cell.height);
        app.KeyDown(Key::Enter, KeyModifiers{});
        app.StopRecording();
        std::FILE* in = std::fopen(path, "rb");
        std::string text;
        for(int ch; in && (ch = std::fgetc(in)) != EOF;) text += (char)ch;
        if(in) std::fclose(in);
        std::remove(path);
        CHECK(text.find("\"o\", \"\\u001b[0m\\u001b[H\\u001b[2J\\u001b[1H\\u001b[0mbefore") != std::string::npos);   // いまの画面
        CHECK(text.find("\"ahrt\", \"cell ") != std::string::npos);
        CHECK(text.find("\"o\", \"hi\"]") != std::string::npos);
        CHECK(text.find("\"r\", \"50x20\"]") != std::string::npos);
        CHECK(text.find("\"ahrt\", \"enter\"]") != std::string::npos);
    }
    Test("再生: 記録の読み込み(JSON の文字列、見出し、壊れた行)");
    {
        std::string s;
        size_t pos = 0;
        CHECK(ParseJsonString("\"a\\\"b\\\\\\n\\u001b\\u65e5\"", pos, s) && s == "a\"b\\\n\x1b\xe6\x97\xa5");
        pos = 0;
        CHECK(ParseJsonString("\"\\ud83d\\ude00\"", pos, s) && s == "\xf0\x9f\x98\x80");   // サロゲートの組
        pos = 0;
        CHECK(ParseJsonString("\"\\ud83dx\"", pos, s) && s == "\xef\xbf\xbdx");            // 組でなければ U+FFFD
        pos = 0;
        CHECK(!ParseJsonString("\"unterminated", pos, s));

        Cast cast;
        std::string error;
        CHECK(ParseCast("{\"version\": 2, \"width\": 100, \"height\": 30}\n"
                        "[0.5, \"o\", \"hi\"]\n"
                        "broken line\n"
                        "\n"
                        "[0.25, \"r\", \"90x20\"]\n"          // 時刻が戻ったら前にそろえる
                        "[1.0, \"ahrt\", \"enter\"]",
                        cast, error));
        CHECK(cast.width == 100 && cast.height == 30 && cast.events.size() == 3);
        CHECK(cast.events[0].type == "o" && cast.events[0].data == "hi" && cast.events[0].time == 0.5);
        CHECK(cast.events[1].type == "r" && cast.events[1].time == 0.5);
        CHECK(cast.Length() == 1.0);
        CHECK(!ParseCast("{\"version\": 3, \"term\": {\"cols\": 80, \"rows\": 24}}\n", cast, error));
        CHECK(!ParseCast("[0.1, \"o\", \"x\"]\n", cast, error));
        CHECK(!ParseCast("", cast, error));

        // 記録したものを読むと、同じ出来事になる
        const char* path = "bin/cast_roundtrip.cast";
        Recorder rec;
        rec.Start(std::fopen(path, "wb"), 80, 24, 0, "");
        std::string tricky = "\x1b[31m\"q\"\\ \xe6\x97\xa5\r\n\x7f";
        rec.Output(tricky);
        rec.Mark("ime 1 10 10 \xe3\x81\x82 \xe3\x81\x84");
        rec.Stop();
        std::FILE* in = std::fopen(path, "rb");
        std::string text;
        for(int ch; in && (ch = std::fgetc(in)) != EOF;) text += (char)ch;
        if(in) std::fclose(in);
        std::remove(path);
        CHECK(ParseCast(text, cast, error) && cast.events.size() == 2 && cast.events[0].data == tricky &&
              cast.events[1].data == "ime 1 10 10 \xe3\x81\x82 \xe3\x81\x84");
    }

    Test("再生: 時刻どおりに流す。大きさは記録のとおり。Space で一時停止。シェルへは何も送らない");
    {
        struct WritePty : Pty {
            std::string written;
            void Write(const std::string& s) override { written += s; }
            void Resize(int, int) override {}
        };
        Cast cast;
        cast.width = 40;
        cast.height = 10;
        cast.events = {{0.1, "o", "one"}, {0.2, "r", "30x8"}, {0.3, "o", "\r\ntwo"}, {0.5, "ahrt", "enter"}};
        App app;
        int fit = 0, changed = 0, fitCols = 0, fitRows = 0;
        app.fitGrid = [&](int c, int r) { ++fit; fitCols = c; fitRows = r; };
        app.playbackChanged = [&] { ++changed; };
        app.StartPlayback(cast);
        CHECK(app.Playing() && app.PlaybackRunning() && app.WantsFrame());
        CHECK(app.screen.Columns() == 40 && app.screen.Rows() == 10 && fitCols == 40 && fitRows == 10);
        app.ResizeToClient(100 * app.cell.width, 50 * app.cell.height);   // 窓の大きさでは変えない
        CHECK(app.screen.Columns() == 40 && app.screen.Rows() == 10);
        app.AdvancePlayback(0.05);
        CHECK(app.screen.CellAt(0, 0).ch == U' ');
        app.AdvancePlayback(0.1);   // 0.15 秒: "one" まで
        CHECK(app.screen.CellAt(0, 0).ch == U'o' && app.screen.CellAt(2, 0).ch == U'e');
        CHECK(app.screen.Columns() == 40);
        app.TypeChar(U' ', false);   // 一時停止: 進めても流れない
        CHECK(app.PlaybackPaused() && !app.PlaybackRunning());
        app.AdvancePlayback(1.0);
        CHECK(app.screen.Columns() == 40 && app.PlaybackPosition() < 0.2);
        app.TypeChar(U' ', false);   // 再開
        app.AdvancePlayback(0.2);    // 0.35 秒: 大きさの変更と "two"
        CHECK(app.screen.Columns() == 30 && app.screen.Rows() == 8 && fitCols == 30 && fitRows == 8);
        CHECK(app.screen.CellAt(0, 1).ch == U't');
        CHECK(!app.PlaybackEnded());
        app.AdvancePlayback(1.0);
        CHECK(app.PlaybackEnded() && !app.PlaybackRunning() && app.PlaybackPosition() == 0.5);
        CHECK(changed >= 4);   // 始め・一時停止・再開・終わり
        // 打った文字やキーは、シェルへ送らない(pty があっても)
        WritePty pty;
        app.pty = &pty;
        app.TypeChar(U'x', false);
        app.KeyDown(Key::Enter, KeyModifiers{});
        CHECK(pty.written.empty());
    }

    Test("再生: IME の変換中の文字列と確定を流す");
    {
        Cast cast;
        cast.events = {{0.1, "ahrt", "ime-start"},
                       {0.2, "ahrt", "ime 1 10 10 \xe3\x81\x82\xe3\x81\x84"},
                       {0.3, "ahrt", "commit \xe3\x81\x82\xe3\x81\x84"},
                       {0.4, "ahrt", "ime-end"}};
        App app;
        NullDisplay display;
        app.display = &display;
        app.StartPlayback(cast);
        app.AdvancePlayback(0.25);
        CHECK(app.ime.active && app.ime.text == U"\u3042\u3044" && app.ime.caret == 1);
        CHECK(app.ime.target.size() == 2 && app.ime.target[0] == 1 && app.ime.target[1] == 0);
        app.AdvancePlayback(0.1);
        CHECK(!app.ime.active && app.committed.active && app.committed.text == U"\u3042\u3044");
        app.AdvancePlayback(0.1);
        CHECK(app.PlaybackEnded() && !app.ime.active);
    }
    Test("IME: 最下行からあふれたら画面を持ち上げ、確定のスクロールと引き換える");
    {
        struct LiftDisplay : NullDisplay { bool SupportsLift() const override { return true; } };
        auto start = [](App& app, Display& display) {
            app.display = &display;
            app.settings.columns = 20;
            app.screen.Resize(20, 6);
            app.UseVirtualClock();
            app.Start();
            FeedApp(app, "one\r\ntwo\r\nthree\r\nfour\r\nfive\r\n$ 45678901234567");   // 最下行の 16 桁目まで
        };
        auto run = [](App& app, int frames) {
            for(int i = 0; i < frames; ++i) { app.AdvanceVirtualClock(1.0 / 60); app.NeedsDraw(); app.Frame(true); }
        };
        auto compose = [](App& app, const std::u32string& text) {
            CompositionView v;
            v.active = true;
            v.text = text;
            v.target.assign(text.size(), 0);
            v.clauseStart.assign(text.size(), 0);
            v.caret = (int)text.size();
            app.StartComposition();
            app.UpdateComposition(nullptr, &v);
        };
        // 1文字目の「o」(1行目)と「five」の「f」(5行目)の、見えている高さ
        auto shownY = [](App& app, int row, int col) {
            std::vector<GlyphDraw> list;
            app.visual.CollectGlyphs(list);
            GlyphId id = app.screen.CellAt(col, row).id;
            const VisualGlyph* g = app.visual.Find(id);
            float y = -1e9f;
            if(g) for(const GlyphDraw& d : list) if(d.ch == g->ch && std::fabs(d.x - g->x) < 0.5f && std::fabs(d.y - g->y) < 200 ) {
                if(y < -1e8f || std::fabs(d.y - g->y) < std::fabs(y - g->y)) y = d.y;
            }
            return y - app.visual.LiftPx();
        };
        const std::u32string text = U"\u3042\u3044\u3046\u3048";   // 8 セル: 16 桁目から次の行へ 4 セルあふれる
        const std::string bytes = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86\xe3\x81\x88";
        for(int wait : {2, 0}) {   // 確定: スクロールが来て、見えている行は動かない(次のフレームより前に届いても)
            App app; LiftDisplay display; start(app, display);
            run(app, 120);
            CHECK(app.visual.LiftPx() == 0);
            compose(app, text);
            run(app, 60);
            const float h = (float)app.cell.height;
            CHECK(app.visual.LiftPx() == h);
            int col, row;
            app.CompositionAnchor(col, row);
            CHECK(row == 5);                         // 候補の窓は、持ち上げた後の行(いちばん下)に出す
            app.CellAt(0, 0, col, row);
            CHECK(row == 1);                         // マウスの位置も、見えている行
            float before = shownY(app, 4, 0);        // 「five」
            CHECK(std::fabs(before - 3 * h) < 0.5f);
            app.UpdateComposition(&text, nullptr);
            app.EndComposition();
            run(app, wait);
            CHECK(app.visual.LiftPx() == h);         // 送り返されるのを待つ間は、下ろさない
            app.OnOutput(bytes);
            bool still = true;
            int traded = 0;
            for(int i = 0; i < 60; ++i) {
                run(app, 1);
                traded += app.visual.stats.liftTraded;
                if(std::fabs(shownY(app, 3, 0) - before) > 0.6f) still = false;   // スクロールして 4 行目になった「five」
            }
            CHECK(still);
            CHECK(traded == 1);
            CHECK(app.visual.LiftPx() == 0);
        }
        {   // 取り消し: すぐに下りる
            App app; LiftDisplay display; start(app, display);
            run(app, 60);
            compose(app, text);
            run(app, 60);
            app.EndComposition();
            run(app, 3);
            CHECK(app.visual.LiftPx() < app.cell.height);
            run(app, 60);
            CHECK(app.visual.LiftPx() == 0);
        }
        {   // 確定してもスクロールしなかった(文字を出さないアプリ): 少し待って下りる
            App app; LiftDisplay display; start(app, display);
            run(app, 60);
            compose(app, text);
            run(app, 60);
            app.UpdateComposition(&text, nullptr);
            app.EndComposition();
            run(app, 120);
            CHECK(app.visual.LiftPx() == 0);
        }
        {   // 変換中に、裏の出力でスクロールしても、引き換えない
            App app; LiftDisplay display; start(app, display);
            run(app, 60);
            compose(app, text);
            run(app, 60);
            app.OnOutput("\r\n$ 45678901234567");
            run(app, 1);
            CHECK(app.visual.stats.liftTraded == 0);
            run(app, 60);
            CHECK(app.visual.LiftPx() == app.cell.height);
        }
        {   // 対応していない描画では、持ち上げない。あふれなければ持ち上げない
            App app; NullDisplay plain; start(app, plain);
            compose(app, text);
            run(app, 30);
            CHECK(app.visual.LiftPx() == 0);
            App app2; LiftDisplay display; start(app2, display);
            compose(app2, U"\u3042");
            run(app2, 30);
            CHECK(app2.visual.LiftPx() == 0);
        }
    }
    Test("出現: 先に届いた1行目は続きの Bulk にまとめ、最後のプロンプトの行は Burst にする");
    {
        struct Scene {
            NullDisplay display;
            App app;
            Scene() {
                app.display = &display;
                app.settings.columns = 40;
                app.screen.Resize(40, 10);
                app.UseVirtualClock();
                app.Start();
            }
            void Frames(int n) { while(n-- > 0) { app.AdvanceVirtualClock(1.0 / 60); app.NeedsDraw(); app.Frame(true); } }
            const VisualGlyph& At(int col, int row) { return *app.visual.Find(app.screen.CellAt(col, row).id); }
        };
        const std::string rest = "second line of the output\r\nthird line of the output\r\n";
        {   // 1行目だけが1フレーム早く届く。プロンプトは続きと同じ更新で届く
            Scene s;
            s.app.OnOutput("first line of the output\r\n");
            s.Frames(1);
            CHECK(s.At(0, 0).born == AnimKind::Burst && s.At(0, 0).fireAtStart);
            s.app.OnOutput(rest + "$ prompt> ");
            s.Frames(1);
            CHECK(s.app.visual.stats.joinedBulk == 20);
            CHECK(s.At(0, 0).born == AnimKind::Bulk && !s.At(0, 0).fireAtStart && s.At(23, 0).born == AnimKind::Bulk);
            CHECK(!s.At(0, 0).Anim(AnimKind::Burst).active);
            CHECK(s.At(0, 1).born == AnimKind::Bulk && s.At(0, 2).born == AnimKind::Bulk);
            CHECK(s.At(0, 3).born == AnimKind::Burst && s.At(0, 3).fireAtStart);
            CHECK(s.app.visual.stats.fireworks == 2);   // すぐ出るのは、出力のいちばん下の行の両端だけ
        }
        {   // 1行目の効果が始まった後に届いた続きとは、まとめない
            Scene s;
            s.app.OnOutput("first line of the output\r\n");
            s.Frames(12);
            s.app.OnOutput(rest);
            s.Frames(1);
            CHECK(s.At(0, 0).born == AnimKind::Burst && s.app.visual.stats.joinedBulk == 0);
        }
        {   // 間に空いた行があれば、まとめない
            Scene s;
            s.app.OnOutput("first line of the output\r\n");
            s.Frames(1);
            s.app.OnOutput("\r\n" + rest);
            s.Frames(1);
            CHECK(s.At(0, 0).born == AnimKind::Burst);
        }
        {   // 代替画面では、カーソルの行も Bulk のまま
            Scene s;
            s.app.OnOutput("\x1b[?1049h\x1b[H" + rest + "status line of the app");
            s.Frames(1);
            CHECK(s.At(0, 2).born == AnimKind::Bulk);
        }
    }
    Test("スクロール: 同じ文字ばかりの行が並んでいても、動いた範囲を狭く取り違えない");
    {
        NullDisplay display;
        App app;
        app.display = &display;
        app.settings.columns = 10;
        app.screen.Resize(10, 6);
        app.UseVirtualClock();
        app.Start();
        auto frame = [&] { app.AdvanceVirtualClock(1.0 / 60); app.NeedsDraw(); app.Frame(true); };
        FeedApp(app, "one\r\ntwo\r\nthree\r\naaaaaaaaaa\r\naaaaaaaaaa\r\naaaaaaa");
        app.NeedsDraw();
        for(int i = 0; i < 60; ++i) frame();
        app.OnOutput("aaa\r\n\x1b[5;10Haaa");   // 行を埋めてからスクロールし、続きを書く(ConPTY と同じ)
        frame();
        CHECK(app.visual.stats.scrollDelta == -1);
        CHECK(app.visual.stats.scrollNarrowed == 0);
    }
    Test("IME: 変換を続けたまま先頭だけを確定しても、残りの位置が動かない");
    {
        struct KeepDisplay : NullDisplay {
            CompositionView last;
            void SetComposition(const CompositionView& v) override { last = v; }
        } display;
        App app;
        app.display = &display;
        app.settings.columns = 20;
        app.screen.Resize(20, 6);
        app.UseVirtualClock();
        app.Start();
        auto view = [](const std::u32string& text) {
            CompositionView v;
            v.active = true;
            v.text = text;
            v.target.assign(text.size(), 0);
            v.clauseStart.assign(text.size(), 0);
            v.caret = (int)text.size();
            return v;
        };
        auto endCol = [&] {   // 描いている文字列の終わりの桁
            std::vector<CompositionCell> cells;
            LayoutComposition(display.last, app.screen.CursorX(), app.screen.CursorY(), 20, cells);
            return cells.back().row * 20 + cells.back().col;
        };
        app.StartComposition();
        CompositionView v = view(U"\u3042\u3044\u3046\u3048");
        app.UpdateComposition(nullptr, &v);
        CHECK(endCol() == 8);
        const std::u32string head = U"\u3042\u3044";
        v = view(U"\u3046\u3048");
        app.UpdateComposition(&head, &v);          // 先頭の2文字だけ確定
        CHECK(endCol() == 8 && display.last.text.size() == 4 && display.last.caret == 4);
        app.OnOutput("\x1b[m\xe3\x81\x82");         // 1文字だけ送り返されてきた
        CHECK(endCol() == 8 && display.last.text.size() == 3 && display.last.gone == 2);
        app.OnOutput("\x1b[1;3H \x1b[1;3H");      // 行末などで、空白とカーソル移動だけが届いた
        CHECK(endCol() == 8 && display.last.text.size() == 3 && display.last.gone == 2);
        app.OnOutput("\xe3\x81\x84");
        CHECK(endCol() == 8 && display.last.text == v.text && display.last.gone == 4);
        const std::u32string one = U"\u3046";      // 送り返される前に、続けて確定
        v = view(U"\u3048");
        app.UpdateComposition(&one, &v);
        const std::u32string two = U"\u3048";
        v = view(U"\u304a");
        app.UpdateComposition(&two, &v);
        CHECK(display.last.text == U"\u3046\u3048\u304a" && endCol() == 10);
        app.OnOutput("*");                         // 別の形で表示するアプリ
        CHECK(display.last.text == U"\u304a");
        app.UpdateComposition(&two, &v);
        app.AdvanceVirtualClock(0.3);              // 送り返されてこない
        app.NeedsDraw();
        app.Frame(true);
        CHECK(display.last.text == U"\u304a");
        auto count = [](const char32_t* sent, const std::u32string& out) {
            bool other;
            return EchoedCount(sent, std::vector<char32_t>(out.begin(), out.end()), other);
        };
        CHECK(count(U"mH", U"\x1b[m\x1b[1Hx") == 0);
        CHECK(count(U"ab", U"\x1b]0;ab\x07" U"a \x1b[2;3H" U"b") == 2);
        CHECK(count(U"ab", U"\x1b[") == 0);
    }
    Test("記録と再生: さかのぼって見る位置(ホイールなど)");
    {
        std::string lines;
        for(int i = 0; i < 60; ++i) lines += "line " + std::to_string(i) + "\r\n";
        const char* path = "bin/recorder_view_test.cast";
        NullDisplay display;
        App app;
        app.display = &display;
        app.Start();
        app.StartRecording(std::fopen(path, "wb"), 0);
        app.OnOutput(lines);
        app.Frame(true);
        app.ScrollViewBy(5);   // ホイールでさかのぼる
        app.Frame(true);
        app.Frame(true);       // 変わっていなければ書かない
        app.ScrollViewBy(-5);
        app.Frame(true);
        app.StopRecording();
        std::FILE* in = std::fopen(path, "rb");
        std::string text;
        for(int ch; in && (ch = std::fgetc(in)) != EOF;) text += (char)ch;
        if(in) std::fclose(in);
        std::remove(path);
        size_t at5 = text.find("\"ahrt\", \"view 5\"]"), at0 = text.find("\"ahrt\", \"view 0\"]");
        CHECK(at5 != std::string::npos && at0 != std::string::npos && at5 < at0);
        CHECK(text.find("view 5", at5 + 20) == std::string::npos);   // 1 回だけ

        Cast cast;
        std::string error;
        CHECK(ParseCast(text, cast, error));
        App player;
        player.display = &display;
        player.Start();
        player.StartPlayback(cast);
        bool sawBack = false;
        for(const CastEvent& e : cast.events) {
            player.AdvancePlayback(e.time - player.PlaybackPosition() + 1e-6);
            if(e.data == "view 5") sawBack = player.screen.ViewOffset() == 5;
        }
        CHECK(sawBack && player.screen.ViewOffset() == 0 && player.PlaybackEnded());
    }
    Test("書き出し: 仮想の時計で 1 フレームずつ進める");
    {
        Cast cast;
        std::string error;
        CHECK(ParseCast("{\"version\": 2, \"width\": 20, \"height\": 5}\n"
                        "[0.5, \"o\", \"A\"]\n[1.0, \"o\", \"B\"]\n", cast, error));
        NullDisplay display;
        App app;
        app.display = &display;
        app.Start();
        app.UseVirtualClock();
        app.StartPlayback(cast);
        int frameA = -1, frameB = -1;
        for(int frame = 0; frame < 120 && !app.PlaybackEnded(); ++frame) {
            app.Frame(true);
            if(frameA < 0 && app.screen.CellAt(0, 0).ch == U'A') frameA = frame;
            if(frameB < 0 && app.screen.CellAt(1, 0).ch == U'B') frameB = frame;
            app.AdvanceVirtualClock(1.0 / 60);
        }
        // 実際の時刻(このループはすぐ終わる)ではなく、進めた時刻で届く: 0.5 秒 = 30 フレーム目、1 秒 = 60 フレーム目
        CHECK(frameA == 30 || frameA == 31);
        CHECK(frameB == 60 || frameB == 61);
        app.TogglePlaybackPause();   // 書き出し中は止めない
        CHECK(!app.PlaybackPaused());
    }
    Test("再生: 途中から(SeekPlayback)、長さを決めて(SetPlaybackEnd)");
    {
        Cast cast;
        std::string error;
        CHECK(ParseCast("{\"version\": 2, \"width\": 20, \"height\": 5}\n"
                        "[1.0, \"o\", \"A\"]\n[2.0, \"o\", \"B\"]\n[3.0, \"o\", \"C\"]\n", cast, error));
        NullDisplay display;
        App app;
        app.display = &display;
        app.Start();
        app.StartPlayback(cast);
        app.SeekPlayback(1.5);   // A はすぐに出る
        CHECK(app.screen.CellAt(0, 0).ch == U'A' && app.screen.CellAt(1, 0).ch == U' ');
        CHECK(app.PlaybackPosition() == 1.5 && app.PlaybackRunning());
        app.SetPlaybackEnd(2.5);
        app.AdvancePlayback(5.0);   // 2.5 で終わる: B は出て、C は出ない
        CHECK(app.screen.CellAt(1, 0).ch == U'B' && app.screen.CellAt(2, 0).ch == U' ');
        CHECK(app.PlaybackEnded() && app.PlaybackPosition() == 2.5);
    }
    Test("壊れた入力: 大きすぎる CSI の値、1 桁の画面、壊れた記録");
    {
        Term t;
        // 桁の多い値で int があふれ、カーソルが負になって画面の外へ書かないこと
        t.Feed("\x1b[2147483647C" "a");
        CHECK(t.screen.CursorX() == kColumns - 1);
        t.Feed("\x1b[99999999999999999999D" "b");
        CHECK(t.screen.CursorX() == 1 && t.At(0, 0).ch == U'b');
        t.Feed("\x1b[99999999999;99999999999H" "c\x1b[1;99999999999r\x1b[99999999999L\x1b[99999999999@");
        std::string many = "\x1b[";
        for(int i = 0; i < 100000; ++i) many += "1;";
        t.Feed(many + "m" "d");   // 値の多すぎる SGR は捨てる(落ちない)
        CHECK(true);

        // 1 桁の画面は 2 桁にする(全角が入らず、後ろ半分が行の外へはみ出すので)
        Term narrow;
        narrow.screen.Resize(1, 3);
        CHECK(narrow.screen.Columns() == 2);
        narrow.Feed("\xe6\x97\xa5\xe6\x97\xa5x");   // 日日x
        CHECK(narrow.At(0, 0).ch == U'日' && narrow.At(0, 1).ch == U'日');

        // 記録: 無限大や途方もない時刻の行は捨てる
        Cast cast;
        std::string error;
        CHECK(ParseCast("{\"version\": 2, \"width\": 1, \"height\": 5}\n[inf, \"o\", \"a\"]\n[1e300, \"o\", \"b\"]\n"
                        "[nan, \"o\", \"c\"]\n[1.5, \"o\", \"d\"]\n", cast, error));
        CHECK(cast.events.size() == 1 && cast.events[0].data == "d" && cast.Length() == 1.5);

        // 再生中は、記録の中の OSC 52 でクリップボードに書かない(仕込まれたコマンドを貼らせないように)
        NullDisplay display;
        App app;
        app.display = &display;
        app.Start();
        std::vector<std::wstring> clip;
        app.setClipboard = [&](const std::wstring& s) { clip.push_back(s); };
        CHECK(ParseCast("{\"version\": 2, \"width\": 20, \"height\": 5}\n"
                        "[0.1, \"o\", \"\\u001b]52;c;5pel5pys6Kqe\\u0007x\"]\n[0.2, \"ahrt\", \"view 99999999999999\"]\n",
                        cast, error));
        app.StartPlayback(cast);
        app.AdvancePlayback(1.0);
        CHECK(clip.empty() && app.screen.CellAt(0, 0).ch == U'x' && app.PlaybackEnded());
    }
    Test("DCS / APC / PM / SOS の文字列は読み捨てる。ESC D / ESC E");
    {
        Term t;
        auto row = [&](int y, int n) { std::u32string s; for(int x = 0; x < n; ++x) s += t.At(x, y).ch; return s; };
        // sixel(DCS)、kitty の画像(APC)、PM、SOS: 中身を画面に出さない
        t.Feed("a\x1bPq#0;2;0;0;0#0~~@@\x1b\\b\x1b_Gf=24,s=1;AAAA\x1b\\c\x1b^pm\x1b\\d\x1bXsos\x1b\\e");
        CHECK(row(0, 6) == U"abcde ");
        // 終わりの抜けた文字列は、次の ESC の命令で打ち切る(後ろの出力を飲み込まない)
        t.Feed("\r\n\x1bPbroken\x1b[1mf");
        CHECK(row(1, 2) == U"f " && t.At(0, 1).bold);
        // CAN で打ち切る
        t.Feed("\r\n\x1bPxyz\x18g");
        CHECK(row(2, 2) == U"g ");
        // ESC D は列をそのまま1行下へ、ESC E は次の行の頭へ
        t.Feed("\x1b[5;3Hh\x1b" "Di\x1b" "Ej");
        CHECK(t.At(2, 4).ch == U'h' && t.At(3, 5).ch == U'i' && t.At(0, 6).ch == U'j');
    }

    Test("ESC の中間の文字(ESC ( B など)と、DEC の罫線の文字集合");
    {
        Term t;
        auto row = [&](int y, int n) { std::u32string s; for(int x = 0; x < n; ++x) s += t.At(x, y).ch; return s; };
        // tput sgr0 の ESC ( B ESC [ m: B を画面に出さない
        t.Feed("a\x1b(B\x1b[mb\x1b#3c\x1b%Gd\x1b$(Be");
        CHECK(row(0, 6) == U"abcde ");
        // ESC ( 0 で罫線に、ESC ( B で戻る
        t.Feed("\r\n\x1b(0lqkxmj\x1b(Blq");
        CHECK(row(1, 8) == U"┌─┐│└┘lq");
        // ESC ) 0 で G1 を罫線にし、SO / SI で切り替える
        t.Feed("\r\n\x1b)0x\x0ex\x0fx");
        CHECK(row(2, 3) == U"x│x");
        // DECSC / DECRC は文字集合も戻す。RIS で既定へ
        t.Feed("\r\n\x1b(0\x1b" "7\x1b(Bq\x1b" "8q");
        CHECK(row(3, 1) == U"─");   // 戻った位置に、罫線の文字集合で書く
        t.Feed("\x1b" "c" "q");
        CHECK(t.At(0, 0).ch == U'q');
        // 途中で切れた中間の命令: 改行は効かせる
        t.Feed("\x1b(\nz");
        CHECK(t.screen.CursorY() == 1);
    }

    Test("タブ(HT・HTS・TBC・CHT・CBT)、REP、CNL / CPL");
    {
        Term t;
        t.Feed("a\tb");
        CHECK(t.At(8).ch == U'b' && t.screen.CursorX() == 9);
        t.Feed("\r\x1b[3g\x1b[4G\x1bH\r\tc");                       // タブ位置を全部消して、4 桁目だけに
        CHECK(t.At(3).ch == U'c');
        t.Feed("\x1b[1;20H\x1b[Zd");                                  // 逆向き: 4 桁目へ
        CHECK(t.At(3).ch == U'd');
        t.Feed("\x1b[1;1H\x1b[3gx\x1b[2I");                          // タブ位置が無ければ右端
        CHECK(t.screen.CursorX() == t.screen.Columns() - 1);
        Term u;
        u.Feed("-\x1b[4b|");
        CHECK(u.At(4).ch == U'-' && u.At(5).ch == U'|');
        u.Feed("\x1b(0q\x1b[2b\x1b(B");                               // 罫線に読み替えた文字をくり返す
        CHECK(u.At(6).ch == U'─' && u.At(8).ch == U'─');
        u.Feed("\x1b[3;5H\x1b[2Ee\x1b[Ff");
        CHECK(u.At(0, 4).ch == U'e' && u.At(0, 3).ch == U'f');
        // 端末の幅が変わっても、増えた桁は 8 桁ごと
        Term w;
        w.screen.Resize(120, 10);
        w.Feed("\x1b[1;100H\tz");
        CHECK(w.At(104).ch == U'z');
    }

    Test("原点モード(CSI ? 6 h)、自動折り返しを切る(CSI ? 7 l)、ソフトリセット(CSI ! p)、DECALN(ESC # 8)");
    {
        Term t;
        t.Feed("\x1b[5;10r\x1b[?6h\x1b[1;1Ha");
        CHECK(t.At(0, 4).ch == U'a');
        t.Feed("\x1b[99;1Hb");                                        // 範囲の外へは出ない
        CHECK(t.At(0, 9).ch == U'b');
        t.Feed("\x1b[?6l\x1b[1;1Hc");
        CHECK(t.At(0, 0).ch == U'c');
        Term u;
        const int cols = u.screen.Columns();
        u.Feed("\x1b[?7l\x1b[1;" + std::to_string(cols - 1) + "Hxyz");
        CHECK(u.At(cols - 1).ch == U'z' && u.At(cols - 2).ch == U'x' && u.screen.CursorY() == 0);
        u.Feed("\x1b[!p\x1b[1;" + std::to_string(cols) + "Hpq");     // ソフトリセットで折り返しが戻る
        CHECK(u.At(0, 1).ch == U'q');
        Term v;
        v.Feed("\x1b[3;5r\x1b#8");
        CHECK(v.At(0, 0).ch == U'E' && v.At(v.screen.Columns() - 1, v.screen.Rows() - 1).ch == U'E');
        CHECK(v.screen.CursorX() == 0 && v.screen.CursorY() == 0);
    }

    Test("問い合わせへの返事(CSI 5 n / 6 n / ? 6 n / c / > c / > q)。ConPTY と再生では送らない");
    {
        Term t;
        std::string replies;
        t.parser.reply = [&](const std::string& s) { replies += s; };
        t.Feed("\x1b[3;7H\x1b[6n\x1b[5n\x1b[?6n\x1b[c\x1b[0c\x1b[>c\x1b[>0q");
        CHECK(replies == "\x1b[3;7R\x1b[0n\x1b[?3;7R\x1b[?62;22c\x1b[?62;22c\x1b[>1;277;0c"
                         "\x1bP>|AHRT " AHRT_VERSION_STRING "\x1b\\");
        replies.clear();
        // 文字・背景・カーソルの色の問い合わせ(OSC 10 / 11 / 12)。同じ終わりの印で答える
        t.Feed("\x1b]11;?\x1b\\\x1b]10;?\x07\x1b]12;?\x1b\\");
        CHECK(replies == "\x1b]11;rgb:0a0a/0a0a/0e0e\x1b\\\x1b]10;rgb:eeee/eeee/eeee\x07"
                         "\x1b]12;rgb:2626/4f4f/7878\x1b\\");
        replies.clear();
        t.Feed("\x1b]11;rgb:0/0/0\x07");                             // 色を変える要求には答えない
        CHECK(replies.empty());
        t.Feed("\x1b[2;4r\x1b[?6h\x1b[2;3H\x1b[6n");                  // 原点モードでは範囲の上端から
        CHECK(replies == "\x1b[2;3R");

        struct AnsweringPty : RecordingPty { bool AnswersQueries() const override { return true; } };
        App app;
        RecordingPty conpty;
        app.pty = &conpty;
        FeedApp(app, "\x1b[6n");
        CHECK(conpty.sent.empty());                                   // ConPTY は自分で答える
        AnsweringPty unix;
        app.pty = &unix;
        FeedApp(app, "\x1b[6n");
        CHECK(unix.sent == "\x1b[1;1R");
    }
    std::printf(failures ? "\n%d FAILED\n" : "\nALL PASSED\n", failures);
    return failures ? 1 : 0;
}

// SPDX-License-Identifier: Apache-2.0
// screen.h — 端末の真実: セルの格子・カーソル・スクロール領域・色
// アニメーション状態は持たない(それは animation.h)。
#pragma once
#include "common.h"
#include "unicode.h"

// 端末が自分でスクロールした記録。行 top〜bottom(0 から)の範囲の中身が delta 行ずれた
// (マイナスは上へ。押し出された行は消え、反対側に空いた行ができる)。表示側はこれで、
// 押し出される行を範囲の外へ流し、空いた所に書かれる行を範囲の外から滑り込ませる
struct ScrollEvent {
    int top = 0, bottom = 0;
    int delta = 0;
    // スクロールした時点の、次に振る GlyphId。ID は増える一方なので、これより小さい ID の文字は
    // スクロールの前に書かれていて、(範囲の中にいれば)このスクロールで動いたことが分かる
    GlyphId nextId = 0;
};

struct TerminalCell {
    char32_t ch = U' ';
    Color fg = kDefaultFg;
    Color bg = kDefaultBg;
    GlyphId id = 0;       // 0 = 空白(グリフなし)。全角の後続セルも 0
    uint8_t width = 1;    // 1=通常  2=全角の先頭  0=全角の後続(先頭の右隣)
    bool bold = false;    // 太字(SGR 1)。表し方は設定(BoldStyle)で決める
    bool italic = false;  // 斜体(SGR 3)
    uint8_t underline = kUnderlineNone;   // 下線の形(SGR 4 / 4:n / 21)
    bool underlineColored = false;        // 下線の色が指定されている(SGR 58)。無ければ文字の色
    Color underlineColor = kDefaultFg;
};

class TerminalScreen {
public:
    explicit TerminalScreen(int columns = kColumns, int rows = kRows)
        : cols_(std::max(1, columns)), rows_(std::max(1, rows)),
          cells_(cols_ * rows_), wrapped_(rows_, 0),
          otherCells_(cols_ * rows_), otherWrapped_(rows_, 0),
          scrollBottom_(rows_ - 1) { ResizeTabStops(); }

    int Columns() const { return cols_; }
    int Rows() const { return rows_; }

    // 画面の大きさを変える(ウィンドウのリサイズ)。折り返しの組み直しはしない。
    // 行が減るときは、カーソルの行が画面に残るように上の行を捨てる(xterm と同じ)。
    // 代替画面に居るときも、両方の画面を同じ大きさにそろえる
    void Resize(int columns, int rows) {
        // 2 桁より狭くしない(1 桁では全角が入らず、全角を書くと後ろ半分が行の外へはみ出す。
        // 窓では最小 20 桁だが、記録の再生では記録に書かれた大きさになる)
        columns = std::max(2, columns);
        rows = std::max(1, rows);
        if(columns == cols_ && rows == rows_) return;

        viewOffset_ = 0;   // 大きさが変わったら、いまの画面を見せる
        int shift = std::max(0, cursorY_ - (rows - 1));   // 上へ捨てる行数(表示中の画面)
        // 裏の画面: 代替画面に居るなら裏は主画面なので、保存したカーソル(戻り先)が残るように捨てる。
        // 主画面に居るなら裏は代替画面(使うときに消す)なので捨てない
        int otherShift = altActive_ ? std::max(0, saved_.y - (rows - 1)) : 0;
        // 主画面の上から捨てる行は、スクロールバッファへ送る
        if(altActive_) {
            for(int y = 0; y < otherShift; ++y) PushHistory(otherCells_, otherWrapped_, y);
        } else {
            for(int y = 0; y < shift; ++y) PushHistory(cells_, wrapped_, y);
        }
        ResizeBuffer(cells_, wrapped_, columns, rows, shift);
        ResizeBuffer(otherCells_, otherWrapped_, columns, rows, otherShift);

        cols_ = columns;
        rows_ = rows;
        cursorY_ = std::clamp(cursorY_ - shift, 0, rows_ - 1);
        cursorX_ = std::clamp(cursorX_, 0, cols_ - 1);
        saved_.x = std::clamp(saved_.x, 0, cols_ - 1);
        saved_.y = std::clamp(saved_.y - (altActive_ ? otherShift : shift), 0, rows_ - 1);
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
        wrapPending_ = false;
        ResizeTabStops();
    }

    // DECSC / DECRC (ESC 7 / ESC 8, CSI s / CSI u): カーソル位置と色を保存・復元する
    void SaveCursor() {
        saved_.g0Graphics = g0Graphics_;   // DECSC は文字集合も保存する
        saved_.g1Graphics = g1Graphics_;
        saved_.shiftOut = shiftOut_;
        saved_.x = cursorX_;
        saved_.y = cursorY_;
        saved_.fg = fg_;
        saved_.bg = bg_;
        saved_.reverse = reverse_;
        saved_.bold = bold_;
        saved_.italic = italic_;
        saved_.underline = underline_;
        saved_.underlineColored = underlineColored_;
        saved_.underlineColor = underlineColor_;
        saved_.wrapPending = wrapPending_;
    }

    void RestoreCursor() {
        g0Graphics_ = saved_.g0Graphics;
        g1Graphics_ = saved_.g1Graphics;
        shiftOut_ = saved_.shiftOut;
        cursorX_ = std::clamp(saved_.x, 0, cols_ - 1);
        cursorY_ = std::clamp(saved_.y, 0, rows_ - 1);
        fg_ = saved_.fg;
        bg_ = saved_.bg;
        reverse_ = saved_.reverse;
        bold_ = saved_.bold;
        italic_ = saved_.italic;
        underline_ = saved_.underline;
        underlineColored_ = saved_.underlineColored;
        underlineColor_ = saved_.underlineColor;
        wrapPending_ = saved_.wrapPending;
    }

    // 代替画面(CSI ? 47 / 1047 / 1049 h/l)。
    //   47:   画面を切り替えるだけ
    //   1047: 切り替える。主画面へ戻る前に代替画面を消す
    //   1049: カーソルを保存して代替画面へ切り替え、消す。戻るときはカーソルを復元する
    // 代替画面のセルは新しい GlyphId を持つので、切り替えると主画面の文字は消え、代替画面の文字が出現する
    void SetAlternateScreen(int mode, bool on) {
        if(on == altActive_) return;
        viewOffset_ = 0;   // 画面が入れ替わるので、さかのぼって見ていてもいまの画面へ戻す
        if(on) {
            if(mode == 1049) SaveCursor();
            SwapBuffers();
            if(mode == 1049) ClearAll();
        } else {
            if(mode == 1047 || mode == 1049) ClearAll();
            SwapBuffers();
            if(mode == 1049) RestoreCursor();
        }
        wrapPending_ = false;
    }

    bool AlternateScreen() const { return altActive_; }

    // 次に振る GlyphId。これより小さいIDは、すでに書かれたことのある文字
    // (Visual層は、これで「新しく書かれた文字」と「前からあって再び見えた文字」を見分ける)
    GlyphId NextId() const { return nextId_; }

    void Put(char32_t ch) {
        if(ch == U'\r') {
            cursorX_ = 0;
            wrapPending_ = false;
            return;
        }
        if(ch == U'\n') {
            LineFeed();   // LFは1行下げるだけ。列は変えない(CRは別に来る)
            wrapPending_ = false;
            return;
        }
        if(ch == U'\b') {
            if(cursorX_ > 0) --cursorX_;
            wrapPending_ = false;
            return;
        }
        if(ch == 0x07) {   // BEL: ベルを鳴らす(表示側が画面を光らせる)
            Bell();
            return;
        }
        if(ch == U'\t') {   // HT: 次のタブ位置へ(無ければ右端)。折り返さない
            TabForward(1);
            return;
        }
        if(ch == 0x0e || ch == 0x0f) {   // SO / SI: G1 / G0 の文字集合に切り替える
            shiftOut_ = ch == 0x0e;
            return;
        }
        if(ch < 0x20 || (ch >= 0x7f && ch < 0xa0)) return;
        // DEC の罫線の文字集合(ESC ( 0 など)を選んでいれば、 から ~ を罫線・記号に読み替える
        if((shiftOut_ ? g1Graphics_ : g0Graphics_) && ch >= 0x5f && ch <= 0x7e) ch = DecGraphics(ch);

        int width = CharWidth(ch, widthRule_);
        if(width == 0) return;   // 結合文字などは未対応(読み捨て)。ConPTY の規則では幅 0 の文字は無い
        lastChar_ = ch;          // REP(CSI b)でくり返す文字

        if(!autoWrap_) {   // 自動折り返しを切っている(CSI ? 7 l): 右端で止まり、右端の文字を書き換え続ける
            wrapPending_ = false;
            if(width > cols_) return;
            if(cursorX_ + width > cols_) cursorX_ = cols_ - width;
            WriteCell(cursorX_, cursorY_, ch, width);
            cursorX_ = std::min(cols_ - 1, cursorX_ + width);
            return;
        }

        if(wrapPending_) {
            wrapped_[cursorY_] = 1;   // この行は次の行へ折り返して続く(コピー時に1行へ戻す)
            NewLine();
            wrapPending_ = false;
        }

        // 全角が最右列にかかるときは、最右列を空白にして次の行へ送る
        if(width == 2 && cursorX_ == cols_ - 1) {
            BreakWide(cursorX_, cursorY_);
            Cell(cursorX_, cursorY_) = BlankCell();
            wrapped_[cursorY_] = 1;
            NewLine();
        }

        WriteCell(cursorX_, cursorY_, ch, width);
        if(cursorX_ + width >= cols_) {
            cursorX_ = cols_ - 1;
            wrapPending_ = true;
        } else {
            cursorX_ += width;
        }
    }

    void CursorUp(int n) {
        cursorY_ = std::max(0, cursorY_ - n);
        wrapPending_ = false;
    }

    void CursorDown(int n) {
        cursorY_ = std::min(rows_ - 1, cursorY_ + n);
        wrapPending_ = false;
    }

    void CursorRight(int n) {
        cursorX_ = std::min(cols_ - 1, cursorX_ + n);
        wrapPending_ = false;
    }

    void CursorLeft(int n) {
        cursorX_ = std::max(0, cursorX_ - n);
        wrapPending_ = false;
    }

    void SetCursor(int row, int col) {
        if(originMode_) cursorY_ = std::clamp(scrollTop_ + row - 1, scrollTop_, scrollBottom_);
        else cursorY_ = std::clamp(row - 1, 0, rows_ - 1);
        cursorX_ = std::clamp(col - 1, 0, cols_ - 1);
        wrapPending_ = false;
    }

    void EraseDisplay(int mode) {
        wrapPending_ = false;

        if(mode == 0) {
            EraseLine(0);
            for(int y = cursorY_ + 1; y < rows_; ++y) ClearLine(y);
        } else if(mode == 1) {
            for(int y = 0; y < cursorY_; ++y) ClearLine(y);
            EraseLine(1);
        } else if(mode == 2) {
            for(int y = 0; y < rows_; ++y) ClearLine(y);
            cursorX_ = 0;
            cursorY_ = 0;
        } else if(mode == 3) {   // スクロールバッファだけを消す(xterm と同じ。画面はそのまま)
            ClearHistory();
        }
    }

    // 端末を初期状態に戻す(RIS、ESC c。設定画面の「端末のリセット」)。
    // 画面・スクロールバッファ・色・モードを消す。大きさと、振った GlyphId の通し番号は残す
    // 文字集合の指定(ESC ( X が G0、ESC ) X が G1)。'0' なら DEC の罫線、ほか(B = ASCII など)はふつうの文字
    // 文字の幅の数え方(unicode.h の WidthRule)。出力を渡してくる疑似端末に合わせる。リセットでは変えない
    void SetWidthRule(WidthRule rule) { widthRule_ = rule; }
    WidthRule GetWidthRule() const { return widthRule_; }

    void DesignateCharset(int slot, char32_t set) {
        if(slot == 0) g0Graphics_ = set == U'0';
        else if(slot == 1) g1Graphics_ = set == U'0';
    }

    void Reset() {
        viewOffset_ = 0;
        g0Graphics_ = g1Graphics_ = shiftOut_ = false;
        if(altActive_) SwapBuffers();
        ClearAll();
        std::fill(otherCells_.begin(), otherCells_.end(), TerminalCell{});
        std::fill(otherWrapped_.begin(), otherWrapped_.end(), 0);
        DropHistory(0);
        saved_ = SavedCursor{};
        cursorX_ = cursorY_ = 0;
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
        wrapPending_ = false;
        cursorVisible_ = true;
        bracketedPaste_ = false;
        syncOutput_ = false;
        screenReverseSeen_ = false;
        mouseTracking_ = 0;
        mouseSgr_ = false;
        alternateScroll_ = true;
        appCursorKeys_ = false;
        autoWrap_ = true;
        originMode_ = false;
        tabStops_.clear();
        ResizeTabStops();
        ResetColors();
    }

    // ソフトリセット(DECSTR、CSI ! p): 画面の中身とスクロールバッファは残し、モード・色・余白・保存したカーソルを戻す
    void SoftReset() {
        cursorVisible_ = true;
        originMode_ = false;
        autoWrap_ = true;
        appCursorKeys_ = false;
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
        g0Graphics_ = g1Graphics_ = shiftOut_ = false;
        wrapPending_ = false;
        ResetColors();
        saved_ = SavedCursor{};
    }

    // ---- タブ(HT、HTS = ESC H、TBC = CSI g、CHT = CSI I、CBT = CSI Z)。既定は 8 桁ごと ----
    void TabForward(int n) {
        wrapPending_ = false;
        for(int i = 0; i < std::max(1, n) && cursorX_ < cols_ - 1; ++i) {
            do ++cursorX_; while(cursorX_ < cols_ - 1 && !tabStops_[cursorX_]);
        }
    }
    void TabBackward(int n) {
        wrapPending_ = false;
        for(int i = 0; i < std::max(1, n) && cursorX_ > 0; ++i) {
            do --cursorX_; while(cursorX_ > 0 && !tabStops_[cursorX_]);
        }
    }
    void SetTabStop() { if(cursorX_ < (int)tabStops_.size()) tabStops_[cursorX_] = 1; }
    // mode 0: カーソルの桁のタブ位置を消す。3: 全部消す
    void ClearTabStop(int mode) {
        if(mode == 0 && cursorX_ < (int)tabStops_.size()) tabStops_[cursorX_] = 0;
        else if(mode == 3) std::fill(tabStops_.begin(), tabStops_.end(), 0);
    }

    // REP(CSI n b): 直前に書いた文字を n 回くり返す
    void RepeatLast(int n) {
        if(lastChar_ == 0) return;
        char32_t ch = lastChar_;
        bool g0 = g0Graphics_, g1 = g1Graphics_;
        g0Graphics_ = g1Graphics_ = false;   // 罫線に読み替えた後の文字なので、もう一度は読み替えない
        for(int i = 0; i < std::min(n, cols_ * rows_); ++i) Put(ch);
        g0Graphics_ = g0;
        g1Graphics_ = g1;
    }

    // DECAWM(CSI ? 7 h/l): 右端で次の行へ折り返すか
    void SetAutoWrap(bool on) { autoWrap_ = on; if(!on) wrapPending_ = false; }
    bool AutoWrap() const { return autoWrap_; }
    // DECOM(CSI ? 6 h/l): カーソルの位置を、スクロールの範囲の上端から数える。入り切りでカーソルは原点へ
    void SetOriginMode(bool on) {
        originMode_ = on;
        cursorX_ = 0;
        cursorY_ = on ? scrollTop_ : 0;
        wrapPending_ = false;
    }
    bool OriginMode() const { return originMode_; }
    // カーソルの位置の報告(CSI 6 n)で答える行(1 から。原点モードではスクロールの範囲の上端から)
    int ReportedRow() const { return (originMode_ ? cursorY_ - scrollTop_ : cursorY_) + 1; }

    // DECALN(ESC # 8): 画面を E で埋める(余白を戻し、カーソルは左上へ)
    void FillAlignment() {
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
        originMode_ = false;
        for(int y = 0; y < rows_; ++y) {
            for(int x = 0; x < cols_; ++x) WriteCell(x, y, U'E', 1);
            wrapped_[y] = 0;
        }
        cursorX_ = cursorY_ = 0;
        wrapPending_ = false;
    }

    void EraseLine(int mode) {
        wrapPending_ = false;

        if(mode == 0) {
            ClearCells(cursorY_, cursorX_, cols_ - 1);
        } else if(mode == 1) {
            ClearCells(cursorY_, 0, cursorX_);
        } else if(mode == 2) {
            ClearLine(cursorY_);
        }
    }

    void EraseCharacters(int count) {
        count = std::clamp(count, 1, cols_ - cursorX_);
        ClearCells(cursorY_, cursorX_, cursorX_ + count - 1);
        wrapPending_ = false;
    }

    void SetScrollRegion(int top, int bottom) {
        int newTop = std::clamp(top - 1, 0, rows_ - 1);
        int newBottom = std::clamp(bottom - 1, 0, rows_ - 1);
        if(newTop >= newBottom) return;

        scrollTop_ = newTop;
        scrollBottom_ = newBottom;
        cursorX_ = 0;
        cursorY_ = originMode_ ? scrollTop_ : 0;
    }

    void InsertLines(int count) {
        if(cursorY_ < scrollTop_ || cursorY_ > scrollBottom_) return;
        count = std::clamp(count, 1, scrollBottom_ - cursorY_ + 1);
        RecordScroll(cursorY_, scrollBottom_, count);

        for(int y = scrollBottom_; y >= cursorY_ + count; --y)
            CopyLine(y - count, y);

        for(int y = cursorY_; y < cursorY_ + count; ++y)
            ClearLine(y);
    }

    void DeleteLines(int count) {
        if(cursorY_ < scrollTop_ || cursorY_ > scrollBottom_) return;
        count = std::clamp(count, 1, scrollBottom_ - cursorY_ + 1);
        RecordScroll(cursorY_, scrollBottom_, -count);

        for(int y = cursorY_; y <= scrollBottom_ - count; ++y)
            CopyLine(y + count, y);

        for(int y = scrollBottom_ - count + 1; y <= scrollBottom_; ++y)
            ClearLine(y);
    }

    void InsertChars(int count) {
        count = std::clamp(count, 1, cols_ - cursorX_);
        BreakWide(cursorX_, cursorY_);   // 全角の途中に挿入するなら、その全角は壊す
        for(int x = cols_ - 1; x >= cursorX_ + count; --x)
            Cell(x, cursorY_) = Cell(x - count, cursorY_);
        FillBlank(cursorY_, cursorX_, cursorX_ + count - 1);
        // 右端からはみ出して後続セルを失った全角の先頭を消す
        if(Cell(cols_ - 1, cursorY_).width == 2) Cell(cols_ - 1, cursorY_) = BlankCell();
        wrapPending_ = false;
    }

    void DeleteChars(int count) {
        count = std::clamp(count, 1, cols_ - cursorX_);
        if(Cell(cursorX_, cursorY_).width == 0) BreakWide(cursorX_, cursorY_);
        // 消す範囲の右端が全角の先頭なら、後続セルが孤立するので消す
        int next = cursorX_ + count;
        if(next < cols_ && Cell(next, cursorY_).width == 0) Cell(next, cursorY_) = BlankCell();
        for(int x = cursorX_; x < cols_ - count; ++x)
            Cell(x, cursorY_) = Cell(x + count, cursorY_);
        FillBlank(cursorY_, cols_ - count, cols_ - 1);
        wrapPending_ = false;
    }

    void ScrollUp(int count) { ScrollRegionUp(count); }

    void ScrollDown(int count) {
        count = std::clamp(count, 1, scrollBottom_ - scrollTop_ + 1);
        RecordScroll(scrollTop_, scrollBottom_, count);
        for(int y = scrollBottom_; y >= scrollTop_ + count; --y)
            CopyLine(y - count, y);
        for(int y = scrollTop_; y < scrollTop_ + count; ++y)
            ClearLine(y);
    }

    void ReverseIndex() {
        wrapPending_ = false;
        if(cursorY_ == scrollTop_) ScrollDown(1);
        else if(cursorY_ > 0) --cursorY_;
    }

    void SetColumn(int col) {
        cursorX_ = std::clamp(col - 1, 0, cols_ - 1);
        wrapPending_ = false;
    }

    void SetRow(int row) {
        if(originMode_) cursorY_ = std::clamp(scrollTop_ + row - 1, scrollTop_, scrollBottom_);
        else cursorY_ = std::clamp(row - 1, 0, rows_ - 1);
        wrapPending_ = false;
    }

    // SGR。sub[i] が 1 の値は、コロンで区切った前の値の下位の値(4:3 の 3、38:2::r:g:b の 2 以降)。
    // コロンの形は1つの組で完結し、セミコロンの形(38;5;n)は後ろの値を読んで進む
    void SetGraphics(const std::vector<int>& params, const std::vector<uint8_t>& sub = {}) {
        if(params.empty()) {
            ResetColors();
            return;
        }
        const size_t n = params.size();
        auto isSub = [&](size_t k) { return k < sub.size() && sub[k] != 0; };
        for(size_t i = 0; i < n; ) {
            size_t end = i + 1;   // この組の終わり(コロンで続く値を含める)
            while(end < n && isSub(end)) ++end;
            const bool colon = end > i + 1;
            int p = params[i];
            if(p == 0) ResetColors();
            else if(p == 1) bold_ = true;
            else if(p == 3) italic_ = true;
            else if(p == 4) underline_ = colon ? (uint8_t)std::clamp(params[i + 1], 0, (int)kUnderlineDashed)
                                               : (uint8_t)kUnderlineSingle;
            else if(p == 21) underline_ = kUnderlineDouble;
            else if(p == 22) bold_ = false;
            else if(p == 23) italic_ = false;
            else if(p == 24) underline_ = kUnderlineNone;
            else if(p == 7) reverse_ = true;
            else if(p == 27) reverse_ = false;
            else if(p >= 30 && p <= 37) fg_ = BasicColor(p - 30, false);
            else if(p == 39) fg_ = kDefaultFg;
            else if(p >= 40 && p <= 47) bg_ = BasicColor(p - 40, false);
            else if(p == 49) bg_ = kDefaultBg;
            else if(p == 59) underlineColored_ = false;
            else if(p >= 90 && p <= 97) fg_ = BasicColor(p - 90, true);
            else if(p >= 100 && p <= 107) bg_ = BasicColor(p - 100, true);
            else if(p == 38 || p == 48 || p == 58) {
                Color color = 0;
                bool ok = false;
                if(colon) {
                    // 38:5:n、38:2:色空間:r:g:b(色空間は空のことが多い)、38:2:r:g:b
                    size_t count = end - i;
                    if(params[i + 1] == 5 && count >= 3) { color = Color256(params[i + 2]); ok = true; }
                    else if(params[i + 1] == 2 && count >= 6) {
                        color = Rgb(params[i + 3] & 255, params[i + 4] & 255, params[i + 5] & 255);
                        ok = true;
                    } else if(params[i + 1] == 2 && count == 5) {
                        color = Rgb(params[i + 2] & 255, params[i + 3] & 255, params[i + 4] & 255);
                        ok = true;
                    }
                } else if(i + 2 < n && params[i + 1] == 5) {
                    color = Color256(params[i + 2]);
                    ok = true;
                    end = i + 3;
                } else if(i + 4 < n && params[i + 1] == 2) {
                    color = Rgb(params[i + 2] & 255, params[i + 3] & 255, params[i + 4] & 255);
                    ok = true;
                    end = i + 5;
                }
                if(ok) {
                    if(p == 38) fg_ = color;
                    else if(p == 48) bg_ = color;
                    else { underlineColor_ = color; underlineColored_ = true; }
                }
            }
            i = end;
        }
    }

    // 太字を明るい色で表すとき: 基本の8色(SGR 30〜37)なら、明るい8色(90〜97)にする。ほかの色はそのまま
    static Color BrightOf(Color c) {
        for(int k = 0; k < 8; ++k)
            if(c == BasicColor(k, false)) return BasicColor(k, true);
        return c;
    }

    // 見えているセル。スクロールバッファをさかのぼって見ているときは、上の viewOffset_ 行が
    // スクロールバッファの行になり、画面の行はその分だけ下にずれる(下へはみ出す行は見えない)。
    // 表示側(Visual層・描画・範囲選択)はこれだけを見るので、さかのぼって見ているかを気にしなくてよい
    const TerminalCell& CellAt(int x, int y) const {
        int r = y - viewOffset_;
        if(r >= 0) return cells_[r * cols_ + x];
        static const TerminalCell blank{};
        const HistoryLine& line = history_[history_.size() + r];
        if(x >= (int)line.cells.size()) return blank;
        // 今より広かったときの行: 右端で切れる全角は見せない
        if(x == cols_ - 1 && line.cells[x].width == 2) return blank;
        return line.cells[x];
    }
    // カーソルの位置(画面の中の位置。さかのぼって見ているかにかかわらない)
    int CursorX() const { return cursorX_; }
    int CursorY() const { return cursorY_; }
    // カーソルが動いた回数(VtParser が数える)。途中で動いて同じ位置へ戻っても増える
    uint64_t CursorMoves() const { return cursorMoves_; }
    void NoteCursorMoved() { ++cursorMoves_; }
    // 行が自動折り返しで次の行へ続いているか(見えている行で数える)
    bool RowWrapped(int y) const {
        int r = y - viewOffset_;
        if(r >= 0) return wrapped_[r] != 0;
        return history_[history_.size() + r].wrapped != 0;
    }

    // スクロールバッファ: 主画面の(全体の)スクロールで上から押し出された行。代替画面には無い
    int HistorySize() const { return (int)history_.size(); }
    // スクロールバッファと画面を通した行(0 = いちばん古いスクロールバッファの行。HistorySize() からが画面の行)のセル。
    // ミニマップのように、見えていない行も読むとき用
    const TerminalCell& LineCell(int line, int x) const { return CellAt(x, line - HistorySize() + viewOffset_); }
    // さかのぼって見ている行数(0 = いまの画面を見ている)
    int ViewOffset() const { return viewOffset_; }
    // いちばん上に見えている行の通し番号。スクロールバッファの上限で古い行を捨てても、同じ行の番号は変わらない。
    // 見えている中身が(スクロールや、さかのぼりで)何行ずれたかは、この差で分かる
    long long TopLine() const { return historyDropped_ + (long long)history_.size() - viewOffset_; }
    // さかのぼって見る位置を lines 行動かす(正 = 過去へ)。動いたら、表示側が行を滑らせるよう
    // 画面全体のスクロールとして記録する(過去へ動くと、中身は下へずれる)。動いた行数を返す
    int ScrollView(int lines) {
        if(altActive_) return 0;
        int next = std::clamp(viewOffset_ + lines, 0, (int)history_.size());
        int moved = next - viewOffset_;
        if(moved == 0) return 0;
        viewOffset_ = next;
        PushScrollEvent({0, rows_ - 1, moved});
        return moved;
    }
    void ScrollViewToBottom() { ScrollView(-viewOffset_); }
    void ClearHistory() {
        ScrollViewToBottom();
        DropHistory(0);
    }
    void SetHistoryLimit(int lines) {
        historyLimit_ = std::max(0, lines);
        DropHistory(historyLimit_);
        viewOffset_ = std::min(viewOffset_, (int)history_.size());
    }

    // マウスの報告(CSI ? 9 / 1000 / 1002 / 1003 h)。0 = 報告しない
    int MouseTracking() const { return mouseTracking_; }
    void SetMouseTracking(int mode, bool on) {
        if(on) mouseTracking_ = mode;
        else if(mouseTracking_ == mode) mouseTracking_ = 0;
    }
    // マウスの報告を SGR 形式(CSI < b;x;y M)で送る(CSI ? 1006 h)
    bool MouseSgr() const { return mouseSgr_; }
    void SetMouseSgr(bool on) { mouseSgr_ = on; }
    // 代替画面でホイールを上下の矢印キーとして送る(CSI ? 1007 h/l。mintty と同じく既定で有効)
    bool AlternateScroll() const { return alternateScroll_; }
    void SetAlternateScroll(bool on) { alternateScroll_ = on; }
    // カーソルキーをアプリケーションモード(ESC O A)で送る(DECCKM、CSI ? 1 h)
    bool AppCursorKeys() const { return appCursorKeys_; }
    void SetAppCursorKeys(bool on) { appCursorKeys_ = on; }
    // bash等が要求したブラケットペースト(CSI ? 2004 h)
    bool BracketedPaste() const { return bracketedPaste_; }
    void SetBracketedPaste(bool on) { bracketedPaste_ = on; }
    // 同期出力(Synchronized Output、CSI ? 2026 h / l)。アプリが1画面分の書き換えを h と l で囲む。
    // 囲まれている間は、表示側が画面を見に行かない(書きかけの画面を差分に取らない・描かない)。
    // SyncBegins は h を受けた回数(続けて h が来たとき、新しい画面の始まりとして待ち時間を数え直すため)
    bool SyncOutput() const { return syncOutput_; }
    uint64_t SyncBegins() const { return syncBegins_; }
    void SetSyncOutput(bool on) {
        if(on) ++syncBegins_;
        syncOutput_ = on;
    }
    bool CursorVisible() const { return cursorVisible_; }       // DECTCEM (CSI ? 25 h/l)

    // スクロールの記録。from 番目(0 から数えた通し番号)以降の記録を out に足す。
    // 古い記録は捨てるので、表示側は毎回の更新で読み終えること
    uint64_t ScrollCount() const { return scrollBase_ + scrolls_.size(); }
    void ScrollsSince(uint64_t from, std::vector<ScrollEvent>& out) const {
        if(from < scrollBase_) from = scrollBase_;
        for(uint64_t i = from - scrollBase_; i < scrolls_.size(); ++i) out.push_back(scrolls_[i]);
    }

    // ベルが鳴った回数(BEL と、画面を一瞬光らせる要求)。表示側はこの数の増え方で画面を光らせる
    uint32_t Bells() const { return bells_; }
    void Bell() { ++bells_; }

    // 画面全体の反転表示(DECSCNM、CSI ? 5 h/l)。端末で emacs の visible-bell などが
    // 「反転して、すぐ戻す」ことで画面を光らせるのに使う。反転表示そのものは描かず、ベルとして扱う。
    // ConPTY は反転する側(h)を飲み込み、戻す側(l)だけを流してくるので、h を見ずに届いた l もベルにする
    // (h と l の両方が届く場合は、h でだけ鳴らす)
    void SetScreenReverse(bool on) {
        if(on) {
            Bell();
            screenReverseSeen_ = true;
        } else {
            if(!screenReverseSeen_) Bell();
            screenReverseSeen_ = false;
        }
    }
    void SetCursorVisible(bool visible) { cursorVisible_ = visible; }

private:
    TerminalCell& Cell(int x, int y) { return cells_[y * cols_ + x]; }

    // タブ位置を桁数に合わせる(増えた桁は 8 桁ごと)
    void ResizeTabStops() {
        size_t old = tabStops_.size();
        tabStops_.resize((size_t)cols_, 0);
        for(size_t x = old; x < tabStops_.size(); ++x) tabStops_[x] = (x % 8 == 0 && x > 0) ? 1 : 0;
    }

    // 行頭へ戻って1行下げる(自動折り返し用)
    void NewLine() {
        cursorX_ = 0;
        LineFeed();
    }

    // 列は変えずに1行下げる。スクロール領域の最下行ならスクロールする
    void LineFeed() {
        if(cursorY_ == scrollBottom_) {
            ScrollRegionUp(1);
            return;
        }

        if(cursorY_ < rows_ - 1) ++cursorY_;
    }

    void ScrollRegionUp(int count) {
        count = std::clamp(count, 1, scrollBottom_ - scrollTop_ + 1);
        // 主画面の全体のスクロールなら、押し出される行をスクロールバッファへ送る
        // (emacs のように範囲を区切ったスクロールでは送らない。モードラインなどが混ざるため)
        if(!altActive_ && scrollTop_ == 0 && scrollBottom_ == rows_ - 1 && historyLimit_ > 0) {
            bool anchored = viewOffset_ > 0;
            for(int y = 0; y < count; ++y) PushHistory(cells_, wrapped_, y);
            // さかのぼって見ているなら、見ている位置は同じ行に留まる(viewOffset_ が増えた)ので、
            // 見えている中身は動かない。スクロールとして記録しない
            if(anchored) {
                for(int y = 0; y <= scrollBottom_ - count; ++y) CopyLine(y + count, y);
                for(int y = scrollBottom_ - count + 1; y <= scrollBottom_; ++y) ClearLine(y);
                return;
            }
        }
        RecordScroll(scrollTop_, scrollBottom_, -count);

        for(int y = scrollTop_; y <= scrollBottom_ - count; ++y)
            CopyLine(y + count, y);

        for(int y = scrollBottom_ - count + 1; y <= scrollBottom_; ++y)
            ClearLine(y);
    }

    // スクロールを記録する(まとめるのは表示側で行う。表示側が読んだ後の記録を書き換えないため)。
    // 古い記録は捨てる。1回の更新でそれより多くスクロールしても、表示側は範囲の高さで頭打ちにするので困らない
    // さかのぼって見ているときは、画面の行は viewOffset_ 行下に見えているので、見えている行に直して記録する
    // (下へはみ出す部分は見えないので切る)
    void RecordScroll(int top, int bottom, int delta) {
        top += viewOffset_;
        bottom += viewOffset_;
        if(top >= rows_) return;
        bottom = std::min(bottom, rows_ - 1);
        PushScrollEvent({top, bottom, delta});
    }

    void PushScrollEvent(ScrollEvent e) {
        e.nextId = nextId_;
        scrolls_.push_back(e);
        if(scrolls_.size() > 4096) {
            scrolls_.erase(scrolls_.begin(), scrolls_.begin() + 2048);
            scrollBase_ += 2048;
        }
    }

    // 格子 cells の行 row をスクロールバッファの末尾へ足す。古い行は上限を超えたら捨てる。
    // さかのぼって見ているなら、同じ行を見続けるよう、見ている位置も1行過去へずらす
    void PushHistory(const std::vector<TerminalCell>& cells, const std::vector<uint8_t>& wrapped, int row) {
        if(historyLimit_ <= 0) return;
        int width = (int)cells.size() / std::max<int>(1, (int)wrapped.size());
        HistoryLine line;
        line.cells.assign(cells.begin() + row * width, cells.begin() + (row + 1) * width);
        line.wrapped = wrapped[row];
        history_.push_back(std::move(line));
        if(viewOffset_ > 0) ++viewOffset_;
        DropHistory(historyLimit_);
        viewOffset_ = std::min(viewOffset_, (int)history_.size());
    }

    // スクロールバッファの古い行を、keep 行になるまで捨てる(捨てた数を数える。TopLine)
    void DropHistory(int keep) {
        while((int)history_.size() > keep) {
            history_.pop_front();
            ++historyDropped_;
        }
    }

    void CopyLine(int source, int destination) {
        for(int x = 0; x < cols_; ++x)
            Cell(x, destination) = Cell(x, source);
        wrapped_[destination] = wrapped_[source];
    }

    // 同じ文字・同じ色の再描画では ID を維持し、再発光させない
    // width=2 のときは (x,y) に先頭、(x+1,y) に後続を置く
    void WriteCell(int x, int y, char32_t ch, int width) {
        Color fg = reverse_ ? bg_ : fg_;
        Color bg = reverse_ ? fg_ : bg_;
        TerminalCell& cell = Cell(x, y);

        // ConPTYは、変更範囲を全角の右半分(後続セル)から描き始め、空白を1つ書くことがある
        // (bashの履歴を呼び出して「あ」の位置が同じ行を書き換えるとき)。
        // 全角を消す意図ではないので、後続セルへの空白は何もしない。
        // 全角を消すときは、先頭セルから空白が書かれるので、そちらは従来どおり消える。
        if(ch == U' ' && width == 1 && cell.width == 0) return;

        if(cell.ch == ch && cell.fg == fg && cell.bg == bg && cell.bold == bold_ && cell.italic == italic_ &&
           cell.underline == underline_ && cell.underlineColored == underlineColored_ &&
           cell.underlineColor == underlineColor_ && cell.width == width &&
           (cell.id != 0 || ch == U' ')) {
            if(width != 2) return;
            const TerminalCell& tail = Cell(x + 1, y);
            if(tail.width == 0 && tail.bg == bg) return;
        }

        // 既存の全角の一部を上書きするなら、残りの半分も空白にする
        BreakWide(x, y);
        if(width == 2) BreakWide(x + 1, y);

        cell.ch = ch;
        cell.fg = fg;
        cell.bg = bg;
        cell.bold = bold_;
        cell.italic = italic_;
        SetUnderline(cell);
        cell.width = (uint8_t)width;
        cell.id = (ch == U' ') ? 0 : nextId_++;

        if(width == 2) {
            TerminalCell& tail = Cell(x + 1, y);
            tail.ch = U' ';
            tail.fg = fg;
            tail.bg = bg;
            SetUnderline(tail);
            tail.width = 0;
            tail.id = 0;
        }
    }

    // (x,y) が全角の一部なら、その全角(先頭と後続)を空白にする
    void BreakWide(int x, int y) {
        const TerminalCell& cell = Cell(x, y);
        TerminalCell blank = BlankCell();
        if(cell.width == 0 && x > 0) {
            Cell(x - 1, y) = blank;
            Cell(x, y) = blank;
        } else if(cell.width == 2 && x + 1 < cols_) {
            Cell(x, y) = blank;
            Cell(x + 1, y) = blank;
        }
    }

    TerminalCell BlankCell() const {
        TerminalCell blank;
        blank.ch = U' ';
        blank.width = 1;
        blank.fg = reverse_ ? bg_ : fg_;
        blank.bg = reverse_ ? fg_ : bg_;
        blank.id = 0;
        return blank;
    }

    static Color Color256(int n) {
        n = std::clamp(n, 0, 255);
        if(n < 8) return BasicColor(n, false);
        if(n < 16) return BasicColor(n - 8, true);
        if(n < 232) {
            n -= 16;
            auto level = [](int v) { return v == 0 ? 0 : 55 + v * 40; };
            return Rgb(level(n / 36), level((n / 6) % 6), level(n % 6));
        }
        int g = 8 + (n - 232) * 10;
        return Rgb(g, g, g);
    }

    // 範囲を空白にする。範囲の端が全角を切るときは、その全角も一緒に消す
    void ClearCells(int row, int first, int last) {
        first = std::clamp(first, 0, cols_ - 1);
        last = std::clamp(last, 0, cols_ - 1);
        if(first > last) return;

        wrapped_[row] = 0;
        if(Cell(first, row).width == 0 && first > 0) --first;
        if(Cell(last, row).width == 2 && last + 1 < cols_) ++last;
        FillBlank(row, first, last);
    }

    // 全角の整合を見ずに、範囲を空白で埋める
    void FillBlank(int row, int first, int last) {
        first = std::clamp(first, 0, cols_ - 1);
        last = std::clamp(last, 0, cols_ - 1);
        TerminalCell blank = BlankCell();
        for(int x = first; x <= last; ++x) Cell(x, row) = blank;
    }

    void ClearLine(int row) {
        ClearCells(row, 0, cols_ - 1);
    }

    static Color BasicColor(int index, bool bright) {
        static const Color normal[] = {
            Rgb(0,0,0), Rgb(205,49,49), Rgb(13,188,121), Rgb(229,229,16),
            Rgb(36,114,200), Rgb(188,63,188), Rgb(17,168,205), Rgb(229,229,229)
        };
        static const Color high[] = {
            Rgb(102,102,102), Rgb(241,76,76), Rgb(35,209,139), Rgb(245,245,67),
            Rgb(59,142,234), Rgb(214,112,214), Rgb(41,184,219), Rgb(255,255,255)
        };
        return bright ? high[index] : normal[index];
    }

    void ResetColors() {
        fg_ = kDefaultFg;
        bg_ = kDefaultBg;
        reverse_ = false;
        bold_ = false;
        italic_ = false;
        underline_ = kUnderlineNone;
        underlineColored_ = false;
    }

    // いまの下線の指定をセルに写す(全角の後続セルにも。下線は空白のセルにも引く)
    void SetUnderline(TerminalCell& cell) const {
        cell.underline = underline_;
        cell.underlineColored = underlineColored_;
        cell.underlineColor = underlineColor_;
    }

    // 表示中ではない方の画面と入れ替える
    void SwapBuffers() {
        std::swap(cells_, otherCells_);
        std::swap(wrapped_, otherWrapped_);
        altActive_ = !altActive_;
    }

    // 画面全体を既定の色の空白にする(カーソルは動かさない)
    void ClearAll() {
        TerminalCell blank;
        std::fill(cells_.begin(), cells_.end(), blank);
        std::fill(wrapped_.begin(), wrapped_.end(), 0);
    }

    // 格子の大きさを変える。上から shift 行を捨て、はみ出す分は切り、足りない分は空白で埋める
    static void ResizeBuffer(std::vector<TerminalCell>& cells, std::vector<uint8_t>& wrapped,
                             int columns, int rows, int shift) {
        int oldRows = (int)wrapped.size();
        int oldCols = oldRows > 0 ? (int)cells.size() / oldRows : 0;
        std::vector<TerminalCell> next(columns * rows);
        std::vector<uint8_t> nextWrapped(rows, 0);
        for(int y = 0; y < rows; ++y) {
            int sy = y + shift;
            if(sy >= oldRows) break;
            int n = std::min(columns, oldCols);
            for(int x = 0; x < n; ++x) next[y * columns + x] = cells[sy * oldCols + x];
            // 右端で切れた全角の先頭は空白にする
            TerminalCell& last = next[y * columns + columns - 1];
            if(last.width == 2) last = TerminalCell{};
            // 列が変わると、折り返しのつながりは保てない
            nextWrapped[y] = (columns == oldCols) ? wrapped[sy] : 0;
        }
        cells.swap(next);
        wrapped.swap(nextWrapped);
    }

    struct SavedCursor {
        bool g0Graphics = false, g1Graphics = false, shiftOut = false;
        int x = 0, y = 0;
        Color fg = kDefaultFg;
        Color bg = kDefaultBg;
        bool reverse = false;
        bool bold = false;
        bool italic = false;
        uint8_t underline = kUnderlineNone;
        bool underlineColored = false;
        Color underlineColor = kDefaultFg;
        bool wrapPending = false;
    };

    struct HistoryLine {
        std::vector<TerminalCell> cells;   // 押し出されたときの桁数のまま
        uint8_t wrapped = 0;
    };

    int cols_;
    int rows_;
    std::deque<HistoryLine> history_;   // スクロールバッファ(古い順)
    int historyLimit_ = 10000;
    long long historyDropped_ = 0;      // スクロールバッファから捨てた行数の合計
    int viewOffset_ = 0;                // さかのぼって見ている行数
    int mouseTracking_ = 0;
    bool mouseSgr_ = false;
    bool alternateScroll_ = true;
    bool appCursorKeys_ = false;
    bool g0Graphics_ = false, g1Graphics_ = false;   // G0 / G1 が DEC の罫線の文字集合か(ESC ( 0 / ESC ) 0)
    bool shiftOut_ = false;                          // SO で G1 を使っている(SI で G0 に戻る)
    WidthRule widthRule_ = WidthRule::Unicode;

    // DEC の罫線の文字集合(VT100 の DEC Special Graphics)。0x5F〜0x7E を Unicode に
    static char32_t DecGraphics(char32_t ch) {
        static const char32_t table[32] = {
            U' ',    U'\u25C6', U'\u2592', U'\u2409', U'\u240C', U'\u240D', U'\u240A', U'\u00B0',   // _  a b c d e f
            U'\u00B1', U'\u2424', U'\u240B', U'\u2518', U'\u2510', U'\u250C', U'\u2514', U'\u253C', // g h i j k l m n
            U'\u23BA', U'\u23BB', U'\u2500', U'\u23BC', U'\u23BD', U'\u251C', U'\u2524', U'\u2534', // o p q r s t u v
            U'\u252C', U'\u2502', U'\u2264', U'\u2265', U'\u03C0', U'\u2260', U'\u00A3', U'\u00B7'  // w x y z { | } ~
        };
        return table[ch - 0x5f];
    }    std::vector<TerminalCell> cells_;          // 表示中の画面
    std::vector<uint8_t> wrapped_;
    std::vector<TerminalCell> otherCells_;     // 表示していない方の画面(主画面 or 代替画面)
    std::vector<uint8_t> otherWrapped_;
    bool altActive_ = false;
    SavedCursor saved_;
    int cursorX_ = 0;
    int cursorY_ = 0;
    uint64_t cursorMoves_ = 0;
    int scrollTop_ = 0;
    int scrollBottom_;
    bool wrapPending_ = false;
    bool autoWrap_ = true;              // DECAWM
    bool originMode_ = false;           // DECOM
    std::vector<uint8_t> tabStops_;     // 桁ごとのタブ位置(1 = タブ位置)
    char32_t lastChar_ = 0;             // 直前に書いた文字(REP)
    bool cursorVisible_ = true;
    bool bracketedPaste_ = false;
    bool syncOutput_ = false;
    uint64_t syncBegins_ = 0;
    uint32_t bells_ = 0;
    std::vector<ScrollEvent> scrolls_;  // スクロールの記録(古いものは捨てる)
    uint64_t scrollBase_ = 0;           // scrolls_[0] の通し番号
    bool screenReverseSeen_ = false;   // CSI ? 5 h が届いて、まだ l が届いていない
    Color fg_ = kDefaultFg;
    Color bg_ = kDefaultBg;
    bool reverse_ = false;
    bool bold_ = false;
    bool italic_ = false;
    uint8_t underline_ = kUnderlineNone;
    bool underlineColored_ = false;
    Color underlineColor_ = kDefaultFg;
    GlyphId nextId_ = 1;
};

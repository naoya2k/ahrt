// SPDX-License-Identifier: Apache-2.0
// selection.h — 範囲選択と、コピー・ペーストで使うテキスト変換(Windowsのクリップボードには触れない)
#pragma once
#include "screen.h"

// ---------------------------------------------------------------------------
// 範囲選択: セル座標の「読み順の連続選択」。端のセルも含む。
// 行は、見えているいちばん上を 0 として数える。見る位置が動いたり画面がスクロールしたりしたら、中身と一緒に
// ずらす(Shift。App::SyncSelection が呼ぶ)ので、見えている範囲の外(負の行や、画面の行数以上)にもなる
// ---------------------------------------------------------------------------
struct Selection {
    bool active = false;      // 選択範囲がある(ハイライトする)
    bool dragging = false;    // マウスのボタンを押している間
    int anchorX = 0, anchorY = 0;   // 押した位置
    int caretX = 0, caretY = 0;     // いまの位置
    // 選んだ後の調整: 両端は、マウスでつかんで動かせる(App::SelectionEndAt、GrabSelectionEnd)
    enum End { kNoEnd = 0, kStart = 1, kEnd = 2 };   // 読み順で前の端と後ろの端
    bool adjusting = false;   // 端をつかんで動かしている(dragging も true。動かすのは caret)
    int hotEnd = kNoEnd;      // マウスが近くにあって、つかめる端(表示側が光らせる)

    void Clear() { active = false; dragging = false; adjusting = false; hotEnd = kNoEnd; }

    void Begin(int x, int y) {
        anchorX = caretX = x;
        anchorY = caretY = y;
        active = false;       // 動かすまでは選択にしない(ただのクリック)
        dragging = true;
        adjusting = false;
        hotEnd = kNoEnd;
    }

    void Update(int x, int y) {
        caretX = x;
        caretY = y;
        active = (caretX != anchorX || caretY != anchorY);
    }

    void Set(int x0, int y0, int x1, int y1) {
        anchorX = x0; anchorY = y0;
        caretX = x1; caretY = y1;
        active = true;
        dragging = false;
        adjusting = false;
        hotEnd = kNoEnd;
    }

    bool CaretIsStart() const { return caretY < anchorY || (caretY == anchorY && caretX < anchorX); }

    // 端 end を動かせるように、そちらを caret に、もう片方を anchor にする
    void MoveEnd(int end) {
        int sx, sy, ex, ey;
        Normalized(sx, sy, ex, ey);
        anchorX = end == kStart ? ex : sx; anchorY = end == kStart ? ey : sy;
        caretX = end == kStart ? sx : ex;  caretY = end == kStart ? sy : ey;
    }

    // Shift+クリック: (x, y) に近いほうの端を、そこへ動かす(続けてドラッグもできる)
    void ExtendNearest(int x, int y, int columns) {
        int sx, sy, ex, ey;
        Normalized(sx, sy, ex, ey);
        auto distance = [&](int cx, int cy) { return std::llabs((long long)(y - cy) * columns + (x - cx)); };
        MoveEnd(distance(sx, sy) < distance(ex, ey) ? kStart : kEnd);
        Update(x, y);
        dragging = true;
        adjusting = false;
        hotEnd = kNoEnd;
    }

    // つかんだ端を、文字と文字の境目(行 row の、桁 border の左の縁。0〜columns)へ動かす。
    // もう片方の端のセルは、越えても選んだままにする(選択が無くならない)
    void MoveToBorder(int border, int row, int columns) {
        const bool after = row > anchorY || (row == anchorY && border > anchorX);
        caretX = after ? border - 1 : border;
        caretY = row;
        if(caretX < 0) { caretX = columns - 1; --caretY; }              // 行頭まで = 前の行の終わりまで
        else if(caretX >= columns) { caretX = 0; ++caretY; }            // 行末から = 次の行の頭から
        active = true;
    }

    // 見えている中身が rows 行ずれた(正 = 下へ)。選択も同じだけずらす。
    // ドラッグで選んでいる間は、いまの位置(caret)はマウスの所に留まるので、押した位置だけをずらす。
    // 押しただけで動かしていない間は、両方ずらす(出力でずれただけで、選択にならないように)
    void Shift(int rows) {
        anchorY += rows;
        if(dragging && active) active = adjusting || caretX != anchorX || caretY != anchorY;
        else caretY += rows;
    }

    // 読み順で小さい方を start、大きい方を end にする
    void Normalized(int& sx, int& sy, int& ex, int& ey) const {
        bool anchorFirst = anchorY < caretY || (anchorY == caretY && anchorX <= caretX);
        sx = anchorFirst ? anchorX : caretX;
        sy = anchorFirst ? anchorY : caretY;
        ex = anchorFirst ? caretX : anchorX;
        ey = anchorFirst ? caretY : anchorY;
    }

    bool Contains(int x, int y) const {
        if(!active) return false;
        int sx, sy, ex, ey;
        Normalized(sx, sy, ex, ey);
        if(y < sy || y > ey) return false;
        if(y == sy && x < sx) return false;
        if(y == ey && x > ex) return false;
        return true;
    }

    // 全角は先頭と後続の2セルで1つとして扱う(片方だけがハイライトされないように)
    bool ContainsCell(const TerminalScreen& screen, int x, int y) const {
        if(Contains(x, y)) return true;
        const TerminalCell& c = screen.CellAt(x, y);
        if(c.width == 0 && x > 0 && Contains(x - 1, y)) return true;
        if(c.width == 2 && x + 1 < screen.Columns() && Contains(x + 1, y)) return true;
        return false;
    }
};

// 選択の端 end の縦の縁の位置: 行 row の、桁 border の左の縁(後ろの端なら、最後のセルの右の縁。全角は 2 桁)。
// 選択が無いか、その行が見えていなければ false
inline bool SelectionBorder(const TerminalScreen& screen, const Selection& selection, int end, int& border, int& row) {
    if(!selection.active || end == Selection::kNoEnd) return false;
    int sx, sy, ex, ey;
    selection.Normalized(sx, sy, ex, ey);
    row = end == Selection::kStart ? sy : ey;
    if(row < 0 || row >= screen.Rows()) return false;
    const int x = std::clamp(end == Selection::kStart ? sx : ex, 0, screen.Columns() - 1);
    const int width = screen.CellAt(x, row).width;
    if(end == Selection::kStart) border = width == 0 && x > 0 ? x - 1 : x;
    else border = std::min(screen.Columns(), x + (width == 2 ? 2 : 1));
    return true;
}

// ダブルクリック: 空白で区切られた「語」を選ぶ(パスやURLもそのまま選べる)
inline void SelectWordAt(const TerminalScreen& screen, int x, int y, Selection& selection) {
    auto isWord = [&](int cx) {
        const TerminalCell& c = screen.CellAt(cx, y);
        return c.width == 0 || c.ch != U' ';   // 全角の後続も語の一部
    };
    if(screen.CellAt(x, y).width == 0 && x > 0) --x;   // 後続セルなら先頭へ
    if(!isWord(x)) {
        selection.Set(x, y, x, y);
        return;
    }
    int x0 = x, x1 = x;
    while(x0 > 0 && isWord(x0 - 1)) --x0;
    while(x1 < screen.Columns() - 1 && isWord(x1 + 1)) ++x1;
    selection.Set(x0, y, x1, y);
}

// トリプルクリック: 行を選ぶ。自動折り返しでつながった行(論理行)は、見えている範囲で丸ごと選ぶ
// (長いコマンドやパスが折り返されていても一度で取れる。コピーでは折り返しを1行に戻す)
inline void SelectLineAt(const TerminalScreen& screen, int y, Selection& selection) {
    int y0 = y, y1 = y;
    while(y0 > 0 && screen.RowWrapped(y0 - 1)) --y0;
    while(y1 < screen.Rows() - 1 && screen.RowWrapped(y1)) ++y1;
    selection.Set(0, y0, screen.Columns() - 1, y1);
}

// ---------------------------------------------------------------------------
// 選択範囲のテキスト(UTF-16)。
//   * 行末の空白は削る
//   * 自動折り返しで続いている行は、改行を入れずにつなぐ
//   * 改行は LF。OS の決まり(Windows のクリップボードは CR LF)には、OS の層がクリップボードに入れるときに合わせる
//   * 全角の後続セルは飛ばす
// ---------------------------------------------------------------------------
inline std::wstring SelectionText(const TerminalScreen& screen, const Selection& selection) {
    if(!selection.active) return L"";
    int sx, sy, ex, ey;
    selection.Normalized(sx, sy, ex, ey);
    // 見えていない行(さかのぼった先と、画面の下に隠れた行)も読む。スクロールバッファの上限で捨てた行と、
    // 画面より下は読まない
    const int first = screen.AlternateScreen() ? 0 : screen.ViewOffset() - screen.HistorySize();
    const int last = screen.Rows() - 1 + screen.ViewOffset();
    if(sy > last || ey < first) return L"";
    if(sy < first) { sy = first; sx = 0; }
    sx = std::min(sx, screen.Columns() - 1);
    if(ey > last) { ey = last; ex = screen.Columns() - 1; }
    ex = std::min(ex, screen.Columns() - 1);

    std::wstring out;
    for(int y = sy; y <= ey; ++y) {
        int x0 = (y == sy) ? sx : 0;
        int x1 = (y == ey) ? ex : screen.Columns() - 1;
        if(screen.CellAt(x0, y).width == 0 && x0 > 0) --x0;   // 全角の途中から始まるなら先頭から

        std::wstring line;
        for(int x = x0; x <= x1; ++x) {
            const TerminalCell& c = screen.CellAt(x, y);
            if(c.width == 0) continue;
            wchar_t unit[2];
            int n = ToUtf16(c.ch, unit);
            line.append(unit, n);
        }

        bool joinsNext = y < ey && screen.RowWrapped(y);
        // 全角が入りきらず最右列を空けて折り返した行は、その空白を取り除いてつなぐ
        if(joinsNext && x1 == screen.Columns() - 1 && !line.empty() && line.back() == L' ' &&
           screen.CellAt(screen.Columns() - 1, y).id == 0 && screen.CellAt(0, y + 1).width == 2)
            line.pop_back();
        if(!joinsNext) {
            while(!line.empty() && line.back() == L' ') line.pop_back();
        }
        out += line;
        if(y < ey && !joinsNext) out += L'\n';
    }
    return out;
}

// ---------------------------------------------------------------------------
// ペーストするテキスト(UTF-8)。
//   * 改行(CRLF / LF / CR)は、Enterキーと同じ CR にする
//   * タブ以外の制御文字(ESCを含む)は取り除く。ブラケットペーストの終端を偽装されないため
//   * bracketed が true なら ESC[200~ ... ESC[201~ で囲む(bashが貼り付けを実行せず、入力欄に入れる)
// ---------------------------------------------------------------------------
inline std::string PasteText(const std::wstring& text, bool bracketed) {
    std::string out;
    if(bracketed) out += "\x1b[200~";
    for(size_t i = 0; i < text.size(); ++i) {
        char32_t cp = text[i];
        if(cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size() &&
           text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (text[i + 1] - 0xDC00);
            ++i;
        } else if(cp >= 0xD800 && cp <= 0xDFFF) {
            continue;   // 対にならないサロゲートは捨てる
        }

        if(cp == U'\r') {
            if(i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            out += '\r';
        } else if(cp == U'\n') {
            out += '\r';
        } else if(cp == U'\t' || (cp >= 0x20 && cp != 0x7f && !(cp >= 0x80 && cp < 0xa0))) {
            out += ToUtf8(cp);
        }
        // それ以外の制御文字は捨てる
    }
    if(bracketed) out += "\x1b[201~";
    return out;
}

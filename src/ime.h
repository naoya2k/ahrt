// SPDX-License-Identifier: Apache-2.0
// ime.h — IME の変換中の文字列(on-the-spot で端末の画面の中に描く)
//
// 変換中の文字列は、まだシェルへ送っていないので、端末の真実(TerminalScreen)には入れない。
// 描画の上に重ねる別の層として持ち、カーソルの位置から描く。確定したら文字列をシェルへ送り、
// シェルが送り返してきた文字が、ふつうの出現として(波と花火つきで)現れる。
#pragma once
#include "common.h"
#include "unicode.h"

struct CompositionView {
    bool active = false;
    std::u32string text;
    std::vector<uint8_t> target;        // 1 = 変換中の文節(変換の対象として選ばれている所)
    std::vector<uint8_t> clauseStart;   // 1 = 文節の先頭
    int caret = 0;                      // 変換中の文字列の中のカーソルの位置(文字の番号)
    int gone = 0;                       // 先頭から外れて、本物の文字になったセルの数(通算)。増えたぶん、始まりが後ろへ動いている

    void Clear() { *this = CompositionView{}; }
};

// 変換中の文字列の、各文字のセルの位置(カーソルの位置から並べ、右端を越えたら次の行の先頭へ折り返す)
struct CompositionCell {
    int col = 0, row = 0;
    int cells = 1;   // 全角は2
};

// 文字 i の位置を out[i] に、カーソル(文字列の中の caret 番目の前)の位置を out[text.size()] に入れる
inline void LayoutComposition(const CompositionView& comp, int startCol, int startRow, int columns,
                              std::vector<CompositionCell>& out) {
    out.clear();
    int col = startCol, row = startRow;
    for(char32_t ch : comp.text) {
        int w = std::max(1, CharWidth(ch));
        if(col + w > columns) { col = 0; ++row; }
        out.push_back({col, row, w});
        col += w;
    }
    if(col >= columns) { col = 0; ++row; }
    out.push_back({col, row, 1});   // 末尾(カーソルが文字列の最後にあるとき)
}

// 変換中の文字列の中の範囲 [a, b)(先頭から何セル目か。小数でよい)を、行ごとの切れ端にして fn へ渡す。
// fn(左端の桁, 右端の桁, 行, 切れ端の始まり, 切れ端の終わり)。桁は小数(セルの途中まで)
template<class F>
inline void ForEachCompositionPiece(const std::vector<CompositionCell>& cells, size_t count, float a, float b,
                                    F fn) {
    float u = 0;
    for(size_t i = 0; i < count; ++i) {
        const CompositionCell& c = cells[i];
        float s = std::max(a, u), e = std::min(b, u + c.cells);
        if(e > s) fn(c.col + (s - u), c.col + (e - u), c.row, s, e);
        u += c.cells;
    }
}

// 変換中、カーソルより後ろの端末の文字を押しのけた位置。行をつないだ通し番号(row * columns + col)に
// shift セルを足して、行と桁に戻す(右端を越えたら次の行へ回る)。shift は小数でよい(動きの途中)
inline void ShiftCell(float col, float row, float shift, int columns, float& outCol, float& outRow) {
    float linear = row * columns + col + shift;
    outRow = std::floor(linear / columns);
    outCol = linear - outRow * columns;
}

// 確定した文字列 sent のうち、シェルからの出力 output に、先頭から順に出てきた文字の数。
// 出力は途中で切れて届くことがあり(行末など)、間に空白やカーソル移動が挟まる。エスケープシーケンスの中は数えない。
// other には、sent に無い文字(空白と制御文字は除く)が出てきたかを入れる
inline size_t EchoedCount(const std::u32string& sent, const std::vector<char32_t>& output, bool& other) {
    size_t k = 0;
    other = false;
    for(size_t i = 0; i < output.size() && k < sent.size(); ++i) {
        if(output[i] == 0x1B) {
            const char32_t kind = i + 1 < output.size() ? output[i + 1] : 0;
            ++i;
            if(kind == U'[') {                                 // CSI: 終わりの文字(@〜~)まで
                do { ++i; } while(i < output.size() && !(output[i] >= 0x40 && output[i] <= 0x7E));
            } else if(kind == U']') {                          // OSC: BEL か ESC \ まで
                while(i < output.size() && output[i] != 0x07 && output[i] != 0x1B) ++i;
                if(i < output.size() && output[i] == 0x1B) ++i;
            }
            continue;
        }
        if(output[i] == sent[k]) ++k;
        else if(output[i] > U' ' && output[i] != 0x7F && output[i] != 0x3000) other = true;
    }
    return k;
}

// UTF-16 の文字列を、コードポイントの並びにする。index16[k] は、UTF-16 の k 番目の単位が何文字目に当たるか
inline std::u32string Utf16ToCodepoints(const std::wstring& s, std::vector<int>* index16 = nullptr) {
    std::u32string out;
    if(index16) index16->assign(s.size() + 1, 0);
    for(size_t i = 0; i < s.size(); ++i) {
        if(index16) (*index16)[i] = (int)out.size();
        char32_t cp = s[i];
        if(cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            ++i;
            if(index16) (*index16)[i] = (int)out.size();
        }
        out.push_back(cp);
    }
    if(index16) (*index16)[s.size()] = (int)out.size();
    return out;
}

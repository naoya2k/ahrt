// SPDX-License-Identifier: Apache-2.0
// unicode.h — UTF-8デコード・UTF-16変換・文字幅の判定
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// 文字幅: 0=結合文字など(前の文字に重なる) 1=半角 2=全角
//
// 端末と、その中のアプリ(シェル、vim など)が同じ幅で数えないと、列がずれる。何に合わせるかは、
// 出力を渡してくる疑似端末で違うので、規則を2つ持つ(どちらを使うかは Pty::Widths が決める):
//   Unicode  Unicode の East Asian Width が W / F なら 2、結合文字・書式の文字などは 0、それ以外は 1。
//            Linux や macOS の wcwidth と同じ考え方(forkpty の上のアプリはこれで数える)。
//            asciinema で録った記録の再生もこれで読む
//   ConPty   Windows の ConPTY が画面のバッファに置くとおり。全部の文字を測ったところ、Unicode の
//            規則と違うのは次の2つだけだった(Windows 11、2026年12月):
//              * 幅 0 の文字が無い(結合文字、ZWJ、異体字セレクタも 1 桁を取る。é を e + ◌́ で書くと 2 桁)
//              * 国旗を作る文字(U+1F1E6..1F1FF。Unicode では N)は 2 桁
// 表は Unicode のデータから作る(unicode_width.h。tools/gen_unicode_width.py)。
// 曖昧幅(○ ● ─ など)は kAmbiguousWide が false なら半角として扱う(ConPTY も半角)。
// ---------------------------------------------------------------------------
#include "unicode_width.h"

constexpr bool kAmbiguousWide = false;

enum class WidthRule : uint8_t { Unicode, ConPty };

inline bool InRange(char32_t c, char32_t lo, char32_t hi) { return c >= lo && c <= hi; }

template<size_t N>
inline bool InRanges(const char32_t (&table)[N][2], char32_t c) {
    size_t lo = 0, hi = N;   // c を含みうる範囲を二分探索で探す
    while(lo < hi) {
        size_t mid = (lo + hi) / 2;
        if(c < table[mid][0]) hi = mid;
        else if(c > table[mid][1]) lo = mid + 1;
        else return true;
    }
    return false;
}

// 見た目の無い文字(Unicode の Default_Ignorable_Code_Point のおもなもの: ZWJ、異体字セレクタ、
// 方向の制御、タグ文字など)。ConPTY の規則では、これらも 1 桁を取ってセルに入るので、描くときは何も描かない
// (フォントに字形が無く、□ が出てしまうため)
inline bool IsDefaultIgnorable(char32_t c) {
    return c == 0x034F || c == 0x061C || c == 0x115F || c == 0x1160 || InRange(c, 0x17B4, 0x17B5) ||
           InRange(c, 0x180B, 0x180F) || InRange(c, 0x200B, 0x200F) || InRange(c, 0x202A, 0x202E) ||
           InRange(c, 0x2060, 0x206F) || c == 0x3164 || InRange(c, 0xFE00, 0xFE0F) || c == 0xFEFF ||
           c == 0xFFA0 || InRange(c, 0x1BCA0, 0x1BCA3) || InRange(c, 0x1D173, 0x1D17A) ||
           InRange(c, 0xE0000, 0xE0FFF);
}

inline int CharWidth(char32_t c, WidthRule rule = WidthRule::Unicode) {
    if(c < 0x300) return 1;
    if(rule == WidthRule::Unicode && InRanges(kZeroRanges, c)) return 0;
    if(rule == WidthRule::ConPty && InRange(c, 0x1F1E6, 0x1F1FF)) return 2;
    if(InRanges(kWideRanges, c)) return 2;

    // 曖昧幅(罫線・記号・ギリシャ・キリル文字など)
    if(kAmbiguousWide &&
       (InRange(c, 0x2460, 0x24FF) || InRange(c, 0x2500, 0x257F) || InRange(c, 0x25A0, 0x25FF) ||
        InRange(c, 0x2600, 0x2606) || c == 0x203B))
        return 2;

    return 1;
}
// ---------------------------------------------------------------------------
// UTF-8 → コードポイントの増分デコーダ(バイトが途中で切れても次の入力へ持ち越す)
// 不正なバイト列は U+FFFD にする。
// ---------------------------------------------------------------------------
class Utf8Decoder {
public:
    void Feed(const std::string& bytes, std::vector<char32_t>& out) {
        for(unsigned char b : bytes) Step(b, out);
    }

private:
    void Step(unsigned char b, std::vector<char32_t>& out) {
        for(;;) {
            if(need_ == 0) {
                if(b < 0x80) out.push_back(b);
                else if((b & 0xE0) == 0xC0) { need_ = 1; cp_ = b & 0x1F; min_ = 0x80; }
                else if((b & 0xF0) == 0xE0) { need_ = 2; cp_ = b & 0x0F; min_ = 0x800; }
                else if((b & 0xF8) == 0xF0) { need_ = 3; cp_ = b & 0x07; min_ = 0x10000; }
                else out.push_back(0xFFFD);
                return;
            }
            if((b & 0xC0) == 0x80) {
                cp_ = (cp_ << 6) | (b & 0x3F);
                if(--need_ == 0) {
                    bool bad = cp_ < min_ || cp_ > 0x10FFFF || (cp_ >= 0xD800 && cp_ <= 0xDFFF);
                    out.push_back(bad ? 0xFFFD : cp_);
                }
                return;
            }
            // 継続バイトが来なかった: 途中までを捨てて、このバイトを最初から処理し直す
            out.push_back(0xFFFD);
            need_ = 0;
        }
    }

    int need_ = 0;
    char32_t cp_ = 0;
    char32_t min_ = 0;
};

// コードポイント → wchar_t の文字列(Windows では UTF-16)。書き込んだ wchar_t の数(1か2)を返す。
// wchar_t が 32 ビット(macOS、Linux)なら、サロゲートに分けず 1 単位で書く
inline int ToUtf16(char32_t cp, wchar_t out[2]) {
    if(sizeof(wchar_t) >= 4 || cp < 0x10000) {
        out[0] = (wchar_t)cp;
        return 1;
    }
    cp -= 0x10000;
    out[0] = (wchar_t)(0xD800 + (cp >> 10));
    out[1] = (wchar_t)(0xDC00 + (cp & 0x3FF));
    return 2;
}

// コードポイント → UTF-8
inline std::string ToUtf8(char32_t cp) {
    std::string s;
    if(cp < 0x80) {
        s += (char)cp;
    } else if(cp < 0x800) {
        s += (char)(0xC0 | (cp >> 6));
        s += (char)(0x80 | (cp & 0x3F));
    } else if(cp < 0x10000) {
        s += (char)(0xE0 | (cp >> 12));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    } else {
        s += (char)(0xF0 | (cp >> 18));
        s += (char)(0x80 | ((cp >> 12) & 0x3F));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    }
    return s;
}

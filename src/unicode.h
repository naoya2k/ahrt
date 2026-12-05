// SPDX-License-Identifier: Apache-2.0
// unicode.h — UTF-8デコード・UTF-16変換・文字幅の判定
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// 文字幅: 0=結合文字など(単独では表示しない) 1=半角 2=全角
//
// ConPTY(conhost)やbashのwcwidthの判定と一致している必要がある。
// 食い違うと列がずれるので、崩れる文字があればここの表を直す。
// 曖昧幅(○ ● ─ など)は kAmbiguousWide が false なら半角として扱う。
// ---------------------------------------------------------------------------
constexpr bool kAmbiguousWide = false;

inline bool InRange(char32_t c, char32_t lo, char32_t hi) { return c >= lo && c <= hi; }

inline int CharWidth(char32_t c) {
    if(c < 0x300) return 1;

    // 幅0: 結合文字、ゼロ幅文字、異体字セレクタ
    if(InRange(c, 0x300, 0x36F) || InRange(c, 0x1AB0, 0x1AFF) || InRange(c, 0x1DC0, 0x1DFF) ||
       InRange(c, 0x200B, 0x200F) || InRange(c, 0x202A, 0x202E) || InRange(c, 0x2060, 0x2064) ||
       InRange(c, 0x20D0, 0x20FF) || InRange(c, 0x3099, 0x309A) || InRange(c, 0xFE00, 0xFE0F) ||
       InRange(c, 0xFE20, 0xFE2F) || c == 0xFEFF || InRange(c, 0xE0100, 0xE01EF))
        return 0;

    // 幅2: East Asian Wide / Fullwidth と絵文字
    if(InRange(c, 0x1100, 0x115F) ||
       c == 0x231A || c == 0x231B || c == 0x2329 || c == 0x232A ||
       InRange(c, 0x23E9, 0x23EC) || c == 0x23F0 || c == 0x23F3 ||
       c == 0x25FD || c == 0x25FE || c == 0x2614 || c == 0x2615 ||
       InRange(c, 0x2648, 0x2653) || c == 0x267F || c == 0x2693 || c == 0x26A1 ||
       c == 0x26AA || c == 0x26AB || c == 0x26BD || c == 0x26BE || c == 0x26C4 || c == 0x26C5 ||
       c == 0x26CE || c == 0x26D4 || c == 0x26EA || c == 0x26F2 || c == 0x26F3 || c == 0x26F5 ||
       c == 0x26FA || c == 0x26FD || c == 0x2705 || c == 0x270A || c == 0x270B || c == 0x2728 ||
       c == 0x274C || c == 0x274E || InRange(c, 0x2753, 0x2755) || c == 0x2757 ||
       InRange(c, 0x2795, 0x2797) || c == 0x27B0 || c == 0x27BF || c == 0x2B1B || c == 0x2B1C ||
       c == 0x2B50 || c == 0x2B55 ||
       InRange(c, 0x2E80, 0x303E) || InRange(c, 0x3041, 0x33FF) || InRange(c, 0x3400, 0x4DBF) ||
       InRange(c, 0x4E00, 0xA4CF) || InRange(c, 0xA960, 0xA97F) || InRange(c, 0xAC00, 0xD7A3) ||
       InRange(c, 0xF900, 0xFAFF) || InRange(c, 0xFE10, 0xFE19) || InRange(c, 0xFE30, 0xFE6F) ||
       InRange(c, 0xFF00, 0xFF60) || InRange(c, 0xFFE0, 0xFFE6) ||
       InRange(c, 0x1B000, 0x1B2FF) || InRange(c, 0x1F300, 0x1F64F) || InRange(c, 0x1F680, 0x1F6FF) ||
       InRange(c, 0x1F900, 0x1F9FF) || InRange(c, 0x1FA70, 0x1FAFF) ||
       InRange(c, 0x20000, 0x3FFFD))
        return 2;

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

// コードポイント → UTF-16。書き込んだ wchar_t の数(1か2)を返す
inline int ToUtf16(char32_t cp, wchar_t out[2]) {
    if(cp < 0x10000) {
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

// SPDX-License-Identifier: Apache-2.0
// minimap.h — ミニマップが見せる行の範囲(OS に依らない)
//
// スクロールバッファの全部ではなく、決まった行数(minimap.lines)だけを見せる。ふだんは最新の行までで、動かない。
// 見ている所がその外へ出たときだけ、入るところまでずれる。中を押したりドラッグしたりしても地図は動かないので、
// 指した所がマウスの下から逃げない。
#pragma once
#include <algorithm>

struct MinimapWindow {
    int first = 0;   // 見せている最初の行(LineCell の数え方。直前の Update のとき)
    int count = 0;   // 見せている行数
    int total = 0;   // そのときの全部の行数

    // 隠れたら呼ぶ。次に出るときは、最新の行までを見せる
    void Reset() { live_ = true; }
    bool Partial() const { return count < total; }

    // base: いちばん古い行の通し番号(古い行が捨てられても、同じ行を見せ続けるため)。viewTop: 見えているいちばん上の行。
    // hold: ドラッグ中。出力が来ても、最新の行を追わない
    void Update(long long base, int totalLines, int viewTop, int rows, int span, bool hold) {
        total = std::max(1, totalLines);
        count = std::clamp(span, std::min(rows, total), total);
        const int last = total - count;
        first = live_ && !hold ? last : (int)std::clamp(top_ - base, 0LL, (long long)last);
        first = std::max(first, viewTop + rows - count);
        first = std::clamp(std::min(first, viewTop), 0, last);
        top_ = base + first;
        live_ = first == last;
    }

    // 縦の位置 t(0 = 上端、1 = 下端)が指す行を真ん中にしたときの、見える範囲のいちばん上の行。地図の外へは出ない
    int ViewTopAt(float t, int rows) const {
        const int line = first + (int)(std::clamp(t, 0.0f, 1.0f) * count);
        return std::clamp(line - rows / 2, first, std::max(first, first + count - rows));
    }

    // 全体のバーの t が指す所を、地図の真ん中にする。戻り値は、見える範囲のいちばん上の行
    int JumpTo(float t, int rows) {
        const int line = (int)(std::clamp(t, 0.0f, 1.0f) * total);
        const long long base = top_ - first;
        first = std::clamp(line - count / 2, 0, total - count);
        top_ = base + first;
        live_ = first == total - count;
        return std::clamp(line - rows / 2, 0, std::max(0, total - rows));
    }

private:
    long long top_ = 0;   // first の通し番号
    bool live_ = true;    // 最新の行まで見せている
};

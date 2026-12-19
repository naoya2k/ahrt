// SPDX-License-Identifier: Apache-2.0
// cast.h — 記録(asciicast v2。recorder.h)の読み込み。再生(App::StartPlayback)で使う
#pragma once
#include "unicode.h"
#include <string>
#include <vector>

struct CastEvent {
    double time = 0;     // 記録を始めてからの秒
    std::string type;    // "o"(出力)、"r"(大きさ)、"ahrt"(AHRT だけの出来事)など
    std::string data;    // 中身(UTF-8)
};

struct Cast {
    int width = 80, height = 24;
    std::vector<CastEvent> events;   // 時刻の順
    double Length() const { return events.empty() ? 0 : events.back().time; }
};

// text: ファイルの中身。読めなければ false を返し、error に理由を入れる。
// 読めない行(壊れた行など)は飛ばす。時刻が前の行より戻っていたら、前の行の時刻にそろえる
bool ParseCast(const std::string& text, Cast& out, std::string& error);

// 記録の出力の、文字の幅の数え方。"ahrt" の "widths ..." があればそれ。無くても AHRT の記録("cell" がある)
// なら ConPTY の出力なので ConPty。それ以外(asciinema で録ったものなど)は Unicode
WidthRule CastWidthRule(const Cast& cast);

// JSON の文字列("..." の中身)を読み、UTF-8 にする。pos は最初の " の位置で、読み終えたら閉じる " の次へ進む
bool ParseJsonString(const std::string& s, size_t& pos, std::string& out);

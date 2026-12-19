// SPDX-License-Identifier: Apache-2.0
// recorder.h — 記録: シェルの出力と、窓の大きさの変更などを、時刻つきでファイルに書き出す。
// 後で同じ画面を(効果を変えて)再生するため。
//
// 形は asciicast v2(asciinema の記録の形。https://docs.asciinema.org/manual/asciicast/v2/)。
// 1 行目が見出しの JSON、2 行目からが 1 行 1 つの出来事 [始めてからの秒, 種類, 中身]:
//   "o"    シェルの出力(UTF-8 の文字列。途中で切れた UTF-8 は、次の出力とつないでから書く)
//   "r"    大きさの変更("80x25" = 桁数x行数)
//   "ahrt" AHRT だけの出来事(asciinema の再生では無視される)。中身は語で始まる:
//            "enter"                Enter を押した(直後をゆっくりにする設定のため。押したことだけで、打った文字は書かない)
//            "reset"                端末のリセット
//            "view 12"              スクロールバッファをさかのぼって見る位置(行数。0 = いまの画面。ホイールなど)
//            "cell 8x19"            セルの大きさが変わった(フォントの大きさを変えた)
//            "widths conpty"        出力の文字の幅の数え方(unicode.h の WidthRule。"conpty" / "unicode")
//            "ime-start" / "ime-end"
//            "ime <caret> <target> <clause> <text>"   変換中の文字列(target / clause は文字ごとの 0 / 1)
//            "commit <text>"        確定した文字列(シェルへ送り、送り返されるまで描き続ける)
// キー入力そのもの("i")は書かない(画面に出ないもの、たとえばパスワードを残さないため)。
// 途中から記録を始めたときは、そのときの画面を、それを描く出力(Snapshot)として最初に書く
#pragma once
#include "screen.h"
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>

class Recorder {
public:
    using Clock = std::chrono::steady_clock;

    // 記録を始める。out: 書き出す先(Stop で閉じる)。columns / rows: いまの大きさ。
    // unixTime: 始めた時刻(1970 年からの秒)。snapshot: 最初に流す出力(いまの画面。空でよい)
    void Start(FILE* out, int columns, int rows, long long unixTime, const std::string& snapshot);
    void Stop();
    bool Active() const { return out_ != nullptr; }

    void Output(const std::string& bytes);
    void Resize(int columns, int rows);
    void Mark(const std::string& data);   // "ahrt" の出来事

    // テスト用: 時刻の測り方(既定は Clock::now)
    std::function<Clock::time_point()> now = [] { return Clock::now(); };

    // UTF-8 を JSON の文字列("..." を含む)にする。正しくない UTF-8 は U+FFFD にする
    static std::string JsonString(const std::string& utf8);
    // bytes の末尾が UTF-8 の途中で切れていたら、その切れ端の長さ(0〜3)
    static size_t IncompleteUtf8Tail(const std::string& bytes);
    // いまの画面(見えている範囲)を描く出力: 全体を消し、行ごとに文字と色を置き、カーソルを戻す。
    // 文字・色・太字・斜体・下線と、代替画面か、カーソルが見えるかだけ(スクロールバッファやモードは入れない)
    static std::string Snapshot(const TerminalScreen& screen);

private:
    void Event(const char* type, const std::string& data);
    FILE* out_ = nullptr;
    Clock::time_point start_{};
    std::string pending_;   // 途中で切れた UTF-8(次の出力の頭につなぐ)
};

// SPDX-License-Identifier: Apache-2.0
// common.h — 全ファイル共通の定数と型。
// コアロジック(端末・表示の状態・アニメーション)は OS に依らないので、ここでは windows.h を読まない。
// Windows の API を使うファイル(win32/)は、win32/win32.h を読む
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

// 画面: 起動時の桁数・行数(ウィンドウのリサイズで変わる。実際の大きさは TerminalScreen::Columns/Rows)
constexpr int kColumns = 100;
constexpr int kRows = 32;

// 色(8ビットの RGB)。並びは 0x00BBGGRR(Win32 の COLORREF と同じ。そのまま渡せる)
using Color = uint32_t;
constexpr Color Rgb(int r, int g, int b) {
    return (Color)((r & 255) | ((g & 255) << 8) | ((b & 255) << 16));
}
constexpr int RedOf(Color c) { return (int)(c & 255); }
constexpr int GreenOf(Color c) { return (int)((c >> 8) & 255); }
constexpr int BlueOf(Color c) { return (int)((c >> 16) & 255); }

// セルの大きさとフォント。起動中に変えられる値として持ち回る(Renderer と VisualTerminal と main が同じものを持つ)。
// 既定値は最初の版の 8×22(Consolas 18px)。効果の大きさは、この既定のセルを基準にした倍率 Scale() で合わせる
struct CellMetrics {
    int width = 8;                  // セルの幅(px)
    int height = 22;                // セルの高さ(px)
    int fontHeight = 18;            // 半角の行の高さ(px)
    int wideFontHeight = 16;        // 全角・記号の行の高さ(px)。2セル幅(= width*2)に収まる大きさ
    std::wstring narrowFont = L"Consolas";
    std::wstring wideFont = L"MS Gothic";           // 日本語・全角
    std::wstring symbolFont = L"Segoe UI Symbol";   // 記号(白黒)
    std::wstring emojiFont = L"Segoe UI Emoji";     // カラーの絵文字(emoji.h の IsColorEmoji)

    static constexpr int kReferenceHeight = 22;     // 倍率 1 のセルの高さ
    float Scale() const { return (float)height / kReferenceHeight; }
    bool operator==(const CellMetrics&) const = default;
};

// 既定の色
constexpr Color kDefaultFg = Rgb(238, 238, 238);
constexpr Color kDefaultBg = Rgb(10, 10, 14);
constexpr Color kSelectionBg = Rgb(38, 79, 120);   // 範囲選択の背景
constexpr Color kMinimapSelection = Rgb(60, 150, 255);   // ミニマップに出す、選択した範囲
constexpr Color kCompositionBg = Rgb(24, 40, 64);        // IME の変換中の文字列の背景(薄い青)
constexpr Color kCompositionTargetBg = Rgb(60, 116, 172); // そのうち変換中の文節の背景(範囲選択より明るい青)
constexpr Color kImeCursorColor = Rgb(130, 70, 40); // IME で文字を作るモード(ひらがななど)のカーソル
constexpr float kBarBright = 3.0f;   // 合字の途中の縦棒のカーソルの明るさ(ブロックの何倍か。細い分、明るくする)

// 太字(SGR 1)の表し方。Light: 線を太くせず、セルの背景との明るさの差を強める(AHRT の表し方)。
// Heavy: フォントの太字で描く。Bright: 基本の8色(30〜37)を明るい8色(90〜97)にするだけ(Windows Terminal の既定)
enum class BoldStyle { Light = 0, Heavy = 1, Bright = 2 };

// 下線の形(SGR 4 / 4:n / 21)
enum : uint8_t { kUnderlineNone = 0, kUnderlineSingle = 1, kUnderlineDouble = 2, kUnderlineCurly = 3,
                 kUnderlineDotted = 4, kUnderlineDashed = 5 };

// 文字1つ1つに振られる識別子。0 = グリフなし(空白)
using GlyphId = uint64_t;

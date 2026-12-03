// common.h — 全ファイル共通の定数と型
#pragma once
#define _WIN32_WINNT 0x0A00
#include <windows.h>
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
constexpr int kCellWidth = 8;
constexpr int kCellHeight = 22;
constexpr int kFontHeight = 18;

// 全角文字は2セル幅(=kCellWidth*2 px)に収まる高さのフォントで描く
constexpr int kWideFontHeight = kCellWidth * 2;
constexpr const wchar_t* kNarrowFontName = L"Consolas";
constexpr const wchar_t* kWideFontName = L"MS Gothic";          // 日本語・全角
constexpr const wchar_t* kSymbolFontName = L"Segoe UI Symbol";   // 絵文字・記号

// ConPTYの読み取りスレッドからウィンドウへの通知
constexpr UINT WM_TERMINAL_DATA = WM_APP + 1;   // lParam: OutputPacket*
constexpr UINT WM_TERMINAL_EXIT = WM_APP + 2;   // 子プロセス(bash)が終了した

// 既定の色
constexpr COLORREF kDefaultFg = RGB(238, 238, 238);
constexpr COLORREF kDefaultBg = RGB(10, 10, 14);
constexpr COLORREF kSelectionBg = RGB(38, 79, 120);   // 範囲選択の背景
constexpr COLORREF kImeCursorColor = RGB(130, 70, 40); // IME で文字を作るモード(ひらがななど)のカーソル

// 文字1つ1つに振られる識別子。0 = グリフなし(空白)
using GlyphId = uint64_t;

// SPDX-License-Identifier: Apache-2.0
// win32.h — Windows の層(src/win32/)の共通の読み込み。
// コアロジック(src/)は OS に依らず、windows.h を読まない。Windows の API を使うのは、この層のファイルだけ
#pragma once
#define _WIN32_WINNT 0x0A00   // windows.h の前に決める(ConPTY などの Windows 10 の API)
#include <windows.h>
#include "../common.h"

// ConPTY の読み取りスレッドからウィンドウへの通知
constexpr UINT WM_TERMINAL_DATA = WM_APP + 1;   // lParam: OutputPacket*
constexpr UINT WM_AHRT_CAPTURE = WM_APP + 3;    // 窓の絵を保存する(Ctrl+Shift+F12 と同じ。テストのスクリプトから送る)
constexpr UINT WM_AHRT_CAPTURED = WM_APP + 4;   // 保存し終えた(wParam: 1 なら書けた)
constexpr UINT WM_TERMINAL_EXIT = WM_APP + 2;   // 子プロセス(bash)が終了した

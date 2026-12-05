// SPDX-License-Identifier: Apache-2.0
// keys.h — 特殊キー(矢印・F キー・Home など)をシェルへ送るバイト列にする(xterm と同じ形)
#pragma once
#include "common.h"
#include <string>

// 押されている修飾キー
struct KeyModifiers {
    bool shift = false;
    bool alt = false;
    bool control = false;
    // xterm の修飾の番号: 1 + Shift(1) + Alt(2) + Ctrl(4)。修飾なしは 1
    int Code() const { return 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (control ? 4 : 0); }
};

// 特殊キーのバイト列。特殊キーでなければ空。
//   * 矢印: ESC [ A(アプリケーションモードでは ESC O A)。修飾つきは ESC [ 1 ; m A
//   * Home / End: ESC [ H / ESC [ F。修飾つきは ESC [ 1 ; m H
//   * Insert / Delete / PageUp / PageDown / F5〜F12: ESC [ n ~。修飾つきは ESC [ n ; m ~
//   * F1〜F4: ESC O P〜S。修飾つきは ESC [ 1 ; m P〜S
//   * Tab: TAB。Shift+Tab は ESC [ Z
//   * Backspace: DEL(0x7f)。Ctrl+Backspace は BS(0x08。単語の削除に割り当てるシェルが多い)
//   * Enter: CR。Escape: ESC
// Alt だけの Enter / Backspace / Tab / Escape は、ここでは扱わない(WM_SYSCHAR が ESC を前につけて送る)
inline std::string SpecialKeySequence(unsigned key, KeyModifiers mods, bool appCursorKeys) {
    const int m = mods.Code();
    auto csi = [&](const char* body, char final) {        // ESC [ body ; m final(修飾なしなら body final)
        std::string s = "\x1b[";
        if(m == 1) s += body;
        else s += std::string(*body ? body : "1") + ";" + std::to_string(m);
        return s + final;
    };
    auto letter = [&](char final, bool ss3) {            // 修飾なしなら ESC O x / ESC [ x、修飾つきは ESC [ 1 ; m x
        if(m == 1) return std::string(ss3 ? "\x1bO" : "\x1b[") + final;
        return "\x1b[1;" + std::to_string(m) + final;
    };
    switch(key) {
    case VK_UP: return letter('A', appCursorKeys);
    case VK_DOWN: return letter('B', appCursorKeys);
    case VK_RIGHT: return letter('C', appCursorKeys);
    case VK_LEFT: return letter('D', appCursorKeys);
    case VK_HOME: return letter('H', false);
    case VK_END: return letter('F', false);
    case VK_INSERT: return csi("2", '~');
    case VK_DELETE: return csi("3", '~');
    case VK_PRIOR: return csi("5", '~');
    case VK_NEXT: return csi("6", '~');
    case VK_F1: return letter('P', true);
    case VK_F2: return letter('Q', true);
    case VK_F3: return letter('R', true);
    case VK_F4: return letter('S', true);
    case VK_F5: return csi("15", '~');
    case VK_F6: return csi("17", '~');
    case VK_F7: return csi("18", '~');
    case VK_F8: return csi("19", '~');
    case VK_F9: return csi("20", '~');
    case VK_F10: return csi("21", '~');
    case VK_F11: return csi("23", '~');
    case VK_F12: return csi("24", '~');
    case VK_TAB: return mods.alt ? "" : mods.shift ? "\x1b[Z" : "\t";
    case VK_BACK: return mods.alt ? "" : mods.control ? "\x08" : "\x7f";
    case VK_RETURN: return mods.alt ? "" : "\r";
    case VK_ESCAPE: return mods.alt ? "" : "\x1b";
    default: return "";
    }
}

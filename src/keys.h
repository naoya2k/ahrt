// SPDX-License-Identifier: Apache-2.0
// keys.h — 特殊キー(矢印・F キー・Home など)をシェルへ送るバイト列にする(xterm と同じ形)
#pragma once
#include "common.h"
#include <string>

// 特殊キー(OS に依らない名前。OS のキーの番号からの読み替えは、それぞれの層で行う)
enum class Key {
    None,
    Up, Down, Right, Left, Home, End, Insert, Delete, PageUp, PageDown,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Tab, Backspace, Enter, Escape,
};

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
// Alt だけの Enter / Backspace / Tab / Escape は、ここでは扱わない(文字の入力の側が ESC を前につけて送る)
inline std::string SpecialKeySequence(Key key, KeyModifiers mods, bool appCursorKeys) {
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
    case Key::Up: return letter('A', appCursorKeys);
    case Key::Down: return letter('B', appCursorKeys);
    case Key::Right: return letter('C', appCursorKeys);
    case Key::Left: return letter('D', appCursorKeys);
    case Key::Home: return letter('H', false);
    case Key::End: return letter('F', false);
    case Key::Insert: return csi("2", '~');
    case Key::Delete: return csi("3", '~');
    case Key::PageUp: return csi("5", '~');
    case Key::PageDown: return csi("6", '~');
    case Key::F1: return letter('P', true);
    case Key::F2: return letter('Q', true);
    case Key::F3: return letter('R', true);
    case Key::F4: return letter('S', true);
    case Key::F5: return csi("15", '~');
    case Key::F6: return csi("17", '~');
    case Key::F7: return csi("18", '~');
    case Key::F8: return csi("19", '~');
    case Key::F9: return csi("20", '~');
    case Key::F10: return csi("21", '~');
    case Key::F11: return csi("23", '~');
    case Key::F12: return csi("24", '~');
    case Key::Tab: return mods.alt ? "" : mods.shift ? "\x1b[Z" : "\t";
    case Key::Backspace: return mods.alt ? "" : mods.control ? "\x08" : "\x7f";
    case Key::Enter: return mods.alt ? "" : "\r";
    case Key::Escape: return mods.alt ? "" : "\x1b";
    default: return "";
    }
}

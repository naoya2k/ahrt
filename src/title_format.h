// SPDX-License-Identifier: Apache-2.0
// title_format.h — ウィンドウのタイトルの組み立て(OSC 0 / 2 でアプリが付けたタイトルと、設定の形の文字列)
#pragma once
#include "unicode.h"
#include <string>
#include <utility>
#include <vector>

// アプリが付けたタイトルを、タイトルバーに出せる形にする: 制御文字を取り除き、kTitleMax 文字までで切る
constexpr size_t kTitleMax = 256;
inline std::wstring SanitizeTitle(const std::u32string& title) {
    std::wstring out;
    size_t count = 0;
    for(char32_t c : title) {
        if(c < 0x20 || c == 0x7f || (c >= 0x80 && c < 0xa0)) continue;
        if(c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) continue;
        if(++count > kTitleMax) break;
        wchar_t unit[2];
        out.append(unit, ToUtf16(c, unit));
    }
    return out;
}

// 形の文字列の {名前} を値に置き換える。知らない {名前} と、閉じていない { は、そのまま残す
inline std::wstring FormatTitle(const std::wstring& format,
                                const std::vector<std::pair<std::wstring, std::wstring>>& values) {
    std::wstring out;
    for(size_t i = 0; i < format.size();) {
        if(format[i] == L'{') {
            size_t close = format.find(L'}', i + 1);
            if(close != std::wstring::npos) {
                const std::wstring name = format.substr(i + 1, close - i - 1);
                bool found = false;
                for(const auto& [key, value] : values) {
                    if(key == name) {
                        out += value;
                        found = true;
                        break;
                    }
                }
                if(found) {
                    i = close + 1;
                    continue;
                }
            }
        }
        out += format[i++];
    }
    return out;
}

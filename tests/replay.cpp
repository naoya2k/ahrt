// SPDX-License-Identifier: Apache-2.0
// replay.cpp — AHRT_TRACE で記録した生バイトを、ウィンドウ無しで画面に流し込んで確認する
//
//   使い方: replay <trace> [止める位置の文字列] [表示する行数]
//     止める位置の文字列: そこまで流して画面を表示する(例: $'\x1b[?1049l')。省略時は最後まで
//   表示: 通常文字はそのまま、非ASCIIは # (全角の先頭は W)、後続セルは省略
//         各行の下に、fg==bg で見えないセルを ^ で示す
#include "../src/screen.h"
#include "../src/vt_parser.h"
#include <cstdio>
#include <fstream>
#include <iterator>

int main(int argc, char** argv) {
    if(argc < 2) {
        std::printf("usage: replay <trace> [stop-substring] [rows]\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if(argc >= 3 && argv[2][0]) {
        size_t pos = data.rfind(argv[2]);   // 最後の出現位置まで流す
        if(pos != std::string::npos) data.resize(pos);
        else std::printf("(stop string not found: 最後まで流します)\n");
    }
    int rows = argc >= 4 ? std::atoi(argv[3]) : kRows;

    TerminalScreen screen;
    VtParser parser(screen);
    Utf8Decoder utf8;

    if(argc >= 5 && std::string(argv[4]) == "t") {
        // 1シーケンス(または文字の連なり)ごとに流して、カーソル位置を表示する
        size_t i = 0;
        while(i < data.size()) {
            size_t j = i;
            if(data[i] == '\x1b' && i + 1 < data.size() && data[i + 1] == '[') {
                j = i + 2;
                while(j < data.size() && !(data[j] >= 0x40 && data[j] <= 0x7e)) ++j;
                ++j;
            } else if(data[i] == '\x1b') {
                j = i + 2;
            } else {
                while(j < data.size() && data[j] != '\x1b') ++j;
            }
            std::string token = data.substr(i, j - i);
            std::vector<char32_t> t;
            utf8.Feed(token, t);
            parser.Feed(t);
            std::string shown;
            for(unsigned char c : token) {
                if(c == 0x1b) shown += "<ESC>";
                else if(c >= 0x20 && c < 0x7f) shown += (char)c;
                else { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c); shown += b; }
            }
            std::printf("%-40.40s -> (%d,%d)\n", shown.c_str(), screen.CursorX(), screen.CursorY());
            i = j;
        }
        return 0;
    }

    std::vector<char32_t> text;
    utf8.Feed(data, text);
    parser.Feed(text);

    std::printf("cursor=(%d,%d)\n", screen.CursorX(), screen.CursorY());
    for(int y = 0; y < rows && y < kRows; ++y) {
        std::string line, marks;
        bool anyMark = false;
        for(int x = 0; x < kColumns; ++x) {
            const TerminalCell& c = screen.CellAt(x, y);
            if(c.width == 0) continue;
            char ch = c.ch < 0x80 ? (char)c.ch : (c.width == 2 ? 'W' : '#');
            bool invisible = c.ch != U' ' && c.fg == c.bg;
            line += ch;
            marks += invisible ? '^' : ' ';
            anyMark |= invisible;
            if(c.width == 2) { line += ' '; marks += ' '; }
        }
        while(!line.empty() && line.back() == ' ') line.pop_back();
        std::printf("%2d|%s\n", y, line.c_str());
        if(anyMark) std::printf("  |%s\n", marks.c_str());
    }
    return 0;
}

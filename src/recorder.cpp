// SPDX-License-Identifier: Apache-2.0
// recorder.cpp — 記録(recorder.h)
#include "recorder.h"
#include "unicode.h"

void Recorder::Start(FILE* out, int columns, int rows, long long unixTime, const std::string& snapshot) {
    Stop();
    if(!out) return;
    out_ = out;
    start_ = now();
    pending_.clear();
    fprintf(out_, "{\"version\": 2, \"width\": %d, \"height\": %d, \"timestamp\": %lld, "
                  "\"env\": {\"TERM\": \"xterm-256color\"}}\n",
            columns, rows, unixTime);
    if(!snapshot.empty()) Event("o", snapshot);
    fflush(out_);
}

void Recorder::Stop() {
    if(!out_) return;
    if(!pending_.empty()) Event("o", pending_);   // 切れたまま終わった UTF-8(U+FFFD になる)
    pending_.clear();
    fclose(out_);
    out_ = nullptr;
}

void Recorder::Output(const std::string& bytes) {
    if(!out_) return;
    std::string data = pending_ + bytes;
    size_t tail = IncompleteUtf8Tail(data);
    pending_ = data.substr(data.size() - tail);
    data.resize(data.size() - tail);
    if(!data.empty()) Event("o", data);
}

void Recorder::Resize(int columns, int rows) {
    if(!out_) return;
    Event("r", std::to_string(columns) + "x" + std::to_string(rows));
}

void Recorder::Mark(const std::string& data) {
    if(out_) Event("ahrt", data);
}

// 1 行に 1 つ書き、そのつどファイルへ出す(AHRT が落ちても、そこまでの記録は残る)
void Recorder::Event(const char* type, const std::string& data) {
    double t = std::chrono::duration<double>(now() - start_).count();
    std::string line = "[" + std::to_string(t) + ", \"" + type + "\", " + JsonString(data) + "]\n";
    fwrite(line.data(), 1, line.size(), out_);
    fflush(out_);
}

// UTF-8 の先頭のバイトから、その文字のバイト数(先頭でなければ 0)
static int Utf8Length(unsigned char c) {
    if(c < 0x80) return 1;
    if(c >= 0xC2 && c <= 0xDF) return 2;
    if(c >= 0xE0 && c <= 0xEF) return 3;
    if(c >= 0xF0 && c <= 0xF4) return 4;
    return 0;
}

size_t Recorder::IncompleteUtf8Tail(const std::string& bytes) {
    // 末尾から 3 バイトまでの中で、文字の先頭を探す。その文字が最後まで揃っていなければ、そこからが切れ端
    size_t n = bytes.size();
    for(size_t back = 1; back <= 3 && back <= n; ++back) {
        unsigned char c = (unsigned char)bytes[n - back];
        if((c & 0xC0) == 0x80) continue;   // 続きのバイト
        int len = Utf8Length(c);
        return (len > (int)back) ? back : 0;
    }
    return 0;
}

std::string Recorder::JsonString(const std::string& s) {
    std::string out = "\"";
    size_t i = 0;
    while(i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        int len = Utf8Length(c);
        bool ok = len > 0 && i + len <= s.size();
        for(int k = 1; ok && k < len; ++k) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
        if(ok && len == 3) {   // 長すぎる形と、サロゲートの範囲は正しくない
            unsigned char d = (unsigned char)s[i + 1];
            if((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0)) ok = false;
        } else if(ok && len == 4) {
            unsigned char d = (unsigned char)s[i + 1];
            if((c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90)) ok = false;
        }
        if(!ok) {
            out += "\\ufffd";
            ++i;
            continue;
        }
        if(len == 1) {
            switch(c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if(c < 0x20 || c == 0x7f) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
            }
        } else {
            out.append(s, i, len);
        }
        i += len;
    }
    return out + "\"";
}

static void AppendColor(std::string& s, const char* kind, Color c) {
    s += ";";
    s += kind;
    s += ";2;" + std::to_string(RedOf(c)) + ";" + std::to_string(GreenOf(c)) + ";" + std::to_string(BlueOf(c));
}

// セルの見た目を SGR にする(いつも 0 から組み立てる)
static std::string CellSgr(const TerminalCell& c) {
    std::string s = "\x1b[0";
    if(c.bold) s += ";1";
    if(c.italic) s += ";3";
    if(c.underline == kUnderlineSingle) s += ";4";
    else if(c.underline != kUnderlineNone) s += ";4:" + std::to_string(c.underline);
    if(c.fg != kDefaultFg) AppendColor(s, "38", c.fg);
    if(c.bg != kDefaultBg) AppendColor(s, "48", c.bg);
    if(c.underline != kUnderlineNone && c.underlineColored) AppendColor(s, "58", c.underlineColor);
    return s + "m";
}

static bool SameLook(const TerminalCell& a, const TerminalCell& b) {
    return a.fg == b.fg && a.bg == b.bg && a.bold == b.bold && a.italic == b.italic && a.underline == b.underline &&
           a.underlineColored == b.underlineColored && (!a.underlineColored || a.underlineColor == b.underlineColor);
}

std::string Recorder::Snapshot(const TerminalScreen& screen) {
    std::string s;
    if(screen.AlternateScreen()) s += "\x1b[?1049h";
    s += "\x1b[0m\x1b[H\x1b[2J";
    const int cols = screen.Columns(), rows = screen.Rows();
    const TerminalCell blank{};
    for(int y = 0; y < rows; ++y) {
        // 行の終わりの、何もない(既定の背景の空白の)セルは書かない
        int end = cols;
        while(end > 0) {
            const TerminalCell& c = screen.CellAt(end - 1, y + screen.ViewOffset());
            if(c.width == 0 || c.ch != U' ' || !SameLook(c, blank)) break;
            --end;
        }
        if(end == 0) continue;
        s += "\x1b[" + std::to_string(y + 1) + "H";
        const TerminalCell* last = nullptr;
        for(int x = 0; x < end; ++x) {
            const TerminalCell& c = screen.CellAt(x, y + screen.ViewOffset());
            if(c.width == 0) continue;   // 全角の後続
            if(!last || !SameLook(c, *last)) s += CellSgr(c);
            last = &c;
            s += ToUtf8(c.ch);
        }
        s += "\x1b[0m";
    }
    s += "\x1b[" + std::to_string(screen.CursorY() + 1) + ";" + std::to_string(screen.CursorX() + 1) + "H";
    if(!screen.CursorVisible()) s += "\x1b[?25l";
    return s;
}

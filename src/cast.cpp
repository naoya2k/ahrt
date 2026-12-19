// SPDX-License-Identifier: Apache-2.0
// cast.cpp — 記録の読み込み(cast.h)
#include "cast.h"
#include "unicode.h"
#include <cstdlib>

static void SkipSpaces(const std::string& s, size_t& pos) {
    while(pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) ++pos;
}

static int HexValue(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool ReadHex4(const std::string& s, size_t pos, unsigned& value) {
    if(pos + 4 > s.size()) return false;
    value = 0;
    for(int i = 0; i < 4; ++i) {
        int h = HexValue(s[pos + i]);
        if(h < 0) return false;
        value = value * 16 + (unsigned)h;
    }
    return true;
}

bool ParseJsonString(const std::string& s, size_t& pos, std::string& out) {
    out.clear();
    if(pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    while(pos < s.size()) {
        char c = s[pos++];
        if(c == '"') return true;
        if(c != '\\') {
            out += c;
            continue;
        }
        if(pos >= s.size()) return false;
        char e = s[pos++];
        switch(e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
            unsigned cp;
            if(!ReadHex4(s, pos, cp)) return false;
            pos += 4;
            // サロゲートの組は 1 文字に。組になっていなければ U+FFFD
            if(cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned low;
                if(pos + 6 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u' && ReadHex4(s, pos + 2, low) &&
                   low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    pos += 6;
                } else {
                    cp = 0xFFFD;
                }
            } else if(cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            out += ToUtf8((char32_t)cp);
            break;
        }
        default: return false;
        }
    }
    return false;   // 閉じる " が無い
}

// 見出しの JSON から、"key": の後の整数を読む(無ければ fallback)
static long long HeaderNumber(const std::string& header, const char* key, long long fallback) {
    std::string quoted = std::string("\"") + key + "\"";
    size_t at = header.find(quoted);
    if(at == std::string::npos) return fallback;
    at += quoted.size();
    SkipSpaces(header, at);
    if(at >= header.size() || header[at] != ':') return fallback;
    ++at;
    SkipSpaces(header, at);
    char* end = nullptr;
    long long v = std::strtoll(header.c_str() + at, &end, 10);
    return end == header.c_str() + at ? fallback : v;
}

// 1 行の出来事 [時刻, "種類", "中身"] を読む
static bool ParseEvent(const std::string& line, CastEvent& event) {
    size_t pos = 0;
    SkipSpaces(line, pos);
    if(pos >= line.size() || line[pos] != '[') return false;
    ++pos;
    SkipSpaces(line, pos);
    char* end = nullptr;
    event.time = std::strtod(line.c_str() + pos, &end);
    // 無限大や途方もない時刻(30 年より先)は捨てる(長さの計算や、書き出すフレームの数があふれないように)
    if(end == line.c_str() + pos || !(event.time >= 0 && event.time < 1e9)) return false;
    pos = end - line.c_str();
    SkipSpaces(line, pos);
    if(pos >= line.size() || line[pos] != ',') return false;
    ++pos;
    SkipSpaces(line, pos);
    if(!ParseJsonString(line, pos, event.type)) return false;
    SkipSpaces(line, pos);
    if(pos >= line.size() || line[pos] != ',') return false;
    ++pos;
    SkipSpaces(line, pos);
    if(!ParseJsonString(line, pos, event.data)) return false;
    SkipSpaces(line, pos);
    return pos < line.size() && line[pos] == ']';
}

bool ParseCast(const std::string& text, Cast& out, std::string& error) {
    out = Cast{};
    size_t pos = 0;
    bool haveHeader = false;
    while(pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if(eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        size_t first = 0;
        SkipSpaces(line, first);
        if(first >= line.size()) continue;   // 空の行
        if(!haveHeader) {
            if(line[first] != '{') {
                error = "the first line is not an asciicast header";
                return false;
            }
            long long version = HeaderNumber(line, "version", 0);
            if(version != 2) {
                error = "only asciicast version 2 is supported (this file is version " + std::to_string(version) + ")";
                return false;
            }
            out.width = (int)HeaderNumber(line, "width", 80);
            out.height = (int)HeaderNumber(line, "height", 24);
            if(out.width < 1 || out.width > 1000 || out.height < 1 || out.height > 1000) {
                error = "the terminal size in the header is out of range";
                return false;
            }
            haveHeader = true;
            continue;
        }
        CastEvent event;
        if(!ParseEvent(line, event)) continue;
        if(!out.events.empty() && event.time < out.events.back().time) event.time = out.events.back().time;
        out.events.push_back(std::move(event));
    }
    if(!haveHeader) {
        error = "the file is empty";
        return false;
    }
    return true;
}

WidthRule CastWidthRule(const Cast& cast) {
    WidthRule rule = WidthRule::Unicode;
    for(const CastEvent& e : cast.events) {
        if(e.type != "ahrt") continue;
        if(e.data == "widths conpty") return WidthRule::ConPty;
        if(e.data == "widths unicode") return WidthRule::Unicode;
        if(e.data.rfind("cell ", 0) == 0) rule = WidthRule::ConPty;
    }
    return rule;
}

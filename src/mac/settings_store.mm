// SPDX-License-Identifier: Apache-2.0
// settings_store.mm — 設定の保存と読み込み(~/Library/Application Support/ahrt/settings.ini)と、macOS での既定のシェル。
// ファイルの形は Windows 版(win32/settings_store.cpp。GetPrivateProfileString の ini)と同じ。
// 書くときは、知らないキーや節(手で書いた [tuning] など)をそのまま残し、[settings] の値だけを書き換える
#import <Foundation/Foundation.h>
#include "../settings.h"
#include "renderer.h"
#include <fstream>
#include <map>
#include <pwd.h>
#include <sstream>
#include <unistd.h>

// 利用者のログインシェル(無ければ zsh)
const wchar_t* AppSettings::DefaultShell() {
    static const std::wstring shell = [] {
        std::string s = "/bin/zsh";
        if(passwd* pw = getpwuid(getuid()); pw && pw->pw_shell && *pw->pw_shell) s = pw->pw_shell;
        return std::wstring(s.begin(), s.end());
    }();
    return shell.c_str();
}

const wchar_t* AppSettings::DefaultFont() { return MetalRenderer::DefaultNarrowFont(); }
const wchar_t* AppSettings::DefaultWideFont() { return MetalRenderer::DefaultWideFont(); }

static std::string ToUtf8(const std::wstring& s) {
    std::string out;
    for(wchar_t c : s) out += ToUtf8((char32_t)c);
    return out;
}
static std::wstring FromUtf8(const std::string& s) {
    Utf8Decoder d;
    std::vector<char32_t> cps;
    d.Feed(s, cps);
    return std::wstring(cps.begin(), cps.end());
}

// 保存先(--settings で渡されたら、そのファイル)
static std::string FilePath(bool create) {
    if(!AppSettings::filePath.empty()) return ToUtf8(AppSettings::filePath);
    NSArray* dirs = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    if(dirs.count == 0) return "";
    NSString* dir = [dirs[0] stringByAppendingPathComponent:@"ahrt"];
    if(create) [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil
                                                             error:nil];
    return std::string([[dir stringByAppendingPathComponent:@"settings.ini"] UTF8String]);
}

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// ini の中身: 節ごとに、キー(小文字にしない。Windows も大文字・小文字を区別せずに探すので、比べるときに合わせる)と値
struct Ini {
    std::vector<std::string> lines;
    bool Read(const std::string& path) {
        std::ifstream in(path);
        if(!in) return false;
        std::string line;
        while(std::getline(in, line)) {
            if(!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
        return true;
    }
    static bool SameKey(const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower((unsigned char)x) == std::tolower((unsigned char)y);
               });
    }
    // 節の中の (キー, 値) を並べる
    std::vector<std::pair<std::string, std::string>> Section(const std::string& name) const {
        std::vector<std::pair<std::string, std::string>> out;
        bool in = false;
        for(const std::string& raw : lines) {
            std::string line = Trim(raw);
            if(line.empty() || line[0] == ';' || line[0] == '#') continue;
            if(line[0] == '[') {
                size_t close = line.find(']');
                in = close != std::string::npos && SameKey(Trim(line.substr(1, close - 1)), name);
                continue;
            }
            if(!in) continue;
            size_t eq = line.find('=');
            if(eq == std::string::npos) continue;
            std::string value = Trim(line.substr(eq + 1));
            if(value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
            out.emplace_back(Trim(line.substr(0, eq)), value);
        }
        return out;
    }
    void Set(const std::string& section, const std::string& key, const std::string& value) {
        bool in = false;
        size_t end = std::string::npos;   // 節の最後の行の次
        for(size_t i = 0; i < lines.size(); ++i) {
            std::string line = Trim(lines[i]);
            if(!line.empty() && line[0] == '[') {
                size_t close = line.find(']');
                in = close != std::string::npos && SameKey(Trim(line.substr(1, close - 1)), section);
                if(in) end = i + 1;
                continue;
            }
            if(!in) continue;
            if(!line.empty() && line[0] != ';' && line[0] != '#') end = i + 1;
            size_t eq = line.find('=');
            if(eq != std::string::npos && SameKey(Trim(line.substr(0, eq)), key)) {
                lines[i] = key + "=" + value;
                return;
            }
        }
        if(end == std::string::npos) {
            if(!lines.empty() && !Trim(lines.back()).empty()) lines.push_back("");
            lines.push_back("[" + section + "]");
            end = lines.size();
        }
        lines.insert(lines.begin() + (long)end, key + "=" + value);
    }
    bool Write(const std::string& path) const {
        std::ofstream out(path, std::ios::trunc);
        if(!out) return false;
        for(const std::string& line : lines) out << line << "\n";
        return (bool)out;
    }
};

static void ReadTuning(const Ini& ini, const char* section, std::map<std::string, float>& out,
                       std::vector<std::string>& unknown) {
    out.clear();
    for(const auto& [key, text] : ini.Section(section)) {
        char* end = nullptr;
        float value = std::strtof(text.c_str(), &end);
        if(end == text.c_str()) continue;
        bool known = false;
        for(const TuningEntry& e : TuningEntries()) if(key == e.key) { known = true; break; }
        if(known) out[key] = value;
        else unknown.push_back(key);
    }
}

void AppSettings::Load() {
    if(!useFile) return;
    std::string path = FilePath(false);
    Ini ini;
    if(path.empty() || !ini.Read(path)) return;
    std::map<std::string, std::string> values;
    for(auto& [k, v] : ini.Section("settings")) {
        std::string lower = k;
        for(char& c : lower) c = (char)std::tolower((unsigned char)c);
        values[lower] = v;
    }
    auto text = [&](const char* key, std::wstring& target) {
        std::string lower = key;
        for(char& c : lower) c = (char)std::tolower((unsigned char)c);
        auto it = values.find(lower);
        if(it != values.end()) target = FromUtf8(it->second);
    };
    auto number = [&](const char* key, int fallback) {
        std::wstring s;
        text(key, s);
        if(s.empty()) return fallback;
        return (int)std::wcstol(s.c_str(), nullptr, 10);
    };
    toneBrightness = number("toneBrightness", toneBrightness);
    sparkBrightness = number("sparkBrightness", sparkBrightness);
    sparkFlash = number("sparkFlash", sparkFlash);
    appearStrength = number("appearStrength", appearStrength);
    flareStrength = number("flareStrength", flareStrength);
    cursorBrightness = number("cursorBrightness", cursorBrightness);
    exposureStrength = number("exposureStrength", exposureStrength);
    brightenStrength = number("brightenStrength", brightenStrength);
    animationSpeed = number("animationSpeed", animationSpeed);
    slowSpeed = number("slowSpeed", slowSpeed);
    slowKey = (SlowKey)number("slowKey", (int)slowKey);
    anyKeySlow = number("anyKeySlow", anyKeySlow) != 0;
    enterSlow = number("enterSlow", enterSlow) != 0;
    horizontalScroll = number("horizontalScroll", horizontalScroll) != 0;
    sparksEnabled = number("sparksEnabled", sparksEnabled) != 0;
    flareEnabled = number("flareEnabled", flareEnabled) != 0;
    bellShock = number("bellShock", bellShock) != 0;
    appearEnabled = number("appearEnabled", appearEnabled) != 0;
    typedRainbow = number("typedRainbow", typedRainbow) != 0;
    modifyOtherKeys = number("modifyOtherKeys", modifyOtherKeys) != 0;
    ligatures = number("ligatures", ligatures) != 0;
    clipboardWrite = number("clipboardWrite", clipboardWrite) != 0;
    optionMeta = (OptionMeta)number("optionMeta", (int)optionMeta);
    yenAsBackslash = number("yenAsBackslash", yenAsBackslash) != 0;
    confirmClose = number("confirmClose", confirmClose) != 0;
    linearLight = number("linearLight", linearLight) != 0;
    boldStyle = (BoldStyle)number("boldStyle", (int)boldStyle);
    text("shell", shell);
    text("keywords", keywords);
    fontSize = number("fontSize", fontSize);
    lineGap = number("lineGap", lineGap);
    text("fontName", fontName);
    text("wideFontName", wideFontName);
    columns = number("columns", columns);
    rows = number("rows", rows);
    language = number("language", language);
    text("titleFormat", titleFormat);
    text("titleFormatEmpty", titleFormatEmpty);
    tuning = TuningValues{};
    ReadTuning(ini, "tuning", tuning.common, tuning.unknown);
    ReadTuning(ini, "tuning.linear", tuning.linear, tuning.unknown);
    ReadTuning(ini, "tuning.srgb", tuning.srgb, tuning.unknown);
    Clamp();
}

void AppSettings::Save() const {
    if(!useFile) return;
    std::string path = FilePath(true);
    if(path.empty()) return;
    Ini ini;
    ini.Read(path);
    auto write = [&](const char* key, int value) { ini.Set("settings", key, std::to_string(value)); };
    auto text = [&](const char* key, const std::wstring& value) { ini.Set("settings", key, ToUtf8(value)); };
    write("toneBrightness", toneBrightness);
    write("sparkBrightness", sparkBrightness);
    write("sparkFlash", sparkFlash);
    write("appearStrength", appearStrength);
    write("flareStrength", flareStrength);
    write("cursorBrightness", cursorBrightness);
    write("exposureStrength", exposureStrength);
    write("brightenStrength", brightenStrength);
    write("animationSpeed", animationSpeed);
    write("slowSpeed", slowSpeed);
    write("slowKey", (int)slowKey);
    write("anyKeySlow", anyKeySlow ? 1 : 0);
    write("enterSlow", enterSlow ? 1 : 0);
    write("horizontalScroll", horizontalScroll ? 1 : 0);
    write("sparksEnabled", sparksEnabled ? 1 : 0);
    write("flareEnabled", flareEnabled ? 1 : 0);
    write("bellShock", bellShock ? 1 : 0);
    write("appearEnabled", appearEnabled ? 1 : 0);
    write("typedRainbow", typedRainbow ? 1 : 0);
    write("modifyOtherKeys", modifyOtherKeys ? 1 : 0);
    write("ligatures", ligatures ? 1 : 0);
    write("clipboardWrite", clipboardWrite ? 1 : 0);
    write("optionMeta", (int)optionMeta);
    write("yenAsBackslash", yenAsBackslash ? 1 : 0);
    write("confirmClose", confirmClose ? 1 : 0);
    write("linearLight", linearLight ? 1 : 0);
    write("boldStyle", (int)boldStyle);
    text("shell", shell);
    write("fontSize", fontSize);
    write("lineGap", lineGap);
    text("fontName", fontName);
    text("wideFontName", wideFontName);
    write("columns", columns);
    write("rows", rows);
    write("language", language);
    text("titleFormat", L"\"" + titleFormat + L"\"");
    text("titleFormatEmpty", L"\"" + titleFormatEmpty + L"\"");
    ini.Write(path);
}

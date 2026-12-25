// SPDX-License-Identifier: Apache-2.0
// settings_store.cpp — 設定の保存と読み込み(%APPDATA%\ahrt\settings.ini)と、Windows での既定のシェル
#include "win32.h"
#include "../settings.h"

extern const wchar_t* const kCygwinBash =LR"(C:\cygwin64\bin\bash.exe --login -i)";

// Cygwin の bash があれば bash、無ければ PowerShell(どの Windows にもある)。
// ダウンロードして試す人の多くは Cygwin を入れていないので、何もしなくても起動できるようにする
const wchar_t* AppSettings::DefaultShell() {
    if(GetFileAttributesW(LR"(C:\cygwin64\bin\bash.exe)") != INVALID_FILE_ATTRIBUTES) return kCygwinBash;
    return L"powershell.exe -NoLogo";
}

// 関数の中の static にする: main.cpp の g(AppSettings を持つ)の初期化からも呼ばれ、
// 別のファイルの変数どうしは、どちらが先に初期化されるか決まっていないため
static const CellMetrics& DefaultCell() {
    static const CellMetrics cell;
    return cell;
}
const wchar_t* AppSettings::DefaultFont() { return DefaultCell().narrowFont.c_str(); }
const wchar_t* AppSettings::DefaultWideFont() { return DefaultCell().wideFont.c_str(); }

// 保存先: %APPDATA%\ahrt\settings.ini(フォルダが無ければ作る)。--settings で渡されたら、そのファイル
static std::wstring FilePath(bool create) {
    if(!AppSettings::filePath.empty()) return AppSettings::filePath;
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
    if(n == 0 || n >= MAX_PATH) return L"";
    std::wstring dir = std::wstring(base) + L"\\ahrt";
    std::wstring path = dir + L"\\settings.ini";
    // 旧名(vtterm)の設定があり、新しい場所にまだ無ければ写して引き継ぐ(古いほうは残す)
    std::wstring old = std::wstring(base) + L"\\vtterm\\settings.ini";
    if(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
       GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(dir.c_str(), nullptr);
        CopyFileW(old.c_str(), path.c_str(), TRUE);
    }
    if(create) CreateDirectoryW(dir.c_str(), nullptr);
    return path;
}

// [tuning] の節を読む(キー=値 の並び)。表に無いキーは unknown に入れる。読めない値は飛ばす
static void ReadTuningSection(const std::wstring& path, const wchar_t* section, std::map<std::string, float>& out,
                              std::vector<std::string>& unknown) {
    out.clear();
    std::vector<wchar_t> buffer(32768);
    DWORD n = GetPrivateProfileSectionW(section, buffer.data(), (DWORD)buffer.size(), path.c_str());
    for(const wchar_t* p = buffer.data(); p < buffer.data() + n && *p; p += wcslen(p) + 1) {
        std::wstring line = p;
        size_t eq = line.find(L'=');
        if(eq == std::wstring::npos) continue;
        std::string key;
        for(size_t i = 0; i < eq; ++i)
            if(line[i] != L' ' && line[i] != L'\t' && line[i] < 0x80) key += (char)line[i];
        const wchar_t* text = line.c_str() + eq + 1;
        wchar_t* end = nullptr;
        float value = wcstof(text, &end);
        if(end == text) continue;
        bool known = false;
        for(const TuningEntry& e : TuningEntries()) if(key == e.key) { known = true; break; }
        if(known) out[key] = value;
        else unknown.push_back(key);
    }
}

void AppSettings::Load() {
    if(!useFile) return;
    std::wstring path = FilePath(false);
    if(path.empty()) return;
    auto read = [&](const wchar_t* key, int fallback) {
        return (int)GetPrivateProfileIntW(L"settings", key, fallback, path.c_str());
    };
    toneBrightness = read(L"toneBrightness", toneBrightness);
    sparkBrightness = read(L"sparkBrightness", sparkBrightness);
    sparkFlash = read(L"sparkFlash", sparkFlash);
    appearStrength = read(L"appearStrength", appearStrength);
    flareStrength = read(L"flareStrength", flareStrength);
    cursorBrightness = read(L"cursorBrightness", cursorBrightness);
    exposureStrength = read(L"exposureStrength", exposureStrength);
    brightenStrength = read(L"brightenStrength", brightenStrength);
    animationSpeed = read(L"animationSpeed", animationSpeed);
    slowSpeed = read(L"slowSpeed", slowSpeed);
    slowKey = (SlowKey)read(L"slowKey", (int)slowKey);
    anyKeySlow = read(L"anyKeySlow", anyKeySlow) != 0;
    enterSlow = read(L"enterSlow", enterSlow) != 0;
    horizontalScroll = read(L"horizontalScroll", horizontalScroll) != 0;
    sparksEnabled = read(L"sparksEnabled", sparksEnabled) != 0;
    flareEnabled = read(L"flareEnabled", flareEnabled) != 0;
    bellShock = read(L"bellShock", bellShock) != 0;
    appearEnabled = read(L"appearEnabled", appearEnabled) != 0;
    typedRainbow = read(L"typedRainbow", typedRainbow) != 0;
    modifyOtherKeys = read(L"modifyOtherKeys", modifyOtherKeys) != 0;
    ligatures = read(L"ligatures", ligatures) != 0;
    clipboardWrite = read(L"clipboardWrite", clipboardWrite) != 0;
    confirmClose = read(L"confirmClose", confirmClose) != 0;
    linearLight = read(L"linearLight", linearLight) != 0;
    boldStyle = (BoldStyle)read(L"boldStyle", (int)boldStyle);
    wchar_t text[1024];
    GetPrivateProfileStringW(L"settings", L"shell", shell.c_str(), text, (DWORD)std::size(text), path.c_str());
    shell = text;
    {   // 追加のキーワード。長く書けるように、大きな入れ物で読む(Save では書かない)
        std::vector<wchar_t> list(32768);
        GetPrivateProfileStringW(L"settings", L"keywords", L"", list.data(), (DWORD)list.size(), path.c_str());
        keywords = list.data();
    }
    fontSize = read(L"fontSize", fontSize);
    lineGap = read(L"lineGap", lineGap);
    GetPrivateProfileStringW(L"settings", L"fontName", fontName.c_str(), text, (DWORD)std::size(text), path.c_str());
    fontName = text;
    GetPrivateProfileStringW(L"settings", L"wideFontName", wideFontName.c_str(), text, (DWORD)std::size(text),
                             path.c_str());
    wideFontName = text;
    columns = read(L"columns", columns);
    rows = read(L"rows", rows);
    language = read(L"language", language);
    GetPrivateProfileStringW(L"settings", L"titleFormat", titleFormat.c_str(), text, (DWORD)std::size(text), path.c_str());
    titleFormat = text;
    GetPrivateProfileStringW(L"settings", L"titleFormatEmpty", titleFormatEmpty.c_str(), text, (DWORD)std::size(text),
                             path.c_str());
    titleFormatEmpty = text;
    tuning = TuningValues{};
    ReadTuningSection(path, L"tuning", tuning.common, tuning.unknown);
    ReadTuningSection(path, L"tuning.linear", tuning.linear, tuning.unknown);
    ReadTuningSection(path, L"tuning.srgb", tuning.srgb, tuning.unknown);
    Clamp();
}

void AppSettings::Save() const {
    if(!useFile) return;
    std::wstring path = FilePath(true);
    if(path.empty()) return;
    auto write = [&](const wchar_t* key, int value) {
        WritePrivateProfileStringW(L"settings", key, std::to_wstring(value).c_str(), path.c_str());
    };
    write(L"toneBrightness", toneBrightness);
    write(L"sparkBrightness", sparkBrightness);
    write(L"sparkFlash", sparkFlash);
    write(L"appearStrength", appearStrength);
    write(L"flareStrength", flareStrength);
    write(L"cursorBrightness", cursorBrightness);
    write(L"exposureStrength", exposureStrength);
    write(L"brightenStrength", brightenStrength);
    write(L"animationSpeed", animationSpeed);
    write(L"slowSpeed", slowSpeed);
    write(L"slowKey", (int)slowKey);
    write(L"anyKeySlow", anyKeySlow ? 1 : 0);
    write(L"enterSlow", enterSlow ? 1 : 0);
    write(L"horizontalScroll", horizontalScroll ? 1 : 0);
    write(L"sparksEnabled", sparksEnabled ? 1 : 0);
    write(L"flareEnabled", flareEnabled ? 1 : 0);
    write(L"bellShock", bellShock ? 1 : 0);
    write(L"appearEnabled", appearEnabled ? 1 : 0);
    write(L"typedRainbow", typedRainbow ? 1 : 0);
    write(L"modifyOtherKeys", modifyOtherKeys ? 1 : 0);
    write(L"ligatures", ligatures ? 1 : 0);
    write(L"clipboardWrite", clipboardWrite ? 1 : 0);
    write(L"confirmClose", confirmClose ? 1 : 0);
    write(L"linearLight", linearLight ? 1 : 0);
    write(L"boldStyle", (int)boldStyle);
    WritePrivateProfileStringW(L"settings", L"shell", shell.c_str(), path.c_str());
    write(L"fontSize", fontSize);
    write(L"lineGap", lineGap);
    WritePrivateProfileStringW(L"settings", L"fontName", fontName.c_str(), path.c_str());
    WritePrivateProfileStringW(L"settings", L"wideFontName", wideFontName.c_str(), path.c_str());
    write(L"columns", columns);
    write(L"rows", rows);
    write(L"language", language);
    // 前後の空白が消えないように、引用符で囲んで書く(読むときに外れる)
    WritePrivateProfileStringW(L"settings", L"titleFormat", (L"\"" + titleFormat + L"\"").c_str(), path.c_str());
    WritePrivateProfileStringW(L"settings", L"titleFormatEmpty", (L"\"" + titleFormatEmpty + L"\"").c_str(),
                               path.c_str());
}

// SPDX-License-Identifier: Apache-2.0
// settings.h — 利用者が設定画面で変える値と、その保存(%APPDATA%\ahrt\settings.ini)
#pragma once
#include "common.h"

// アニメーションをゆっくりにするキー(押している間だけ遅くなる)
enum class SlowKey { RightCtrl = 0, LeftCtrl = 1, None = 2 };

// 値はすべて整数の百分率(設定画面のつまみの位置そのまま)
struct AppSettings {
    int sparkFlash = 100;         // 花火が出た瞬間の白い玉の明るさ(0〜400%。最初の版の 1/16)
    int flareStrength = 100;      // レンズフレアの強さ(0〜400%。100% が最初の版の強さ)
    int cursorBrightness = 100;   // カーソルの明るさ(50〜400%。100% を超えるとブルームで光る)
    int exposureStrength = 100;   // 目の慣れ(明るい効果が出ている間、全体を暗くする強さ。0〜400%、0 で無効)
    int brightenStrength = 100;   // 全体が暗いときに明るくする強さ(0〜400%、0 で無効)
    int animationSpeed = 100;     // アニメーションの速さ(20〜300%)
    int slowSpeed = 20;           // ゆっくりにするキーを押している間の速さ(10〜100%)
    SlowKey slowKey = SlowKey::RightCtrl;
    bool anyKeySlow = false;      // どのキーでも、押している間は kAnyKeySpeed の速さにする
    bool enterSlow = false;       // Enter を押した直後の kEnterSlowSeconds 秒は kEnterSlowSpeed の速さにする
    // 起動するシェル(コマンドライン。PATH から探す)。変えたら次に起動したときから使う
    std::wstring shell = kDefaultShell;
    // フォント。変えるとその場で描き直し、桁数・行数はそのままでウィンドウの大きさを変える
    std::wstring fontName = CellMetrics{}.narrowFont;       // 半角(等幅)
    std::wstring wideFontName = CellMetrics{}.wideFont;     // 全角(日本語)
    int fontSize = CellMetrics{}.fontHeight;                // 文字の高さ(px。アセント + ディセント)
    int lineGap = CellMetrics{}.height - CellMetrics{}.fontHeight;   // 行間(px)。セルの高さ = 文字の高さ + 行間
    // 起動したときのウィンドウの大きさ(桁数・行数)
    int columns = kColumns;
    int rows = kRows;

    bool operator==(const AppSettings&) const = default;

    static constexpr const wchar_t* kDefaultShell = LR"(C:\cygwin64\bin\bash.exe --login -i)";

    static constexpr float kAnyKeySpeed = 0.5f;
    static constexpr float kEnterSlowSpeed = 0.1f;
    static constexpr float kEnterSlowSeconds = 1.0f / 15.0f;

    static constexpr int kSparkFlashMin = 0, kSparkFlashMax = 400;
    static constexpr int kFlareMin = 0, kFlareMax = 400;
    static constexpr int kCursorMin = 50, kCursorMax = 400;
    static constexpr int kExposureMin = 0, kExposureMax = 400;
    static constexpr int kSpeedMin = 20, kSpeedMax = 300;
    static constexpr int kSlowMin = 10, kSlowMax = 100;
    static constexpr int kFontSizeMin = 10, kFontSizeMax = 48;
    static constexpr int kLineGapMin = 0, kLineGapMax = 16;
    static constexpr int kColumnsMin = 20, kColumnsMax = 500;   // 最小はウィンドウのリサイズと同じ
    static constexpr int kRowsMin = 5, kRowsMax = 200;
    // つまみの刻み: 明るさは 25%、速さは 10%(100% に戻しやすいように、値は刻みの倍数にそろえる)
    static constexpr int kBrightnessStep = 25, kSpeedStep = 10;

    void Clamp() {
        sparkFlash = std::clamp(sparkFlash, kSparkFlashMin, kSparkFlashMax);
        flareStrength = std::clamp(flareStrength, kFlareMin, kFlareMax);
        cursorBrightness = std::clamp(cursorBrightness, kCursorMin, kCursorMax);
        exposureStrength = std::clamp(exposureStrength, kExposureMin, kExposureMax);
        brightenStrength = std::clamp(brightenStrength, kExposureMin, kExposureMax);
        animationSpeed = std::clamp(animationSpeed, kSpeedMin, kSpeedMax);
        slowSpeed = std::clamp(slowSpeed, kSlowMin, kSlowMax);
        if((int)slowKey < 0 || (int)slowKey > 2) slowKey = SlowKey::RightCtrl;
        if(shell.find_first_not_of(L" \t") == std::wstring::npos) shell = kDefaultShell;
        fontSize = std::clamp(fontSize, kFontSizeMin, kFontSizeMax);
        lineGap = std::clamp(lineGap, kLineGapMin, kLineGapMax);
        if(fontName.empty()) fontName = CellMetrics{}.narrowFont;
        if(wideFontName.empty()) wideFontName = CellMetrics{}.wideFont;
        columns = std::clamp(columns, kColumnsMin, kColumnsMax);
        rows = std::clamp(rows, kRowsMin, kRowsMax);
    }

    // 保存先: %APPDATA%\ahrt\settings.ini(フォルダが無ければ作る)
    static std::wstring FilePath(bool create) {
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

    void Load() {
        std::wstring path = FilePath(false);
        if(path.empty()) return;
        auto read = [&](const wchar_t* key, int fallback) {
            return (int)GetPrivateProfileIntW(L"settings", key, fallback, path.c_str());
        };
        sparkFlash = read(L"sparkFlash", sparkFlash);
        flareStrength = read(L"flareStrength", flareStrength);
        cursorBrightness = read(L"cursorBrightness", cursorBrightness);
        exposureStrength = read(L"exposureStrength", exposureStrength);
        brightenStrength = read(L"brightenStrength", brightenStrength);
        animationSpeed = read(L"animationSpeed", animationSpeed);
        slowSpeed = read(L"slowSpeed", slowSpeed);
        slowKey = (SlowKey)read(L"slowKey", (int)slowKey);
        anyKeySlow = read(L"anyKeySlow", anyKeySlow) != 0;
        enterSlow = read(L"enterSlow", enterSlow) != 0;
        wchar_t text[1024];
        GetPrivateProfileStringW(L"settings", L"shell", shell.c_str(), text, (DWORD)std::size(text), path.c_str());
        shell = text;
        fontSize = read(L"fontSize", fontSize);
        lineGap = read(L"lineGap", lineGap);
        GetPrivateProfileStringW(L"settings", L"fontName", fontName.c_str(), text, (DWORD)std::size(text), path.c_str());
        fontName = text;
        GetPrivateProfileStringW(L"settings", L"wideFontName", wideFontName.c_str(), text, (DWORD)std::size(text),
                                 path.c_str());
        wideFontName = text;
        columns = read(L"columns", columns);
        rows = read(L"rows", rows);
        Clamp();
    }

    void Save() const {
        std::wstring path = FilePath(true);
        if(path.empty()) return;
        auto write = [&](const wchar_t* key, int value) {
            WritePrivateProfileStringW(L"settings", key, std::to_wstring(value).c_str(), path.c_str());
        };
        write(L"sparkFlash", sparkFlash);
        write(L"flareStrength", flareStrength);
        write(L"cursorBrightness", cursorBrightness);
        write(L"exposureStrength", exposureStrength);
        write(L"brightenStrength", brightenStrength);
        write(L"animationSpeed", animationSpeed);
        write(L"slowSpeed", slowSpeed);
        write(L"slowKey", (int)slowKey);
        write(L"anyKeySlow", anyKeySlow ? 1 : 0);
        write(L"enterSlow", enterSlow ? 1 : 0);
        WritePrivateProfileStringW(L"settings", L"shell", shell.c_str(), path.c_str());
        write(L"fontSize", fontSize);
        write(L"lineGap", lineGap);
        WritePrivateProfileStringW(L"settings", L"fontName", fontName.c_str(), path.c_str());
        WritePrivateProfileStringW(L"settings", L"wideFontName", wideFontName.c_str(), path.c_str());
        write(L"columns", columns);
        write(L"rows", rows);
    }

    // どれかのキーがいま押されているか(マウスのボタンは数えない)
    static bool AnyKeyDown() {
        BYTE keys[256];
        if(!GetKeyboardState(keys)) return false;
        for(int vk = 0; vk < 256; ++vk) {
            if(vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2)
                continue;
            if(keys[vk] & 0x80) return true;
        }
        return false;
    }

    // ゆっくりにするキーがいま押されているか(メッセージで届いたキーの状態で見る)
    bool SlowKeyDown() const {
        if(slowKey == SlowKey::RightCtrl) return (GetKeyState(VK_RCONTROL) & 0x8000) != 0;
        if(slowKey == SlowKey::LeftCtrl) return (GetKeyState(VK_LCONTROL) & 0x8000) != 0;
        return false;
    }
};

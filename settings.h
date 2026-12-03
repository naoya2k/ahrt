// settings.h — 利用者が設定画面で変える値と、その保存(%APPDATA%\vtterm\settings.ini)
#pragma once
#include "common.h"

// アニメーションをゆっくりにするキー(押している間だけ遅くなる)
enum class SlowKey { RightCtrl = 0, LeftCtrl = 1, None = 2 };

// 値はすべて整数の百分率(設定画面のつまみの位置そのまま)
struct AppSettings {
    int sparkFlash = 100;         // 花火が出た瞬間の白い玉の明るさ(0〜400%。最初の版の 1/16)
    int flareStrength = 100;      // レンズフレアの強さ(0〜400%。100% が最初の版の強さ)
    int cursorBrightness = 100;   // カーソルの明るさ(50〜400%。100% を超えるとブルームで光る)
    int animationSpeed = 100;     // アニメーションの速さ(20〜300%)
    int slowSpeed = 20;           // ゆっくりにするキーを押している間の速さ(10〜100%)
    SlowKey slowKey = SlowKey::RightCtrl;
    bool anyKeySlow = false;      // どのキーでも、押している間は kAnyKeySpeed の速さにする
    bool enterSlow = false;       // Enter を押した直後の kEnterSlowSeconds 秒は kEnterSlowSpeed の速さにする

    static constexpr float kAnyKeySpeed = 0.5f;
    static constexpr float kEnterSlowSpeed = 0.1f;
    static constexpr float kEnterSlowSeconds = 1.0f / 15.0f;

    static constexpr int kSparkFlashMin = 0, kSparkFlashMax = 400;
    static constexpr int kFlareMin = 0, kFlareMax = 400;
    static constexpr int kCursorMin = 50, kCursorMax = 400;
    static constexpr int kSpeedMin = 20, kSpeedMax = 300;
    static constexpr int kSlowMin = 10, kSlowMax = 100;
    // つまみの刻み: 明るさは 25%、速さは 10%(100% に戻しやすいように、値は刻みの倍数にそろえる)
    static constexpr int kBrightnessStep = 25, kSpeedStep = 10;

    void Clamp() {
        sparkFlash = std::clamp(sparkFlash, kSparkFlashMin, kSparkFlashMax);
        flareStrength = std::clamp(flareStrength, kFlareMin, kFlareMax);
        cursorBrightness = std::clamp(cursorBrightness, kCursorMin, kCursorMax);
        animationSpeed = std::clamp(animationSpeed, kSpeedMin, kSpeedMax);
        slowSpeed = std::clamp(slowSpeed, kSlowMin, kSlowMax);
        if((int)slowKey < 0 || (int)slowKey > 2) slowKey = SlowKey::RightCtrl;
    }

    // 保存先: %APPDATA%\vtterm\settings.ini(フォルダが無ければ作る)
    static std::wstring FilePath(bool create) {
        wchar_t base[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
        if(n == 0 || n >= MAX_PATH) return L"";
        std::wstring dir = std::wstring(base) + L"\\vtterm";
        if(create) CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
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
        animationSpeed = read(L"animationSpeed", animationSpeed);
        slowSpeed = read(L"slowSpeed", slowSpeed);
        slowKey = (SlowKey)read(L"slowKey", (int)slowKey);
        anyKeySlow = read(L"anyKeySlow", anyKeySlow) != 0;
        enterSlow = read(L"enterSlow", enterSlow) != 0;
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
        write(L"animationSpeed", animationSpeed);
        write(L"slowSpeed", slowSpeed);
        write(L"slowKey", (int)slowKey);
        write(L"anyKeySlow", anyKeySlow ? 1 : 0);
        write(L"enterSlow", enterSlow ? 1 : 0);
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

// settings_dialog.cpp — 設定画面。リソースを使わず、コントロールをコードで並べる
#include "settings_dialog.h"
#include <commctrl.h>

namespace {

enum : int {
    kIdFirstTrack = 100,   // つまみ(kIdFirstTrack + 行の番号)
    kIdFirstValue = 200,   // つまみの右の数値
    kIdSlowKey = 300,
    kIdReset = 301,
    kIdDefaults = 302,
    kIdAnyKeySlow = 303,
    kIdEnterSlow = 304,
};

// つまみの行
struct TrackRow {
    const wchar_t* label;
    int AppSettings::*value;
    int min, max;
    int step;   // 刻み。値はこの倍数にそろえる(100% に戻しやすいように)
};
constexpr int kBright = AppSettings::kBrightnessStep, kSpeed = AppSettings::kSpeedStep;
const TrackRow kRows[] = {
    {L"花火の白い玉の明るさ", &AppSettings::sparkFlash, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, kBright},
    {L"レンズフレアの強さ", &AppSettings::flareStrength, AppSettings::kFlareMin, AppSettings::kFlareMax, kBright},
    {L"カーソルの明るさ", &AppSettings::cursorBrightness, AppSettings::kCursorMin, AppSettings::kCursorMax, kBright},
    {L"アニメーションの速さ", &AppSettings::animationSpeed, AppSettings::kSpeedMin, AppSettings::kSpeedMax, kSpeed},
    {L"キーを押している間の速さ", &AppSettings::slowSpeed, AppSettings::kSlowMin, AppSettings::kSlowMax, kSpeed},
};

// 値を刻みの倍数にそろえる(範囲の中で)
int Snap(const TrackRow& r, int v) {
    int snapped = (v + r.step / 2) / r.step * r.step;
    return std::clamp(snapped, r.min, r.max);
}
constexpr int kRowCount = (int)(sizeof(kRows) / sizeof(kRows[0]));
constexpr int kSlowSpeedRow = 4;   // この行の前に「ゆっくりにするキー」を置く

const wchar_t* const kSlowKeyNames[] = {L"右 Ctrl", L"左 Ctrl", L"なし(ゆっくりにしない)"};

struct DialogState {
    HWND hwnd = nullptr;
    AppSettings* settings = nullptr;
    SettingsDialogHooks hooks;
    HFONT font = nullptr;
};
DialogState g_dialog;

// 配置(ピクセル。アプリは DPI を気にしないので、Windows が拡大する)
constexpr int kMargin = 16;
constexpr int kLabelWidth = 190;
constexpr int kTrackWidth = 220;
constexpr int kValueWidth = 56;
constexpr int kRowHeight = 36;
constexpr int kClientWidth = kMargin + kLabelWidth + kTrackWidth + 8 + kValueWidth + kMargin;

HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_dialog.hwnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_dialog.font, FALSE);
    return c;
}

void ShowValue(int row) {
    wchar_t text[16];
    swprintf(text, 16, L"%d%%", g_dialog.settings->*kRows[row].value);
    SetDlgItemTextW(g_dialog.hwnd, kIdFirstValue + row, text);
}

// 画面の値を、いまの設定に合わせる
void SyncControls() {
    for(int i = 0; i < kRowCount; ++i) {
        int& value = g_dialog.settings->*kRows[i].value;
        value = Snap(kRows[i], value);   // 前の版で保存した、刻みに合わない値もそろえる
        SendDlgItemMessageW(g_dialog.hwnd, kIdFirstTrack + i, TBM_SETPOS, TRUE, value);
        ShowValue(i);
    }
    SendDlgItemMessageW(g_dialog.hwnd, kIdSlowKey, CB_SETCURSEL, (WPARAM)g_dialog.settings->slowKey, 0);
    bool slowOn = g_dialog.settings->slowKey != SlowKey::None;
    EnableWindow(GetDlgItem(g_dialog.hwnd, kIdFirstTrack + kSlowSpeedRow), slowOn);
    CheckDlgButton(g_dialog.hwnd, kIdAnyKeySlow, g_dialog.settings->anyKeySlow ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdEnterSlow, g_dialog.settings->enterSlow ? BST_CHECKED : BST_UNCHECKED);
}

int CreateControls() {
    int y = kMargin;
    auto addTrackRow = [&](int i) {
        const TrackRow& r = kRows[i];
        Child(L"STATIC", r.label, SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
        HWND track = Child(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_HORZ | TBS_BOTTOM,
                           kMargin + kLabelWidth, y, kTrackWidth, 30, kIdFirstTrack + i);
        SendMessageW(track, TBM_SETRANGE, TRUE, MAKELPARAM(r.min, r.max));
        SendMessageW(track, TBM_SETLINESIZE, 0, r.step);         // 矢印キーで1刻み
        SendMessageW(track, TBM_SETPAGESIZE, 0, r.step * 4);     // PageUp/Down で4刻み
        // 目盛りは刻みの倍数の位置に(両端は自動で付く)
        for(int v = (r.min + r.step - 1) / r.step * r.step; v <= r.max; v += r.step)
            if(v != r.min && v != r.max) SendMessageW(track, TBM_SETTIC, 0, v);
        Child(L"STATIC", L"", SS_RIGHT, kMargin + kLabelWidth + kTrackWidth + 8, y + 6, kValueWidth, 20,
              kIdFirstValue + i);
        y += kRowHeight;
    };
    for(int i = 0; i < kRowCount; ++i) {
        if(i == kSlowSpeedRow) {
            Child(L"STATIC", L"ゆっくりにするキー", SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
            HWND combo = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                               kMargin + kLabelWidth + 6, y + 2, kTrackWidth - 12, 200, kIdSlowKey);
            for(const wchar_t* name : kSlowKeyNames) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)name);
            y += kRowHeight;
        }
        addTrackRow(i);
    }
    const int checkW = kClientWidth - kMargin * 2;
    Child(L"BUTTON", L"どのキーでも、押している間はゆっくり(1/2 の速さ)", WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdAnyKeySlow);
    y += 28;
    Child(L"BUTTON", L"Enter を押した直後の 1/15 秒はゆっくり(1/10 の速さ)", WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdEnterSlow);
    y += 28;
    y += 12;
    const int buttonW = 120, buttonH = 28;
    Child(L"BUTTON", L"端末のリセット…", WS_TABSTOP | BS_PUSHBUTTON, kMargin, y, buttonW, buttonH, kIdReset);
    Child(L"BUTTON", L"既定に戻す", WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - buttonW * 2 - 8, y,
          buttonW, buttonH, kIdDefaults);
    Child(L"BUTTON", L"閉じる", WS_TABSTOP | BS_DEFPUSHBUTTON, kClientWidth - kMargin - buttonW, y, buttonW,
          buttonH, IDCANCEL);
    return y + buttonH + kMargin;   // クライアント領域の高さ
}

void Changed() {
    g_dialog.settings->Clamp();
    if(g_dialog.hooks.changed) g_dialog.hooks.changed();
}

LRESULT CALLBACK SettingsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch(message) {
    case WM_HSCROLL: {
        int id = GetDlgCtrlID((HWND)lParam);
        int row = id - kIdFirstTrack;
        if(row < 0 || row >= kRowCount) break;
        // ドラッグ中もつまみを刻みの位置へ吸い付かせる
        int pos = (int)SendMessageW((HWND)lParam, TBM_GETPOS, 0, 0);
        int snapped = Snap(kRows[row], pos);
        if(snapped != pos) SendMessageW((HWND)lParam, TBM_SETPOS, TRUE, snapped);
        if(g_dialog.settings->*kRows[row].value == snapped) return 0;
        g_dialog.settings->*kRows[row].value = snapped;
        ShowValue(row);
        Changed();
        return 0;
    }
    case WM_COMMAND:
        switch(LOWORD(wParam)) {
        case kIdSlowKey:
            if(HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(hwnd, kIdSlowKey, CB_GETCURSEL, 0, 0);
                if(sel >= 0) g_dialog.settings->slowKey = (SlowKey)sel;
                SyncControls();
                Changed();
            }
            return 0;
        case kIdAnyKeySlow:
        case kIdEnterSlow:
            if(HIWORD(wParam) == BN_CLICKED) {
                bool on = IsDlgButtonChecked(hwnd, LOWORD(wParam)) == BST_CHECKED;
                if(LOWORD(wParam) == kIdAnyKeySlow) g_dialog.settings->anyKeySlow = on;
                else g_dialog.settings->enterSlow = on;
                Changed();
            }
            return 0;
        case kIdDefaults:
            *g_dialog.settings = AppSettings{};
            SyncControls();
            Changed();
            return 0;
        case kIdReset:
            if(MessageBoxW(hwnd, L"端末をリセットしますか?\n画面とスクロールバッファを消し、色やモードを初期状態に戻します。",
                           L"端末のリセット", MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK) {
                if(g_dialog.hooks.resetTerminal) g_dialog.hooks.resetTerminal();
            }
            return 0;
        case IDCANCEL:
        case IDOK:
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_dialog.settings->Save();
        if(g_dialog.font) DeleteObject(g_dialog.font);
        g_dialog.font = nullptr;
        g_dialog.hwnd = nullptr;
        if(HWND owner = GetWindow(hwnd, GW_OWNER)) SetActiveWindow(owner);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

void OpenSettingsDialog(HWND owner, AppSettings* settings, SettingsDialogHooks hooks) {
    if(g_dialog.hwnd) {
        SetForegroundWindow(g_dialog.hwnd);
        return;
    }
    static bool registered = false;
    if(!registered) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSW wc{};
        wc.lpfnWndProc = SettingsProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"VttermSettings";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        RegisterClassW(&wc);
        registered = true;
    }
    g_dialog.settings = settings;
    g_dialog.hooks = std::move(hooks);

    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    g_dialog.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    g_dialog.hwnd = CreateWindowExW(exStyle, L"VttermSettings", L"設定", style, 0, 0, 100, 100, owner, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
    if(!g_dialog.hwnd) return;
    int clientH = CreateControls();
    SyncControls();

    // 大きさを中身に合わせ、端末の窓の中央に置く
    RECT r{0, 0, kClientWidth, clientH};
    AdjustWindowRectEx(&r, style, FALSE, exStyle);
    int w = r.right - r.left, h = r.bottom - r.top;
    RECT ownerRect;
    GetWindowRect(owner, &ownerRect);
    int x = (ownerRect.left + ownerRect.right - w) / 2, y = (ownerRect.top + ownerRect.bottom - h) / 2;
    SetWindowPos(g_dialog.hwnd, nullptr, x, y, w, h, SWP_NOZORDER);
    ShowWindow(g_dialog.hwnd, SW_SHOW);
    SetFocus(GetDlgItem(g_dialog.hwnd, kIdFirstTrack));
}

bool SettingsDialogMessage(MSG* message) {
    return g_dialog.hwnd && IsDialogMessageW(g_dialog.hwnd, message);
}

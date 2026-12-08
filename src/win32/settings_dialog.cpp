// SPDX-License-Identifier: Apache-2.0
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
    kIdShell = 305,
    kIdFont = 306,
    kIdWideFont = 307,
    kIdColumns = 308,
    kIdRows = 309,
    kIdColumnsSpin = 310,
    kIdRowsSpin = 311,
    kIdCurrentSize = 312,
    kIdSave = 313,
    kIdLinearLight = 314,
};

// シェルの候補(一覧から選ぶか、自由に書く)
const wchar_t* const kShellPresets[] = {
    kCygwinBash,
    L"pwsh.exe -NoLogo",
    L"powershell.exe -NoLogo",
    L"cmd.exe",
    L"wsl.exe ~",
};

// つまみの行
struct TrackRow {
    const wchar_t* label;
    int AppSettings::*value;
    int min, max;
    int step;   // 刻み。値はこの倍数にそろえる(100% に戻しやすいように)
    int tick;   // 目盛りの間隔
    const wchar_t* unit;   // 数値の単位(L"%" か L"px")
};
constexpr int kBright = AppSettings::kBrightnessStep, kSpeed = AppSettings::kSpeedStep;
const TrackRow kTrackRows[] = {
    {L"文字の大きさ", &AppSettings::fontSize, AppSettings::kFontSizeMin, AppSettings::kFontSizeMax, 1, 2, L"px"},
    {L"行間", &AppSettings::lineGap, AppSettings::kLineGapMin, AppSettings::kLineGapMax, 1, 1, L"px"},
    {L"画面の明るさ", &AppSettings::toneBrightness, AppSettings::kToneMin, AppSettings::kToneMax, AppSettings::kToneStep, 20, L"%"},
    {L"花火の明るさ", &AppSettings::sparkBrightness, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, kBright, kBright, L"%"},
    {L"花火の白い玉の明るさ", &AppSettings::sparkFlash, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, kBright, kBright, L"%"},
    {L"レンズフレアの強さ", &AppSettings::flareStrength, AppSettings::kFlareMin, AppSettings::kFlareMax, kBright, kBright, L"%"},
    {L"カーソルの明るさ", &AppSettings::cursorBrightness, AppSettings::kCursorMin, AppSettings::kCursorMax, kBright, kBright, L"%"},
    {L"目の慣れ(明るい時に暗く)", &AppSettings::exposureStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, L"%"},
    {L"目の慣れ(暗い時に明るく)", &AppSettings::brightenStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, L"%"},
    {L"文字が出たときの色の変化", &AppSettings::appearStrength, AppSettings::kAppearMin, AppSettings::kAppearMax, AppSettings::kAppearStep, AppSettings::kAppearStep, L"%"},
    {L"アニメーションの速さ", &AppSettings::animationSpeed, AppSettings::kSpeedMin, AppSettings::kSpeedMax, kSpeed, kSpeed, L"%"},
    {L"キーを押している間の速さ", &AppSettings::slowSpeed, AppSettings::kSlowMin, AppSettings::kSlowMax, kSpeed, kSpeed, L"%"},
};

// 値を刻みの倍数にそろえる(範囲の中で)
int Snap(const TrackRow& r, int v) {
    int snapped = (v + r.step / 2) / r.step * r.step;
    return std::clamp(snapped, r.min, r.max);
}
constexpr int kRowCount = (int)(sizeof(kTrackRows) / sizeof(kTrackRows[0]));
constexpr int kFontRows = 2;       // 先頭のこの数の行はフォントの行(この後ろに少し間を空ける)
constexpr int kSlowSpeedRow = 11;  // この行の前に「ゆっくりにするキー」を置く
static_assert(kSlowSpeedRow < kRowCount);

const wchar_t* const kSlowKeyNames[] = {L"右 Ctrl", L"左 Ctrl", L"なし(ゆっくりにしない)"};

struct DialogState {
    HWND hwnd = nullptr;
    AppSettings* settings = nullptr;
    SettingsDialogHooks hooks;
    HFONT font = nullptr;
    AppSettings saved;     // ファイルに保存されている設定(これと違えば「保存」を押せる)
    bool syncing = false;  // 画面の値を設定に合わせている間(入力欄の変更の知らせを無視する)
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
    swprintf(text, 16, L"%d%ls", g_dialog.settings->*kTrackRows[row].value, kTrackRows[row].unit);
    SetDlgItemTextW(g_dialog.hwnd, kIdFirstValue + row, text);
}

// フォントの一覧で name を選ぶ。一覧に無ければ(入っていないフォントでも)足して選ぶ
void SelectFont(int id, const std::wstring& name) {
    HWND combo = GetDlgItem(g_dialog.hwnd, id);
    LRESULT index = SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)name.c_str());
    if(index == CB_ERR) index = SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)name.c_str());
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)index, 0);
}

std::wstring SelectedFont(int id) {
    HWND combo = GetDlgItem(g_dialog.hwnd, id);
    LRESULT index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if(index == CB_ERR) return L"";
    std::wstring name((size_t)SendMessageW(combo, CB_GETLBTEXTLEN, (WPARAM)index, 0) + 1, L'\0');
    SendMessageW(combo, CB_GETLBTEXT, (WPARAM)index, (LPARAM)name.data());
    name.resize(wcslen(name.c_str()));
    return name;
}

// 保存していない変更があれば「保存」を押せるようにし、題名にも出す
void UpdateSaveState() {
    if(!AppSettings::useFile) {   // --defaults で起動した: ファイルには書かない
        EnableWindow(GetDlgItem(g_dialog.hwnd, kIdSave), FALSE);
        SetWindowTextW(g_dialog.hwnd, L"設定(既定の設定で起動中。変更は保存されず、この起動の間だけ有効)");
        return;
    }
    bool unsaved = !(*g_dialog.settings == g_dialog.saved);
    EnableWindow(GetDlgItem(g_dialog.hwnd, kIdSave), unsaved);
    SetWindowTextW(g_dialog.hwnd, unsaved ? L"設定(未保存の変更があります。この起動の間だけ有効)" : L"設定");
}

// 画面の値を、いまの設定に合わせる
void SyncControls() {
    g_dialog.syncing = true;
    SelectFont(kIdFont, g_dialog.settings->fontName);
    SelectFont(kIdWideFont, g_dialog.settings->wideFontName);
    for(int i = 0; i < kRowCount; ++i) {
        int& value = g_dialog.settings->*kTrackRows[i].value;
        value = Snap(kTrackRows[i], value);   // 前の版で保存した、刻みに合わない値もそろえる
        SendDlgItemMessageW(g_dialog.hwnd, kIdFirstTrack + i, TBM_SETPOS, TRUE, value);
        ShowValue(i);
    }
    SendDlgItemMessageW(g_dialog.hwnd, kIdSlowKey, CB_SETCURSEL, (WPARAM)g_dialog.settings->slowKey, 0);
    bool slowOn = g_dialog.settings->slowKey != SlowKey::None;
    EnableWindow(GetDlgItem(g_dialog.hwnd, kIdFirstTrack + kSlowSpeedRow), slowOn);
    CheckDlgButton(g_dialog.hwnd, kIdAnyKeySlow, g_dialog.settings->anyKeySlow ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdEnterSlow, g_dialog.settings->enterSlow ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdLinearLight, g_dialog.settings->linearLight ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(g_dialog.hwnd, kIdShell, g_dialog.settings->shell.c_str());
    SetDlgItemInt(g_dialog.hwnd, kIdColumns, (UINT)g_dialog.settings->columns, FALSE);
    SetDlgItemInt(g_dialog.hwnd, kIdRows, (UINT)g_dialog.settings->rows, FALSE);
    g_dialog.syncing = false;
    UpdateSaveState();
}

int CreateControls() {
    int y = kMargin;
    auto addTrackRow = [&](int i) {
        const TrackRow& r = kTrackRows[i];
        Child(L"STATIC", r.label, SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
        HWND track = Child(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_HORZ | TBS_BOTTOM,
                           kMargin + kLabelWidth, y, kTrackWidth, 30, kIdFirstTrack + i);
        SendMessageW(track, TBM_SETRANGE, TRUE, MAKELPARAM(r.min, r.max));
        SendMessageW(track, TBM_SETLINESIZE, 0, r.step);         // 矢印キーで1刻み
        SendMessageW(track, TBM_SETPAGESIZE, 0, r.step * 4);     // PageUp/Down で4刻み
        // 目盛りは刻みの倍数の位置に(両端は自動で付く)
        for(int v = (r.min + r.tick - 1) / r.tick * r.tick; v <= r.max; v += r.tick)
            if(v != r.min && v != r.max) SendMessageW(track, TBM_SETTIC, 0, v);
        Child(L"STATIC", L"", SS_RIGHT, kMargin + kLabelWidth + kTrackWidth + 8, y + 6, kValueWidth, 20,
              kIdFirstValue + i);
        y += kRowHeight;
    };
    // フォント: 半角と全角の一覧。名前は英語の名前(設定に保存する名前)
    std::vector<std::wstring> mono, japanese;
    if(g_dialog.hooks.listFonts) g_dialog.hooks.listFonts(mono, japanese);
    auto addFontRow = [&](const wchar_t* label, int id, const std::vector<std::wstring>& names) {
        Child(L"STATIC", label, SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
        HWND combo = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_SORT | WS_VSCROLL,
                           kMargin + kLabelWidth + 6, y + 2, kTrackWidth + kValueWidth - 4, 300, id);
        for(const std::wstring& name : names) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)name.c_str());
        y += kRowHeight;
    };
    addFontRow(L"半角フォント(等幅)", kIdFont, mono);
    addFontRow(L"全角フォント(日本語)", kIdWideFont, japanese);
    for(int i = 0; i < kRowCount; ++i) {
        if(i == kFontRows) y += 8;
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
    Child(L"BUTTON", L"光をリニア(光の量)で計算する(外すと 0.2.0 までの描き方)", WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdLinearLight);
    y += 28;
    y += 8;
    Child(L"STATIC", L"起動するシェル(次に起動したときから。一覧から選ぶか、コマンドを書く)", SS_LEFT,
          kMargin, y, checkW, 20, -1);
    y += 22;
    HWND shell = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL,
                       kMargin, y, checkW, 200, kIdShell);
    for(const wchar_t* preset : kShellPresets) SendMessageW(shell, CB_ADDSTRING, 0, (LPARAM)preset);
    y += 30;
    y += 8;
    // 起動したときの大きさ: [桁] 桁 × [行] 行 [いまの大きさ]
    {
        Child(L"STATIC", L"起動したときの大きさ", SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
        int x = kMargin + kLabelWidth + 6;
        auto addNumber = [&](int editId, int spinId, int min, int max, const wchar_t* unit, int unitW) {
            HWND edit = Child(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_RIGHT, x, y + 3, 56, 24, editId);
            HWND spin = Child(UPDOWN_CLASSW, L"", UDS_ALIGNRIGHT | UDS_SETBUDDYINT | UDS_ARROWKEYS | UDS_NOTHOUSANDS,
                              0, 0, 0, 0, spinId);
            SendMessageW(spin, UDM_SETBUDDY, (WPARAM)edit, 0);
            SendMessageW(spin, UDM_SETRANGE32, (WPARAM)min, (LPARAM)max);
            x += 56 + 4;
            Child(L"STATIC", unit, SS_LEFT, x, y + 6, unitW, 20, -1);
            x += unitW;
        };
        addNumber(kIdColumns, kIdColumnsSpin, AppSettings::kColumnsMin, AppSettings::kColumnsMax, L"桁 ×", 36);
        addNumber(kIdRows, kIdRowsSpin, AppSettings::kRowsMin, AppSettings::kRowsMax, L"行", 24);
        Child(L"BUTTON", L"いまの大きさ", WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - 100, y + 2, 100, 26,
              kIdCurrentSize);
        y += kRowHeight;
    }
    y += 12;
    const int buttonW = 110, buttonH = 28;
    Child(L"BUTTON", L"端末のリセット…", WS_TABSTOP | BS_PUSHBUTTON, kMargin, y, buttonW, buttonH, kIdReset);
    Child(L"BUTTON", L"既定に戻す", WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - buttonW * 3 - 16, y,
          buttonW, buttonH, kIdDefaults);
    Child(L"BUTTON", L"保存", WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - buttonW * 2 - 8, y,
          buttonW, buttonH, kIdSave);
    Child(L"BUTTON", L"閉じる", WS_TABSTOP | BS_DEFPUSHBUTTON, kClientWidth - kMargin - buttonW, y, buttonW,
          buttonH, IDCANCEL);
    return y + buttonH + kMargin;   // クライアント領域の高さ
}

void Changed() {
    g_dialog.settings->Clamp();
    if(g_dialog.hooks.changed) g_dialog.hooks.changed();
    UpdateSaveState();
}

LRESULT CALLBACK SettingsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch(message) {
    case WM_HSCROLL: {
        int id = GetDlgCtrlID((HWND)lParam);
        int row = id - kIdFirstTrack;
        if(row < 0 || row >= kRowCount) break;
        // ドラッグ中もつまみを刻みの位置へ吸い付かせる
        int pos = (int)SendMessageW((HWND)lParam, TBM_GETPOS, 0, 0);
        int snapped = Snap(kTrackRows[row], pos);
        if(snapped != pos) SendMessageW((HWND)lParam, TBM_SETPOS, TRUE, snapped);
        if(g_dialog.settings->*kTrackRows[row].value == snapped) return 0;
        g_dialog.settings->*kTrackRows[row].value = snapped;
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
        case kIdFont:
        case kIdWideFont:
            if(HIWORD(wParam) == CBN_SELCHANGE) {
                std::wstring name = SelectedFont(LOWORD(wParam));
                if(!name.empty()) {
                    if(LOWORD(wParam) == kIdFont) g_dialog.settings->fontName = name;
                    else g_dialog.settings->wideFontName = name;
                    Changed();
                }
            }
            return 0;
        case kIdShell:
            // 一覧から選んだとき(まだ入力欄の文字は変わっていない)と、書き換えたとき
            if(HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(hwnd, kIdShell, CB_GETCURSEL, 0, 0);
                if(sel >= 0 && sel < (int)std::size(kShellPresets)) g_dialog.settings->shell = kShellPresets[sel];
            } else if(HIWORD(wParam) == CBN_EDITCHANGE) {
                wchar_t text[1024];
                GetDlgItemTextW(hwnd, kIdShell, text, (int)std::size(text));
                g_dialog.settings->shell = text;
            }
            UpdateSaveState();
            return 0;
        case kIdColumns:
        case kIdRows:
            // 起動したときの大きさ: 次に起動したときから(いまのウィンドウは変えない)。
            // 打っている途中の値(120 の 1 など)は範囲の外でも欄は書き換えず、設定のほうだけ範囲に収める
            if(HIWORD(wParam) == EN_CHANGE && !g_dialog.syncing) {
                BOOL ok = FALSE;
                int v = (int)GetDlgItemInt(hwnd, LOWORD(wParam), &ok, FALSE);
                if(ok) {
                    if(LOWORD(wParam) == kIdColumns) g_dialog.settings->columns = v;
                    else g_dialog.settings->rows = v;
                    g_dialog.settings->Clamp();
                    UpdateSaveState();
                }
            }
            return 0;
        case kIdCurrentSize:
            if(g_dialog.hooks.currentSize) {
                g_dialog.hooks.currentSize(g_dialog.settings->columns, g_dialog.settings->rows);
                g_dialog.settings->Clamp();
                SyncControls();
            }
            return 0;
        case kIdSave:
            g_dialog.settings->Save();
            g_dialog.saved = *g_dialog.settings;
            UpdateSaveState();
            return 0;
        case kIdAnyKeySlow:
        case kIdEnterSlow:
        case kIdLinearLight:
            if(HIWORD(wParam) == BN_CLICKED) {
                bool on = IsDlgButtonChecked(hwnd, LOWORD(wParam)) == BST_CHECKED;
                if(LOWORD(wParam) == kIdAnyKeySlow) g_dialog.settings->anyKeySlow = on;
                else if(LOWORD(wParam) == kIdEnterSlow) g_dialog.settings->enterSlow = on;
                else g_dialog.settings->linearLight = on;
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
    case WM_DESTROY:   // 閉じても保存はしない(変えた値は、この起動の間だけ有効)
        if(g_dialog.font) DeleteObject(g_dialog.font);
        g_dialog.font = nullptr;
        g_dialog.hwnd = nullptr;
        if(HWND owner = GetWindow(hwnd, GW_OWNER)) SetActiveWindow(owner);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

void RefreshSettingsDialog() {
    if(g_dialog.hwnd) SyncControls();
}

void OpenSettingsDialog(HWND owner, AppSettings* settings, SettingsDialogHooks hooks) {
    if(g_dialog.hwnd) {
        SetForegroundWindow(g_dialog.hwnd);
        return;
    }
    static bool registered = false;
    if(!registered) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS};
        InitCommonControlsEx(&icc);
        WNDCLASSW wc{};
        wc.lpfnWndProc = SettingsProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));   // アプリのアイコン(ahrt.rc)
        wc.lpszClassName = L"AhrtSettings";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        RegisterClassW(&wc);
        registered = true;
    }
    g_dialog.settings = settings;
    g_dialog.hooks = std::move(hooks);
    g_dialog.saved = AppSettings{};
    g_dialog.saved.Load();
    for(int i = 0; i < kRowCount; ++i)   // 画面と同じく刻みにそろえて比べる
        g_dialog.saved.*kTrackRows[i].value = Snap(kTrackRows[i], g_dialog.saved.*kTrackRows[i].value);

    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    g_dialog.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    g_dialog.hwnd = CreateWindowExW(exStyle, L"AhrtSettings", L"設定", style, 0, 0, 100, 100, owner, nullptr,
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
    SetFocus(GetDlgItem(g_dialog.hwnd, kIdFont));
}

bool SettingsDialogMessage(MSG* message) {
    return g_dialog.hwnd && IsDialogMessageW(g_dialog.hwnd, message);
}

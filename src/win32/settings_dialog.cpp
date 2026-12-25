// SPDX-License-Identifier: Apache-2.0
// settings_dialog.cpp — 設定画面。リソースを使わず、コントロールをコードで並べる
#include "settings_dialog.h"
#include <commctrl.h>
#include "lang.h"
#include "../version.h"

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
    kIdLanguage = 315,
    kIdBoldStyle = 316,
    kIdModifyOtherKeys = 317,
    kIdTabs = 318,
    kIdClipboardWrite = 319,
    kIdTitleFormat = 320,
    kIdTitleFormatEmpty = 321,
    kIdLigatures = 322,
    kIdHScroll = 323,
    kIdSparks = 325,
    kIdFlare = 326,
    kIdAppear = 327,
    kIdTypedRainbow = 324,
    kIdConfirmClose = 328,
    kIdBellShock = 329,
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
    const wchar_t* labelEn;
    int AppSettings::*value;
    int min, max;
    int step;   // 刻み。値はこの倍数にそろえる(100% に戻しやすいように)
    int tick;   // 目盛りの間隔
    const wchar_t* unit;   // 数値の単位(L"%" か L"px")
};
constexpr int kBright = AppSettings::kBrightnessStep, kSpeed = AppSettings::kSpeedStep;
constexpr TrackRow kTrackRows[] = {
    {L"文字の大きさ", L"Font size", &AppSettings::fontSize, AppSettings::kFontSizeMin, AppSettings::kFontSizeMax, 1, 2, L"px"},
    {L"行間", L"Line spacing", &AppSettings::lineGap, AppSettings::kLineGapMin, AppSettings::kLineGapMax, 1, 1, L"px"},
    {L"画面の明るさ", L"Screen brightness", &AppSettings::toneBrightness, AppSettings::kToneMin, AppSettings::kToneMax, AppSettings::kToneStep, 20, L"%"},
    {L"カーソルの明るさ", L"Cursor brightness", &AppSettings::cursorBrightness, AppSettings::kCursorMin, AppSettings::kCursorMax, kBright, kBright, L"%"},
    {L"花火の明るさ", L"Spark brightness", &AppSettings::sparkBrightness, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, 10, 50, L"%"},
    {L"花火の白い玉の明るさ", L"Flash brightness", &AppSettings::sparkFlash, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, kBright, kBright, L"%"},
    {L"フレアの強さ", L"Flare strength", &AppSettings::flareStrength, AppSettings::kFlareMin, AppSettings::kFlareMax, kBright, kBright, L"%"},
    {L"色と明るさの変化", L"Color and light", &AppSettings::appearStrength, AppSettings::kAppearMin, AppSettings::kAppearMax, AppSettings::kAppearStep, AppSettings::kAppearStep, L"%"},
    {L"明るい時に暗く", L"Darken when bright", &AppSettings::exposureStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, L"%"},
    {L"暗い時に明るく", L"Brighten when dark", &AppSettings::brightenStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, L"%"},
    {L"アニメーションの速さ", L"Animation speed", &AppSettings::animationSpeed, AppSettings::kSpeedMin, AppSettings::kSpeedMax, kSpeed, kSpeed, L"%"},
    {L"キーを押している間の速さ", L"Speed while key is held", &AppSettings::slowSpeed, AppSettings::kSlowMin, AppSettings::kSlowMax, kSpeed, kSpeed, L"%"},
};

// 値を刻みの倍数にそろえる(範囲の中で)
int Snap(const TrackRow& r, int v) {
    int snapped = (v + r.step / 2) / r.step * r.step;
    return std::clamp(snapped, r.min, r.max);
}
constexpr int kRowCount = (int)(sizeof(kTrackRows) / sizeof(kTrackRows[0]));
constexpr int kFontRows = 2;       // 先頭のこの数の行はフォントの行(この後ろに少し間を空ける)
// 「光と花火」の枠の行。花火・フレア・文字出現効果は、入・切のチェックボックスを左に置く
constexpr int kSparkRow = 4, kSparkFlashRow = 5, kFlareRow = 6, kAppearRow = 7, kAdaptRow = 8;
constexpr int kAnimationRow = 10;  // この行から後ろは「アニメーション」の枠に入れる(それより前は「見た目」の枠)
constexpr int kSlowSpeedRow = 11;  // この行の前に「ゆっくりにするキー」を置く
static_assert(kTrackRows[kSparkRow].value == &AppSettings::sparkBrightness && kTrackRows[kFlareRow].value == &AppSettings::flareStrength &&
              kTrackRows[kAppearRow].value == &AppSettings::appearStrength && kTrackRows[kAdaptRow].value == &AppSettings::exposureStrength &&
              kTrackRows[kAnimationRow].value == &AppSettings::animationSpeed);
static_assert(kAnimationRow < kSlowSpeedRow && kSlowSpeedRow < kRowCount);

const wchar_t* const kSlowKeyNames[] = {L"右 Ctrl", L"左 Ctrl", L"なし(ゆっくりにしない)"};
// 太字の表し方の一覧(BoldStyle の順)
const wchar_t* const kBoldStyleNames[] = {L"光(背景との明るさの差を強める。暗い文字は黒くにじむ)", L"太い字(フォントの太字)",
                                          L"明るい色(基本の8色だけ。Windows Terminal と同じ)"};
const wchar_t* const kBoldStyleNamesEn[] = {L"Light (more contrast; dark text bleeds darkness)", L"Heavy (bold font)",
                                            L"Bright (basic 8 colors only, like Windows Terminal)"};
const wchar_t* const kSlowKeyNamesEn[] = {L"Right Ctrl", L"Left Ctrl", L"None (no slow motion)"};
// 言語の一覧(AppSettings::language の順)
const wchar_t* const kLanguageNames[] = {L"自動(Windows の表示言語)", L"日本語", L"English"};
const wchar_t* const kLanguageNamesEn[] = {L"Auto (Windows display language)", L"日本語", L"English"};

struct DialogState {
    HWND hwnd = nullptr;
    AppSettings* settings = nullptr;
    SettingsDialogHooks hooks;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;   // 選んでいるタブと、枠の見出し
    AppSettings saved;     // ファイルに保存されている設定(これと違えば「保存」を押せる)
    bool syncing = false;  // 画面の値を設定に合わせている間(入力欄の変更の知らせを無視する)
    int page = 0;                          // タブの何枚目を出しているか(言語を変えて作り直しても保つ)
    std::vector<HWND> pages[2];            // タブの各枚の中身
    std::vector<HWND>* collecting = nullptr;   // 作っているコントロールを入れる先(タブの外なら nullptr)
};
DialogState g_dialog;

// 配置(96 DPI のピクセル。この窓は DPI を気にしない窓として作るので、Windows が拡大する。OpenSettingsDialog)
constexpr int kMargin = 22;        // 窓の縁から中身まで(枠の内側に収まるように)
constexpr int kGroupInset = 9;     // 窓の縁から枠まで
constexpr int kLabelWidth = 190;
constexpr int kTrackWidth = 300;
constexpr int kEffectWidth = 124;  // 効果の行: 左の、効果の名前(入・切のチェックボックス)の幅
constexpr int kEffectLabelWidth = 146;
constexpr int kValueWidth = 56;
constexpr int kRowHeight = 33;
constexpr int kClientWidth = kMargin + kLabelWidth + kTrackWidth + 8 + kValueWidth + kMargin;

HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_dialog.hwnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_dialog.font, FALSE);
    if(g_dialog.collecting) g_dialog.collecting->push_back(c);   // タブの何枚目の中身か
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
        SetWindowTextW(g_dialog.hwnd, Tr(L"設定(既定の設定で起動中。変更は保存されず、この起動の間だけ有効)",
                                         L"Settings (started with defaults; changes are not saved)"));
        return;
    }
    bool unsaved = !(*g_dialog.settings == g_dialog.saved);
    EnableWindow(GetDlgItem(g_dialog.hwnd, kIdSave), unsaved);
    SetWindowTextW(g_dialog.hwnd, unsaved ? Tr(L"設定(未保存の変更があります。この起動の間だけ有効)",
                                               L"Settings (unsaved changes, active until you quit)")
                                          : Tr(L"設定", L"Settings"));
}

// 切ってある効果の、強さのつまみなどを押せなくする
void SyncEnabled() {
    const AppSettings& s = *g_dialog.settings;
    auto enableRow = [](int row, bool on) {
        EnableWindow(GetDlgItem(g_dialog.hwnd, kIdFirstTrack + row), on);
        EnableWindow(GetDlgItem(g_dialog.hwnd, kIdFirstValue + row), on);
    };
    enableRow(kSparkRow, s.sparksEnabled);
    enableRow(kSparkFlashRow, s.sparksEnabled);
    enableRow(kFlareRow, s.flareEnabled);
    enableRow(kAppearRow, s.appearEnabled);
    EnableWindow(GetDlgItem(g_dialog.hwnd, kIdTypedRainbow), s.appearEnabled);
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
    CheckDlgButton(g_dialog.hwnd, kIdHScroll, g_dialog.settings->horizontalScroll ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdSparks, g_dialog.settings->sparksEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdFlare, g_dialog.settings->flareEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdBellShock, g_dialog.settings->bellShock ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdAppear, g_dialog.settings->appearEnabled ? BST_CHECKED : BST_UNCHECKED);
    SyncEnabled();
    CheckDlgButton(g_dialog.hwnd, kIdTypedRainbow, g_dialog.settings->typedRainbow ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(g_dialog.hwnd, kIdLanguage, CB_SETCURSEL, (WPARAM)g_dialog.settings->language, 0);
    CheckDlgButton(g_dialog.hwnd, kIdLinearLight, g_dialog.settings->linearLight ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdModifyOtherKeys, g_dialog.settings->modifyOtherKeys ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdLigatures, g_dialog.settings->ligatures ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdClipboardWrite, g_dialog.settings->clipboardWrite ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog.hwnd, kIdConfirmClose, g_dialog.settings->confirmClose ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(g_dialog.hwnd, kIdBoldStyle, CB_SETCURSEL, (WPARAM)g_dialog.settings->boldStyle, 0);
    SetDlgItemTextW(g_dialog.hwnd, kIdShell, g_dialog.settings->shell.c_str());
    SetDlgItemTextW(g_dialog.hwnd, kIdTitleFormat, g_dialog.settings->titleFormat.c_str());
    SetDlgItemTextW(g_dialog.hwnd, kIdTitleFormatEmpty, g_dialog.settings->titleFormatEmpty.c_str());
    SetDlgItemInt(g_dialog.hwnd, kIdColumns, (UINT)g_dialog.settings->columns, FALSE);
    SetDlgItemInt(g_dialog.hwnd, kIdRows, (UINT)g_dialog.settings->rows, FALSE);
    g_dialog.syncing = false;
    UpdateSaveState();
}

// つまみの上のホイール: 1段で1刻み、奥へ回すと増える(端末の窓の Ctrl+Shift+ホイールと同じ向き)。
// 標準の動きは刻みより細かく動かすので、刻みにそろえる処理(WM_HSCROLL)が元の値へ戻してしまい、
// 片方向にしか動かない、またはまったく動かない
LRESULT CALLBACK TrackProc(HWND track, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if(message == WM_MOUSEWHEEL) {
        static HWND last = nullptr;
        static int remainder = 0;   // 細かく回るホイールは、1段ぶん溜まってから
        if(track != last) remainder = 0;
        last = track;
        remainder += GET_WHEEL_DELTA_WPARAM(wParam);
        int notches = remainder / WHEEL_DELTA;
        remainder -= notches * WHEEL_DELTA;
        if(notches != 0) {
            const TrackRow& r = kTrackRows[GetDlgCtrlID(track) - kIdFirstTrack];
            int pos = (int)SendMessageW(track, TBM_GETPOS, 0, 0);
            SendMessageW(track, TBM_SETPOS, TRUE, std::clamp(pos + notches * r.step, r.min, r.max));
            SendMessageW(GetParent(track), WM_HSCROLL, TB_ENDTRACK, (LPARAM)track);
        }
        return 0;
    }
    if(message == WM_NCDESTROY) RemoveWindowSubclass(track, TrackProc, id);
    return DefSubclassProc(track, message, wParam, lParam);
}
// 枠(グループボックス)を自分で描く。標準の枠の線は地の色とほとんど同じ薄さで、見づらいため。
// 線は濃いめの灰色、見出しは太字。中は塗らない(中の部品はこの上に描かれる)
LRESULT CALLBACK GroupProc(HWND group, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if(message == WM_ERASEBKGND) return 1;
    if(message == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(group, &ps);
        wchar_t title[64] = L"";
        const int length = GetWindowTextW(group, title, (int)std::size(title));
        HGDIOBJ oldFont = SelectObject(dc, g_dialog.boldFont);
        SIZE size{};
        GetTextExtentPoint32W(dc, title, length, &size);
        RECT r;
        GetClientRect(group, &r);
        r.top += size.cy / 2;   // 上の線は、見出しの字の高さの真ん中に
        FrameRect(dc, &r, GetSysColorBrush(COLOR_3DSHADOW));
        RECT heading{10, 0, 10 + 5 + size.cx + 5, size.cy};
        FillRect(dc, &heading, GetSysColorBrush(COLOR_BTNFACE));   // 見出しの所は線を切る
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        TextOutW(dc, heading.left + 5, 0, title, length);
        SelectObject(dc, oldFont);
        EndPaint(group, &ps);
        return 0;
    }
    if(message == WM_NCDESTROY) RemoveWindowSubclass(group, GroupProc, id);
    return DefSubclassProc(group, message, wParam, lParam);
}
// タブの n 枚目の中身だけを出す
void ShowPage(int n) {
    g_dialog.page = n;
    for(int i = 0; i < 2; ++i)
        for(HWND c : g_dialog.pages[i]) ShowWindow(c, i == n ? SW_SHOW : SW_HIDE);
}

int CreateControls() {
    g_dialog.pages[0].clear();
    g_dialog.pages[1].clear();
    int y = kMargin;
    // effect なら、左に効果の名前を置くために、ラベルとつまみを右へ寄せる(つまみの右端はほかの行とそろう)
    auto addTrackRow = [&](int i, bool effect = false) {
        const TrackRow& r = kTrackRows[i];
        const int labelX = kMargin + (effect ? kEffectWidth : 0);
        const int trackX = effect ? labelX + kEffectLabelWidth : kMargin + kLabelWidth;
        Child(L"STATIC", Tr(r.label, r.labelEn), SS_LEFT, labelX, y + 6, trackX - labelX, 20, -1);
        HWND track = Child(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_HORZ | TBS_BOTTOM,
                           trackX, y, kMargin + kLabelWidth + kTrackWidth - trackX, 30, kIdFirstTrack + i);
        SetWindowSubclass(track, TrackProc, 1, 0);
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
    // 言語: 変えると、この画面を作り直して、すぐその言葉で出す
    {
        Child(L"STATIC", Tr(L"言語 (Language)", L"Language (言語)"), SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
        HWND combo = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                           kMargin + kLabelWidth + 6, y + 2, kTrackWidth - 12, 200, kIdLanguage);
        for(int i = 0; i < 3; ++i)
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)Tr(kLanguageNames[i], kLanguageNamesEn[i]));
        y += kRowHeight;
    }
    const int checkW = kClientWidth - kMargin * 2;
    // 枠(グループボックス)。中身を作った後に作り、重なりの順でいちばん下に置く(中身の上に描かれないように)
    int groupTop = 0;
    auto beginGroup = [&]() {
        y += 4;
        groupTop = y;
        y += 22;   // 見出しの分
    };
    auto endGroup = [&](const wchar_t* title) {
        y += 6;
        HWND group = Child(L"BUTTON", title, BS_GROUPBOX, kGroupInset, groupTop, kClientWidth - kGroupInset * 2, y - groupTop, -1);
        SetWindowSubclass(group, GroupProc, 1, 0);
        y += 8;
    };
    // タブ: 「端末」(ふつうの端末にもある設定)と「光とアニメーション」(AHRT ならではの効果)の2枚。開くと「端末」が先に見える。
    // タブは見出しの帯だけにして、中身はその下に窓の地の色で並べる(タブの中の白い地に、つまみや文字の灰色の地が浮かないように)。
    // 見出しは自分で描く(DrawTab): 選んでいるタブは太字で、下に色の帯を引く。選んでいないタブは灰色の字
    {
        const int tabH = 34;
        HWND tabs = Child(WC_TABCONTROLW, L"", WS_TABSTOP | WS_CLIPSIBLINGS | TCS_OWNERDRAWFIXED | TCS_FIXEDWIDTH,
                          kGroupInset, y + 4, kClientWidth - kGroupInset * 2, tabH, kIdTabs);
        SendMessageW(tabs, TCM_SETITEMSIZE, 0, MAKELPARAM(200, tabH - 4));
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = (LPWSTR)Tr(L"端末", L"Terminal");
        SendMessageW(tabs, TCM_INSERTITEMW, 0, (LPARAM)&item);   // W 版を明示(TabCtrl_InsertItem は A 版になる)
        item.pszText = (LPWSTR)Tr(L"光とアニメーション", L"Light and animation");
        SendMessageW(tabs, TCM_INSERTITEMW, 1, (LPARAM)&item);
        TabCtrl_SetCurSel(tabs, g_dialog.page);
        y += 4 + tabH + 12;
    }
    const int paneTop = y;
    // 1 枚目「端末」: 表示、動作、ウインドウ。それぞれ枠で囲む
    y = paneTop - 8;
    g_dialog.collecting = &g_dialog.pages[0];
    auto addCheck = [&](const wchar_t* label, int id) {
        Child(L"BUTTON", label, WS_TABSTOP | BS_AUTOCHECKBOX, kMargin, y + 2, checkW, 24, id);
        y += 28;
    };
    auto addLabel = [&](const wchar_t* label) {
        Child(L"STATIC", label, SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
    };
    const int fieldX = kMargin + kLabelWidth + 6, fieldW = kTrackWidth + kValueWidth - 4;

    beginGroup();
    addFontRow(Tr(L"半角フォント(等幅)", L"Font (monospace)"), kIdFont, mono);
    addFontRow(Tr(L"全角フォント(日本語)", L"Wide font (Japanese)"), kIdWideFont, japanese);
    for(int i = 0; i < kFontRows; ++i) addTrackRow(i);
    {
        addLabel(Tr(L"太字の表し方", L"Bold text"));
        HWND combo = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                           fieldX, y + 2, fieldW, 200, kIdBoldStyle);
        for(int k = 0; k < 3; ++k)
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)Tr(kBoldStyleNames[k], kBoldStyleNamesEn[k]));
        y += kRowHeight;
    }
    addCheck(Tr(L"合字(リガチャ)を使う(Cascadia Code などの -> や != を、つながった形で描く)",
                L"Use ligatures (draw -> and != as joined shapes in fonts like Cascadia Code)"), kIdLigatures);
    endGroup(Tr(L"表示", L"Display"));

    beginGroup();
    {
        addLabel(Tr(L"起動するシェル(次回から)", L"Shell (from next launch)"));
        HWND shell = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL,
                           fieldX, y + 2, fieldW, 200, kIdShell);
        for(const wchar_t* preset : kShellPresets) SendMessageW(shell, CB_ADDSTRING, 0, (LPARAM)preset);
        y += kRowHeight;
    }
    addCheck(Tr(L"閉じるとき、実行中のプログラムがあれば確かめる",
                L"Ask before closing while programs are running"), kIdConfirmClose);
    addCheck(Tr(L"アプリがクリップボードに書くのを許す(OSC 52。emacs・vim・tmux のコピー)",
                L"Let apps write to the clipboard (OSC 52: copy from emacs, vim, tmux)"), kIdClipboardWrite);
    Child(L"BUTTON", Tr(L"C-M-% や C-; のように従来の形で表せないキーを、modifyOtherKeys の形で送る\n"
                        L"(emacs 用。bash では、そのまま文字が入ってしまう)",
                        L"Send keys with no traditional encoding (C-M-%, C-;) in xterm's modifyOtherKeys form\n"
                        L"(for emacs; bash would get stray text)"),
          WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE, kMargin, y + 2, checkW, 40, kIdModifyOtherKeys);
    y += 44;
    endGroup(Tr(L"動作", L"Behavior"));

    beginGroup();
    // 起動したときの大きさ: [桁] 桁 × [行] 行 [いまの大きさ]
    {
        addLabel(Tr(L"起動したときの大きさ", L"Size at startup"));
        int x = fieldX;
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
        addNumber(kIdColumns, kIdColumnsSpin, AppSettings::kColumnsMin, AppSettings::kColumnsMax, Tr(L"桁 ×", L"cols ×"), 44);
        addNumber(kIdRows, kIdRowsSpin, AppSettings::kRowsMin, AppSettings::kRowsMax, Tr(L"行", L"rows"), 32);
        Child(L"BUTTON", Tr(L"いまの大きさ", L"Current size"), WS_TABSTOP | BS_PUSHBUTTON, fieldX + fieldW - 100, y + 2, 100, 26,
              kIdCurrentSize);
        y += kRowHeight;
    }
    // タイトルの形: アプリが付けているとき / まだ無いとき
    addLabel(Tr(L"タイトル", L"Title"));
    Child(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, fieldX, y + 3, fieldW, 24, kIdTitleFormat);
    y += kRowHeight;
    addLabel(Tr(L"アプリが付けていないとき", L"When the app sets none"));
    Child(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, fieldX, y + 3, fieldW, 24, kIdTitleFormatEmpty);
    y += kRowHeight;
    Child(L"STATIC", Tr(L"{title}: アプリが付けたタイトル  {size}: 桁数×行数  {app}: AHRT  {hdr}: HDR の状態",
                        L"{title}: title set by the app  {size}: cols×rows  {app}: AHRT  {hdr}: HDR state"),
          SS_LEFT, kMargin, y + 2, checkW, 20, -1);
    y += 22;
    endGroup(Tr(L"ウインドウ", L"Window"));
    const int pane1End = y;
    // 2 枚目「光とアニメーション」: 明るさと効果(光の計算も)、アニメーションの速さとゆっくりにするキー。それぞれ枠で囲む
    y = paneTop - 8;
    g_dialog.collecting = &g_dialog.pages[1];
    beginGroup();
    for(int i = kFontRows; i < kSparkRow; ++i) addTrackRow(i);   // 画面とカーソルの明るさ
    Child(L"BUTTON", Tr(L"光をリニア(光の量)で計算する(外すと 0.2.0 までの描き方)",
                        L"Compute light linearly (untick for the 0.2.0 look)"), WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdLinearLight);
    y += 34;
    // 効果ごとに、左に入・切、右に強さ
    auto addEffectCheck = [&](const wchar_t* label, int id) {
        Child(L"BUTTON", label, WS_TABSTOP | BS_AUTOCHECKBOX, kMargin, y + 3, kEffectWidth - 6, 24, id);
    };
    addEffectCheck(Tr(L"花火", L"Sparks"), kIdSparks);
    addTrackRow(kSparkRow, true);
    addTrackRow(kSparkFlashRow, true);
    addEffectCheck(Tr(L"レンズフレア", L"Lens flare"), kIdFlare);
    addTrackRow(kFlareRow, true);
    addEffectCheck(Tr(L"文字出現効果", L"New text effect"), kIdAppear);
    Child(L"BUTTON", Tr(L"打った文字を虹色にする(外すとキーワードだけ)", L"Rainbow on typed text (untick: keywords only)"),
          WS_TABSTOP | BS_AUTOCHECKBOX, kMargin + kEffectWidth, y + 3, checkW - kEffectWidth, 24, kIdTypedRainbow);
    y += 30;
    addTrackRow(kAppearRow, true);
    Child(L"STATIC", Tr(L"ベル", L"Bell"), SS_LEFT, kMargin, y + 6, kEffectWidth - 6, 20, -1);
    Child(L"BUTTON", Tr(L"爆風で画面をゆがめる", L"Blast warps the screen"), WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin + kEffectWidth, y + 3, checkW - kEffectWidth, 24, kIdBellShock);
    y += 30;
    Child(L"STATIC", Tr(L"目の慣れ", L"Eye adaptation"), SS_LEFT, kMargin, y + 6, kEffectWidth - 6, 20, -1);
    addTrackRow(kAdaptRow, true);
    addTrackRow(kAdaptRow + 1, true);
    endGroup(Tr(L"光と花火", L"Light and sparks"));
    beginGroup();
    for(int i = kAnimationRow; i < kRowCount; ++i) {
        if(i == kSlowSpeedRow) {
            Child(L"STATIC", Tr(L"ゆっくりにするキー", L"Slow-motion key"), SS_LEFT, kMargin, y + 6, kLabelWidth, 20, -1);
            HWND combo = Child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                               kMargin + kLabelWidth + 6, y + 2, kTrackWidth - 12, 200, kIdSlowKey);
            for(int k = 0; k < 3; ++k)
                SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)Tr(kSlowKeyNames[k], kSlowKeyNamesEn[k]));
            y += kRowHeight;
        }
        addTrackRow(i);
    }
    Child(L"BUTTON", Tr(L"どのキーでも、押している間はゆっくり(1/2 の速さ)", L"Any key: slow motion while held (1/2 speed)"), WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdAnyKeySlow);
    y += 28;
    Child(L"BUTTON", Tr(L"Enter を押した直後の 1/15 秒はゆっくり(1/10 の速さ)",
                        L"Slow motion for 1/15 s after Enter (1/10 speed)"), WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdEnterSlow);
    y += 28;
    Child(L"BUTTON", Tr(L"横スクロールもスライド表示する(書き直しから推定。Csvi など)",
                        L"Slide horizontal scrolling too (guessed from redraws, e.g. Csvi)"), WS_TABSTOP | BS_AUTOCHECKBOX,
          kMargin, y + 2, checkW, 24, kIdHScroll);
    y += 28;
    endGroup(Tr(L"アニメーション", L"Animation"));
    g_dialog.collecting = nullptr;
    // ソフトウェア名と版: 1 枚目の中身の下の空き(2 枚目のほうが長いので空く)の真ん中に、中央ぞろえで出す
    const int paneBottom = std::max(y, pane1End + 28);
    g_dialog.collecting = &g_dialog.pages[0];
    Child(L"STATIC", L"AHRT " AHRT_VERSION_STRING, SS_CENTER | SS_NOPREFIX, kMargin, (pane1End + paneBottom) / 2 - 10,
          checkW, 20, -1);
    g_dialog.collecting = nullptr;
    y = paneBottom + 6;
    Child(L"STATIC", L"", SS_ETCHEDHORZ, kGroupInset, y, kClientWidth - kGroupInset * 2, 2, -1);
    y += 12;
    ShowPage(g_dialog.page);
    const int buttonW = 110, buttonH = 28;
    Child(L"BUTTON", Tr(L"端末のリセット…", L"Reset terminal…"), WS_TABSTOP | BS_PUSHBUTTON, kMargin, y, buttonW, buttonH, kIdReset);
    Child(L"BUTTON", Tr(L"既定に戻す", L"Defaults"), WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - buttonW * 3 - 16, y,
          buttonW, buttonH, kIdDefaults);
    Child(L"BUTTON", Tr(L"保存", L"Save"), WS_TABSTOP | BS_PUSHBUTTON, kClientWidth - kMargin - buttonW * 2 - 8, y,
          buttonW, buttonH, kIdSave);
    Child(L"BUTTON", Tr(L"閉じる", L"Close"), WS_TABSTOP | BS_DEFPUSHBUTTON, kClientWidth - kMargin - buttonW, y, buttonW,
          buttonH, IDCANCEL);
    return y + buttonH + kMargin;   // クライアント領域の高さ
}

constexpr DWORD kDialogStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
constexpr DWORD kDialogExStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
constexpr UINT kMsgRebuild = WM_APP + 1;   // 言語を変えたとき: コントロールを作り直す

// 窓の大きさを中身(クライアント領域の高さ clientH)に合わせる
void FitWindow(int clientH, bool move, int x, int y) {
    RECT r{0, 0, kClientWidth, clientH};
    AdjustWindowRectEx(&r, kDialogStyle, FALSE, kDialogExStyle);
    SetWindowPos(g_dialog.hwnd, nullptr, x, y, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | (move ? 0 : SWP_NOMOVE));
}

// コントロールを全部作り直す(いまの言語の言葉で)。位置はそのまま
void Rebuild() {
    for(HWND c = GetWindow(g_dialog.hwnd, GW_CHILD); c;) {
        HWND next = GetWindow(c, GW_HWNDNEXT);
        DestroyWindow(c);
        c = next;
    }
    int clientH = CreateControls();
    SyncControls();
    FitWindow(clientH, false, 0, 0);
    SetFocus(GetDlgItem(g_dialog.hwnd, kIdLanguage));
}

void Changed() {
    g_dialog.settings->Clamp();
    if(g_dialog.hooks.changed) g_dialog.hooks.changed();
    UpdateSaveState();
}

// タブの見出しを描く(TCS_OWNERDRAWFIXED)
void DrawTab(const DRAWITEMSTRUCT* d) {
    const bool selected = (int)d->itemID == TabCtrl_GetCurSel(d->hwndItem);
    RECT r = d->rcItem;
    FillRect(d->hDC, &r, GetSysColorBrush(COLOR_BTNFACE));
    wchar_t text[64] = L"";
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = text;
    item.cchTextMax = (int)std::size(text);
    SendMessageW(d->hwndItem, TCM_GETITEMW, d->itemID, (LPARAM)&item);
    HGDIOBJ old = SelectObject(d->hDC, selected ? g_dialog.boldFont : g_dialog.font);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, GetSysColor(selected ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
    DrawTextW(d->hDC, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(d->hDC, old);
    if(selected) {   // 下に色の帯
        RECT bar{r.left + 6, r.bottom - 4, r.right - 6, r.bottom};
        FillRect(d->hDC, &bar, GetSysColorBrush(COLOR_HIGHLIGHT));
    }
    // タブの帯にフォーカスがあれば、選んでいるタブの見出しを点線で囲む(← → でタブを切り替えられる合図)
    if(selected && GetFocus() == d->hwndItem) {
        RECT box{r.left + 12, r.top + 4, r.right - 12, r.bottom - 8};
        DrawFocusRect(d->hDC, &box);
    }
}

LRESULT CALLBACK SettingsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch(message) {
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* d = (const DRAWITEMSTRUCT*)lParam;
        if(d->CtlID == kIdTabs) {
            DrawTab(d);
            return TRUE;
        }
        break;
    }
    case WM_NOTIFY: {
        const NMHDR* n = (const NMHDR*)lParam;
        if(n->idFrom == kIdTabs && n->code == TCN_SELCHANGE) {
            ShowPage(TabCtrl_GetCurSel(n->hwndFrom));
            return 0;
        }
        break;
    }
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
        case kIdLanguage:
            if(HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(hwnd, kIdLanguage, CB_GETCURSEL, 0, 0);
                if(sel >= 0 && sel != g_dialog.settings->language) {
                    g_dialog.settings->language = sel;
                    g_language = sel;
                    Changed();
                    PostMessageW(hwnd, kMsgRebuild, 0, 0);   // 一覧の知らせの中では消せないので、後で作り直す
                }
            }
            return 0;
        case kIdBoldStyle:
            if(HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(hwnd, kIdBoldStyle, CB_GETCURSEL, 0, 0);
                if(sel >= 0) g_dialog.settings->boldStyle = (BoldStyle)sel;
                Changed();
            }
            return 0;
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
        case kIdTitleFormat:
        case kIdTitleFormatEmpty:
            if(HIWORD(wParam) == EN_CHANGE && !g_dialog.syncing) {
                wchar_t text[512];
                GetDlgItemTextW(hwnd, LOWORD(wParam), text, (int)std::size(text));
                (LOWORD(wParam) == kIdTitleFormat ? g_dialog.settings->titleFormat
                                                  : g_dialog.settings->titleFormatEmpty) = text;
                if(g_dialog.hooks.titleFormatChanged) g_dialog.hooks.titleFormatChanged();
                UpdateSaveState();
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
        case kIdHScroll:
        case kIdTypedRainbow:
        case kIdSparks:
        case kIdFlare:
        case kIdAppear:
        case kIdBellShock:
        case kIdLinearLight:
        case kIdModifyOtherKeys:
        case kIdLigatures:
        case kIdClipboardWrite:
        case kIdConfirmClose:
            if(HIWORD(wParam) == BN_CLICKED) {
                bool on = IsDlgButtonChecked(hwnd, LOWORD(wParam)) == BST_CHECKED;
                if(LOWORD(wParam) == kIdAnyKeySlow) g_dialog.settings->anyKeySlow = on;
                else if(LOWORD(wParam) == kIdEnterSlow) g_dialog.settings->enterSlow = on;
                else if(LOWORD(wParam) == kIdHScroll) g_dialog.settings->horizontalScroll = on;
                else if(LOWORD(wParam) == kIdTypedRainbow) g_dialog.settings->typedRainbow = on;
                else if(LOWORD(wParam) == kIdSparks) g_dialog.settings->sparksEnabled = on;
                else if(LOWORD(wParam) == kIdFlare) g_dialog.settings->flareEnabled = on;
                else if(LOWORD(wParam) == kIdBellShock) g_dialog.settings->bellShock = on;
                else if(LOWORD(wParam) == kIdAppear) g_dialog.settings->appearEnabled = on;
                else if(LOWORD(wParam) == kIdModifyOtherKeys) g_dialog.settings->modifyOtherKeys = on;
                else if(LOWORD(wParam) == kIdLigatures) g_dialog.settings->ligatures = on;
                else if(LOWORD(wParam) == kIdClipboardWrite) g_dialog.settings->clipboardWrite = on;
                else if(LOWORD(wParam) == kIdConfirmClose) g_dialog.settings->confirmClose = on;
                else g_dialog.settings->linearLight = on;
                SyncEnabled();
                Changed();
            }
            return 0;
        case kIdDefaults: {
            int language = g_dialog.settings->language;
            std::wstring keywords = g_dialog.settings->keywords;   // 手で書いた値で、画面に出していないので残す
            *g_dialog.settings = AppSettings{};
            g_dialog.settings->keywords = keywords;
            g_language = g_dialog.settings->language;
            SyncControls();
            Changed();
            if(g_dialog.settings->language != language) PostMessageW(hwnd, kMsgRebuild, 0, 0);
            return 0;
        }
        case kIdReset:
            if(ConfirmResetTerminal(hwnd) && g_dialog.hooks.resetTerminal) g_dialog.hooks.resetTerminal();
            return 0;
        case IDCANCEL:
        case IDOK:
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case kMsgRebuild:
        Rebuild();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:   // 閉じても保存はしない(変えた値は、この起動の間だけ有効)
        if(g_dialog.font) DeleteObject(g_dialog.font);
        if(g_dialog.boldFont) DeleteObject(g_dialog.boldFont);
        g_dialog.font = nullptr;
        g_dialog.boldFont = nullptr;
        g_dialog.hwnd = nullptr;
        if(HWND owner = GetWindow(hwnd, GW_OWNER)) SetActiveWindow(owner);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

bool ConfirmResetTerminal(HWND owner) {
    return MessageBoxW(owner, Tr(L"端末をリセットしますか?\n画面とスクロールバッファを消し、色やモードを初期状態に戻します。",
                                 L"Reset the terminal?\nThis clears the screen and the scrollback, and restores colors and modes."),
                       Tr(L"端末のリセット", L"Reset terminal"), MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK;
}

bool ConfirmClose(HWND owner, const std::wstring& programs) {
    std::wstring text = std::wstring(Tr(L"実行中のプログラムがあります。閉じると終了します。\n\n",
                                        L"These programs are still running and will be ended:\n\n")) +
        programs + Tr(L"\n\nAHRT を閉じますか?", L"\n\nClose AHRT?");
    return MessageBoxW(owner, text.c_str(), L"AHRT", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK;
}

bool SettingsDialogOpen() { return g_dialog.hwnd != nullptr; }

void RefreshSettingsDialog() {
    if(g_dialog.hwnd) SyncControls();
}

void OpenSettingsDialog(HWND owner, AppSettings* settings, SettingsDialogHooks hooks) {
    if(g_dialog.hwnd) {
        SetForegroundWindow(g_dialog.hwnd);
        return;
    }
    // 設定画面の配置は 96 DPI の px で決めてあるので、この窓だけは DPI を気にしない窓として作り、
    // 拡大は Windows に任せる(GDI で描く文字とコントロールは、引き伸ばさずに大きな DPI でくっきり描かれる)。
    // 端末の窓は画面ごとの DPI で自分で描く(マニフェストの PerMonitorV2)
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    struct Restore {
        DPI_AWARENESS_CONTEXT context;
        ~Restore() { if(context) SetThreadDpiAwarenessContext(context); }
    } restore{previous};
    static bool registered = false;
    if(!registered) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS | ICC_TAB_CLASSES};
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
    LOGFONTW bold = metrics.lfMessageFont;
    bold.lfWeight = FW_BOLD;
    g_dialog.boldFont = CreateFontIndirectW(&bold);

    g_dialog.hwnd = CreateWindowExW(kDialogExStyle, L"AhrtSettings", Tr(L"設定", L"Settings"), kDialogStyle,
                                    0, 0, 100, 100, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if(!g_dialog.hwnd) return;
    g_dialog.page = 0;   // 開くときは「見た目」から
    int clientH = CreateControls();
    SyncControls();

    // 大きさを中身に合わせ、上端を端末の窓の上端にそろえて、左右は端末の窓の中央に置く。
    // 画面(作業領域)からはみ出すなら、中に収める(タイトルバーが画面の外に出ないように、上端を優先)
    RECT r{0, 0, kClientWidth, clientH};
    AdjustWindowRectEx(&r, kDialogStyle, FALSE, kDialogExStyle);
    int w = r.right - r.left, h = r.bottom - r.top;
    RECT ownerRect;
    GetWindowRect(owner, &ownerRect);
    int x = (ownerRect.left + ownerRect.right - w) / 2, y = ownerRect.top;
    MONITORINFO monitor{sizeof(monitor)};
    if(GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const RECT& work = monitor.rcWork;
        x = std::max((int)work.left, std::min(x, (int)work.right - w));
        y = std::max((int)work.top, std::min(y, (int)work.bottom - h));
    }
    FitWindow(clientH, true, x, y);
    ShowWindow(g_dialog.hwnd, SW_SHOW);
    // 最初はタブの帯にフォーカスを置く(← → でタブを切り替える。フォントの一覧に置くと、最初の ← → で
    // フォントが変わってしまう)。Tab キーで中身へ進む
    SetFocus(GetDlgItem(g_dialog.hwnd, kIdTabs));
}

bool SettingsDialogMessage(MSG* message) {
    return g_dialog.hwnd && IsDialogMessageW(g_dialog.hwnd, message);
}

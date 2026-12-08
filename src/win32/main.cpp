// SPDX-License-Identifier: Apache-2.0
// main.cpp — Windows の層の入り口: 窓・メッセージループ・キーとマウス・IME・クリップボード・システムメニュー。
// アプリの中身(入力をどうシェルへ送るか、フレームの進め方など)は中核の App(../app.h)が決める。
// ここは Windows の出来事を App の呼び出しに読み替え、描画(Renderer)とシェル(PseudoConsole)をつなぐ
#include "win32.h"
#include <imm.h>
#include <commctrl.h>
#include "../app.h"
#include "../unicode.h"
#include "conpty.h"
#include "renderer.h"
#include "settings_dialog.h"
#include "lang.h"

constexpr UINT kSysCommandSettings = 0x0010;   // システムメニューの「設定」(下位4ビットは使えない)
constexpr UINT kSysCommandCopy = 0x0020;       // システムメニューの「コピー」
constexpr UINT kSysCommandPaste = 0x0030;      // システムメニューの「貼り付け」

struct Win32State {
    App app;
    PseudoConsole conpty;
    Renderer renderer;
    std::wstring shellOverride;  // 起動時の引数で指定したシェル(空なら設定のシェル)
    wchar_t highSurrogate = 0;   // WM_CHAR で届いたサロゲートペアの前半
    bool inSizeMove = false;     // 窓をドラッグで動かす・大きさを変えている最中
    UINT dpi = USER_DEFAULT_SCREEN_DPI;   // 窓のある画面の DPI(96 = 拡大率 100%)
} g;

// WM_CHAR で届く UTF-16 の1単位をコードポイントにする。
// サロゲートペアの前半なら保持して 0 を返し、後半が来たときに組み合わせる。
char32_t ReceiveChar(wchar_t unit) {
    if(unit >= 0xD800 && unit <= 0xDBFF) {
        g.highSurrogate = unit;
        return 0;
    }
    if(unit >= 0xDC00 && unit <= 0xDFFF) {
        if(!g.highSurrogate) return 0;
        char32_t cp = 0x10000 + (((char32_t)g.highSurrogate - 0xD800) << 10) + (unit - 0xDC00);
        g.highSurrogate = 0;
        return cp;
    }
    g.highSurrogate = 0;
    return unit;
}

// Windows の仮想キーを、中核のキーの名前にする(特殊キーでなければ Key::None)
Key KeyFromVirtualKey(WPARAM vk) {
    switch(vk) {
    case VK_UP: return Key::Up;
    case VK_DOWN: return Key::Down;
    case VK_RIGHT: return Key::Right;
    case VK_LEFT: return Key::Left;
    case VK_HOME: return Key::Home;
    case VK_END: return Key::End;
    case VK_INSERT: return Key::Insert;
    case VK_DELETE: return Key::Delete;
    case VK_PRIOR: return Key::PageUp;
    case VK_NEXT: return Key::PageDown;
    case VK_F1: return Key::F1;
    case VK_F2: return Key::F2;
    case VK_F3: return Key::F3;
    case VK_F4: return Key::F4;
    case VK_F5: return Key::F5;
    case VK_F6: return Key::F6;
    case VK_F7: return Key::F7;
    case VK_F8: return Key::F8;
    case VK_F9: return Key::F9;
    case VK_F10: return Key::F10;
    case VK_F11: return Key::F11;
    case VK_F12: return Key::F12;
    case VK_TAB: return Key::Tab;
    case VK_BACK: return Key::Backspace;
    case VK_RETURN: return Key::Enter;
    case VK_ESCAPE: return Key::Escape;
    default: return Key::None;
    }
}

// 特殊キーを App へ渡す。送ったキーが WM_CHAR も生んでいたら(Enter の CR、Backspace の DEL など)、
// 同じキーを二重に送らないよう、それを捨てる
bool SendKey(HWND hwnd, WPARAM vk, KeyModifiers mods) {
    Key key = KeyFromVirtualKey(vk);
    if(key == Key::None || !g.app.KeyDown(key, mods)) return false;
    if(key == Key::Enter || key == Key::Backspace || key == Key::Tab || key == Key::Escape) {   // 文字も生むキーだけ
        MSG pending;
        PeekMessageW(&pending, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);
    }
    return true;
}

// どれかのキーがいま押されているか(マウスのボタンは数えない)
bool AnyKeyDown() {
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
bool SlowKeyDown(SlowKey key) {
    if(key == SlowKey::RightCtrl) return (GetKeyState(VK_RCONTROL) & 0x8000) != 0;
    if(key == SlowKey::LeftCtrl) return (GetKeyState(VK_LCONTROL) & 0x8000) != 0;
    return false;
}

// ---------------------------------------------------------------------------
// ウィンドウのリサイズ
// ---------------------------------------------------------------------------
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
constexpr int kMinColumns = App::kMinColumns;
constexpr int kMinRows = App::kMinRows;

// 枠(タイトルバー・境界)の大きさ。クライアント領域 0×0 のウィンドウの矩形
RECT WindowFrame() {
    RECT frame{0, 0, 0, 0};
    AdjustWindowRectExForDpi(&frame, kWindowStyle, FALSE, 0, g.dpi);   // 枠の太さも画面の DPI で変わる
    return frame;
}

// ドラッグ中の矩形を、セルの整数倍(かつ最小の桁数・行数以上)にそろえる。動かしている辺だけを動かす
void SnapSizingRect(WPARAM edge, RECT& r) {
    const CellMetrics& cell = g.app.cell;
    RECT frame = WindowFrame();
    int frameW = (int)(frame.right - frame.left), frameH = (int)(frame.bottom - frame.top);
    int cols = std::max(kMinColumns, (int)(r.right - r.left - frameW + cell.width / 2) / cell.width);
    int rows = std::max(kMinRows, (int)(r.bottom - r.top - frameH + cell.height / 2) / cell.height);
    int w = cols * cell.width + frameW, h = rows * cell.height + frameH;
    if(edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r.left = r.right - w;
    else r.right = r.left + w;
    if(edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r.top = r.bottom - h;
    else r.bottom = r.top + h;
}

// 小さな札(ツールチップ)を、矩形 around(画面座標)の中央に出す。text が空なら隠す
void ShowTip(HWND hwnd, const wchar_t* message, const RECT& around) {
    static HWND tip = nullptr;
    static wchar_t text[64];
    TTTOOLINFOW info{};
    info.cbSize = sizeof(info);
    info.uFlags = TTF_TRACK | TTF_ABSOLUTE;
    info.hwnd = hwnd;
    info.uId = 1;
    info.lpszText = text;
    if(!tip) {
        tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                              0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if(!tip) return;
        SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&info);
    }
    if(!message || !*message) {   // 隠す
        SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&info);
        return;
    }
    wcsncpy(text, message, std::size(text) - 1);
    SendMessageW(tip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&info);
    SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&info);
    RECT tipRect;
    GetWindowRect(tip, &tipRect);
    int x = (around.left + around.right - (tipRect.right - tipRect.left)) / 2;
    int y = (around.top + around.bottom - (tipRect.bottom - tipRect.top)) / 2;
    SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
}

// リサイズ中に、桁数×行数を札で、ドラッグ中のウィンドウの中央に出す。
// window はドラッグ中の矩形(画面座標。セルの整数倍にそろえた後のもの)
void ShowSizeTip(HWND hwnd, const RECT& window) {
    RECT frame = WindowFrame();
    int cols = std::max(kMinColumns, (int)(window.right - window.left - (frame.right - frame.left)) / g.app.cell.width);
    int rows = std::max(kMinRows, (int)(window.bottom - window.top - (frame.bottom - frame.top)) / g.app.cell.height);
    wchar_t text[64];
    swprintf(text, std::size(text), L"%d × %d", cols, rows);
    ShowTip(hwnd, text, window);
}

void HideSizeTip(HWND hwnd) {
    ShowTip(hwnd, nullptr, RECT{});
}

// Ctrl+ホイールなどで値を変えたとき: 値を札でウィンドウの中央に出し、kValueTipMs 後に消す
constexpr UINT_PTR kTimerHideTip = 1;
constexpr UINT kValueTipMs = 1200;
void ShowValueTip(HWND hwnd, const wchar_t* text) {
    RECT window;
    GetWindowRect(hwnd, &window);
    ShowTip(hwnd, text, window);
    SetTimer(hwnd, kTimerHideTip, kValueTipMs, nullptr);
}

// ---------------------------------------------------------------------------
// クリップボード
// ---------------------------------------------------------------------------
void CopySelectionToClipboard(HWND hwnd) {
    std::wstring text = g.app.SelectedText();
    if(text.empty() || !OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if(HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if(void* dest = GlobalLock(memory)) {
            memcpy(dest, text.c_str(), bytes);
            GlobalUnlock(memory);
            if(!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
}

void PasteFromClipboard(HWND hwnd) {
    if(!OpenClipboard(hwnd)) return;
    std::wstring text;
    if(HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if(auto* source = static_cast<const wchar_t*>(GlobalLock(data))) {
            text = source;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    g.app.Paste(text);
}

// ---------------------------------------------------------------------------
// 設定
// ---------------------------------------------------------------------------
void PlaceImeWindows(HWND hwnd);

// 設定のフォントから、セルの大きさを測る。設定の文字の大きさと行間は拡大率 100%(96 DPI)のときの px なので、
// 窓のある画面の DPI に合わせた px にしてから測る(150% の画面なら 1.5 倍の px で、くっきり描く)。
// 効果の大きさはセルの大きさに合わせて伸び縮みする(CellMetrics::Scale())ので、DPI にもそのまま付いてくる
CellMetrics CellFromSettings() {
    const AppSettings& s = g.app.settings;
    return Renderer::MeasureCell(s.fontName, s.wideFontName, MulDiv(s.fontSize, (int)g.dpi, USER_DEFAULT_SCREEN_DPI),
                                 MulDiv(s.lineGap, (int)g.dpi, USER_DEFAULT_SCREEN_DPI));
}

// 設定のフォント(または画面の DPI)が変わっていたら、描画・表示に渡し、桁数・行数はそのままでウィンドウの大きさを変える。
// 最大化中、または画面に収まらないときは、ウィンドウの大きさに合わせて桁数・行数のほうが変わる。
// suggested: 拡大率の違う画面へ移ったときに Windows が勧める位置(その左上に置く)
void ApplyFont(HWND hwnd, const RECT* suggested = nullptr) {
    int cols = g.app.screen.Columns(), rows = g.app.screen.Rows();
    if(!g.app.SetCell(CellFromSettings()) && !suggested) return;
    const CellMetrics& cell = g.app.cell;

    if(!IsZoomed(hwnd)) {
        RECT frame = WindowFrame();
        int w = cols * cell.width + (frame.right - frame.left);
        int h = rows * cell.height + (frame.bottom - frame.top);
        RECT window;
        if(suggested) window = *suggested;
        else GetWindowRect(hwnd, &window);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            // 画面に収まるように、はみ出す分は桁数・行数を減らす(セルの整数倍にそろえたまま)
            const RECT& work = monitor.rcWork;
            int maxW = work.right - work.left, maxH = work.bottom - work.top;
            while(w > maxW && cols > kMinColumns) { --cols; w -= cell.width; }
            while(h > maxH && rows > kMinRows) { --rows; h -= cell.height; }
            // 右や下へはみ出すなら、左上へ寄せる
            window.left = std::max(work.left, std::min(window.left, work.right - w));
            window.top = std::max(work.top, std::min(window.top, work.bottom - h));
        }
        SetWindowPos(hwnd, nullptr, window.left, window.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    // ウィンドウの大きさが変わらなかったとき(最大化中など)も、新しいセルで桁数・行数を決め直す
    RECT client;
    GetClientRect(hwnd, &client);
    g.app.ResizeToClient(client.right, client.bottom);
    if(g.app.ime.active) PlaceImeWindows(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void ShowSettings(HWND hwnd) {
    SettingsDialogHooks hooks;
    hooks.changed = [hwnd] {
        // 設定画面は DPI を気にしない窓なので、その中から呼ばれると座標が 96 DPI に読み替えられてしまう。
        // 端末の窓の大きさは画面の px で決めるので、この間だけ画面ごとの DPI の扱いに戻す
        DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        g_language = g.app.settings.language;
        g.app.ApplySettings();
        ApplyFont(hwnd);
        if(previous) SetThreadDpiAwarenessContext(previous);
    };
    hooks.resetTerminal = [] { g.app.ResetTerminal(); };
    hooks.listFonts = Renderer::ListFonts;
    hooks.currentSize = [](int& columns, int& rows) {
        columns = g.app.screen.Columns();
        rows = g.app.screen.Rows();
    };
    OpenSettingsDialog(hwnd, &g.app.settings, hooks);
}

// ---------------------------------------------------------------------------
// IME(on-the-spot): Windows の IMM から、変換中の文字列・文節・カーソルを読んで App へ渡す
// ---------------------------------------------------------------------------
std::wstring ImmString(HIMC imc, DWORD kind) {
    LONG bytes = ImmGetCompositionStringW(imc, kind, nullptr, 0);
    if(bytes <= 0) return L"";
    std::wstring s(bytes / sizeof(wchar_t), L'\0');
    ImmGetCompositionStringW(imc, kind, s.data(), bytes);
    return s;
}

void UpdateComposition(HWND hwnd, LPARAM flags) {
    HIMC imc = ImmGetContext(hwnd);
    if(!imc) return;
    std::u32string result;
    if(flags & GCS_RESULTSTR) result = Utf16ToCodepoints(ImmString(imc, GCS_RESULTSTR));
    CompositionView next;
    if(flags & GCS_COMPSTR) {
        std::wstring text16 = ImmString(imc, GCS_COMPSTR);
        std::vector<int> index;
        next.text = Utf16ToCodepoints(text16, &index);
        next.active = !next.text.empty();
        next.target.assign(next.text.size(), 0);
        next.clauseStart.assign(next.text.size(), 0);
        if(flags & GCS_COMPATTR) {
            LONG n = ImmGetCompositionStringW(imc, GCS_COMPATTR, nullptr, 0);
            std::vector<BYTE> attr(std::max<LONG>(0, n));
            if(n > 0) ImmGetCompositionStringW(imc, GCS_COMPATTR, attr.data(), n);
            for(size_t k = 0; k < attr.size() && k < text16.size(); ++k) {
                if(attr[k] == ATTR_TARGET_CONVERTED || attr[k] == ATTR_TARGET_NOTCONVERTED)
                    next.target[index[k]] = 1;
            }
        }
        if(flags & GCS_COMPCLAUSE) {
            LONG n = ImmGetCompositionStringW(imc, GCS_COMPCLAUSE, nullptr, 0);
            std::vector<DWORD> clause(std::max<LONG>(0, n) / sizeof(DWORD));
            if(n > 0) ImmGetCompositionStringW(imc, GCS_COMPCLAUSE, clause.data(), n);
            for(DWORD offset : clause)
                if(offset < text16.size()) next.clauseStart[index[offset]] = 1;
        }
        LONG caret16 = (flags & GCS_CURSORPOS) ? ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0)
                                                : (LONG)text16.size();
        next.caret = index[std::clamp<LONG>(caret16, 0, (LONG)text16.size())];
    }
    ImmReleaseContext(hwnd, imc);
    g.app.UpdateComposition((flags & GCS_RESULTSTR) ? &result : nullptr,
                            (flags & GCS_COMPSTR) ? &next : nullptr);
}

// IME のオン・オフ(ひらがななど、IME で文字を作るモードか)。カーソルの色を変える
void UpdateImeOpen(HWND hwnd) {
    bool on = false;
    if(HIMC imc = ImmGetContext(hwnd)) {
        DWORD conversion = 0, sentence = 0;
        on = ImmGetOpenStatus(imc) && ImmGetConversionStatus(imc, &conversion, &sentence) &&
             (conversion & IME_CMODE_NATIVE);
        ImmReleaseContext(hwnd, imc);
    }
    g.app.SetImeOn(on);
}

// IME の候補の窓を、変換中の文節の下へ出す(文字列の行を覆わないように)
void PlaceImeWindows(HWND hwnd) {
    HIMC imc = ImmGetContext(hwnd);
    if(!imc) return;
    const CellMetrics& cell = g.app.cell;

    int col, row;
    g.app.CompositionAnchor(col, row);
    int x = col * cell.width, y = row * cell.height;

    // IME によっては、候補の窓の位置を変換中の窓の位置から決めるので、こちらも合わせておく(窓は出さない)
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = POINT{x, y};
    ImmSetCompositionWindow(imc, &composition);

    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_EXCLUDE;
    candidate.ptCurrentPos = POINT{x, y + cell.height};
    candidate.rcArea = RECT{x, y, x + cell.width * 2, y + cell.height};
    ImmSetCandidateWindow(imc, &candidate);

    LOGFONTW font{};
    font.lfHeight = -cell.wideFontHeight;
    font.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(font.lfFaceName, cell.wideFont.c_str(), LF_FACESIZE - 1);
    ImmSetCompositionFontW(imc, &font);

    ImmReleaseContext(hwnd, imc);
}

// システムメニューに足した項目の言葉を、いまの言語にする(設定画面で言語を変えたら、次に開いたときから)
void SetSystemMenuTexts(HMENU menu) {
    ModifyMenuW(menu, kSysCommandCopy, MF_BYCOMMAND | MF_STRING, kSysCommandCopy,
                Tr(L"コピー(&C)\tCtrl+Shift+C", L"&Copy\tCtrl+Shift+C"));
    ModifyMenuW(menu, kSysCommandPaste, MF_BYCOMMAND | MF_STRING, kSysCommandPaste,
                Tr(L"貼り付け(&P)\tCtrl+Shift+V", L"&Paste\tCtrl+Shift+V"));
    ModifyMenuW(menu, kSysCommandSettings, MF_BYCOMMAND | MF_STRING, kSysCommandSettings,
                Tr(L"設定(&S)…", L"&Settings…"));
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    App& app = g.app;
    switch(message) {
    case WM_CREATE:
        if(!g.renderer.Init(hwnd, app.cell)) {
            MessageBoxW(hwnd, Tr(L"Direct3D 11 / Direct2D / DirectWrite を初期化できませんでした。",
                                 L"Could not initialize Direct3D 11 / Direct2D / DirectWrite."),
                L"Terminal", MB_ICONERROR);
            return -1;
        }
        app.display = &g.renderer;
        app.pty = &g.conpty;
        app.invalidate = [hwnd] { InvalidateRect(hwnd, nullptr, FALSE); };
        app.slowKeyHeld = SlowKeyDown;
        app.anyKeyHeld = AnyKeyDown;
        app.Start();
        {
            const std::wstring& shell = g.shellOverride.empty() ? app.settings.shell : g.shellOverride;
            if(!g.conpty.Start(hwnd, app.screen.Columns(), app.screen.Rows(), shell)) {
                std::wstring text = std::wstring(Tr(L"シェルを起動できませんでした。\n\n", L"Could not start the shell.\n\n")) +
                    shell +
                    Tr(L"\n\nコマンドを確かめてください(設定画面の「シェル」、または起動時の引数)。"
                       L"ConPTY には Windows 10 1809 以降が必要です。",
                       L"\n\nCheck the command (\"Shell\" in the settings, or the command-line argument). "
                       L"ConPTY needs Windows 10 1809 or later.");
                MessageBoxW(hwnd, text.c_str(), L"Terminal", MB_ICONERROR);
                // 設定のシェルが悪いと二度と起動できなくなるので、次回は既定に戻す
                if(g.shellOverride.empty()) {
                    app.settings.shell = AppSettings::DefaultShell();
                    app.settings.Save();
                }
                return -1;
            }
        }
        app.ApplySettings();
        // システムメニュー(タイトルバーの右クリック、Alt+Space)に「コピー」「貼り付け」「設定」を足す
        if(HMENU menu = GetSystemMenu(hwnd, FALSE)) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kSysCommandCopy, L"");
            AppendMenuW(menu, MF_STRING, kSysCommandPaste, L"");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kSysCommandSettings, L"");
            SetSystemMenuTexts(menu);
        }
        return 0;

    case WM_INITMENUPOPUP:
        // システムメニューを開くとき: 言葉をいまの言語にし、
        // 選択が無ければ「コピー」、クリップボードに文字が無ければ「貼り付け」を灰色に
        if(HIWORD(lParam)) {
            HMENU menu = (HMENU)wParam;
            SetSystemMenuTexts(menu);
            EnableMenuItem(menu, kSysCommandCopy, MF_BYCOMMAND | (app.selection.active ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, kSysCommandPaste, MF_BYCOMMAND |
                           (IsClipboardFormatAvailable(CF_UNICODETEXT) ? MF_ENABLED : MF_GRAYED));
        }
        break;

    case WM_SYSCOMMAND:
        switch(wParam & 0xFFF0) {
        case kSysCommandSettings: ShowSettings(hwnd); return 0;
        case kSysCommandCopy: CopySelectionToClipboard(hwnd); return 0;
        case kSysCommandPaste: PasteFromClipboard(hwnd); return 0;
        }
        break;

    case WM_TERMINAL_DATA: {
        auto* packet = reinterpret_cast<OutputPacket*>(lParam);
        app.OnOutput(packet->bytes);
        delete packet;
        return 0;
    }

    case WM_TERMINAL_EXIT:
        DestroyWindow(hwnd);
        return 0;

    case WM_ENTERSIZEMOVE:
        g.inSizeMove = true;
        return 0;

    case WM_EXITSIZEMOVE:
        g.inSizeMove = false;
        HideSizeTip(hwnd);
        return 0;

    case WM_TIMER:
        if(wParam == kTimerHideTip) {
            KillTimer(hwnd, kTimerHideTip);
            if(!g.inSizeMove) HideSizeTip(hwnd);
            return 0;
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZING:
        SnapSizingRect(wParam, *reinterpret_cast<RECT*>(lParam));
        ShowSizeTip(hwnd, *reinterpret_cast<RECT*>(lParam));   // 桁数×行数を札で出す
        return TRUE;

    case WM_SIZE:
        if(wParam == SIZE_MINIMIZED) return 0;
        {
            auto start = App::Clock::now();
            g.renderer.Resize(LOWORD(lParam), HIWORD(lParam));   // 描画先は毎回ウィンドウの大きさに合わせる
            if(FILE* log = App::AnimLog()) {   // 調査用: 描画先の作り直しにかかった時間
                fprintf(log, "resize %dx%dpx: renderer=%.2fms\n", LOWORD(lParam), HIWORD(lParam),
                        std::chrono::duration<double, std::milli>(App::Clock::now() - start).count());
                fflush(log);
            }
        }
        app.ResizeToClient(LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DISPLAYCHANGE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DPICHANGED:
        // 拡大率の違う画面へ移った(または拡大率の設定が変わった): 文字をその DPI で測り直し、
        // 桁数×行数はそのままで窓の大きさを変える(勧められた位置の左上に置く)
        g.dpi = HIWORD(wParam);
        ApplyFont(hwnd, reinterpret_cast<const RECT*>(lParam));
        return 0;

    case WM_CHAR: {
        bool controlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        // Ctrl+Shift+C / Ctrl+Shift+V: コピー・ペースト(Ctrl+C / Ctrl+V はシェルやemacsへ渡す)
        if(controlDown && shiftDown && (wParam == 0x03 || wParam == 0x16)) {
            if(wParam == 0x03) CopySelectionToClipboard(hwnd);
            else PasteFromClipboard(hwnd);
            return 0;
        }
        if(wParam >= 0x20) {
            char32_t cp = ReceiveChar((wchar_t)wParam);
            if(cp) app.TypeChar(cp, controlDown);
            else app.ClearSelection();   // サロゲートペアの前半: 後半を待つ(入力したので選択は解除する)
        } else {
            app.TypeChar((char32_t)wParam, controlDown);
        }
        return 0;
    }

    case WM_KEYDOWN: {
        bool controlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if(wParam == VK_INSERT && shiftDown && !controlDown) {   // Shift+Insert: ペースト
            PasteFromClipboard(hwnd);
            return 0;
        }
        if(wParam == VK_INSERT && controlDown && !shiftDown) {   // Ctrl+Insert: コピー
            CopySelectionToClipboard(hwnd);
            return 0;
        }
        KeyModifiers mods;
        mods.shift = shiftDown;
        mods.control = controlDown;
        SendKey(hwnd, wParam, mods);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        app.wheelRemainder += GET_WHEEL_DELTA_WPARAM(wParam);
        int notches = app.wheelRemainder / WHEEL_DELTA;   // 細かく回るホイールは、1段ぶん溜まってから
        app.wheelRemainder -= notches * WHEEL_DELTA;
        if(notches != 0) {
            WORD keys = GET_KEYSTATE_WPARAM(wParam);
            // Ctrl+Shift+ホイール: 画面の明るさ(トーンカーブの前の倍率)。Ctrl+ホイール: 文字の大きさ。
            // どちらもこの起動の間だけ(保存は設定画面の「保存」で)
            if(keys & MK_CONTROL) {
                AppSettings& s = app.settings;
                wchar_t text[64];
                if(keys & MK_SHIFT) {
                    s.toneBrightness += notches * AppSettings::kToneStep;
                    s.Clamp();
                    app.ApplySettings();
                    swprintf(text, std::size(text), Tr(L"画面の明るさ %d%%", L"Brightness %d%%"), s.toneBrightness);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    s.fontSize += notches;
                    s.Clamp();
                    ApplyFont(hwnd);
                    swprintf(text, std::size(text), Tr(L"文字の大きさ %dpx", L"Font size %dpx"), s.fontSize);
                }
                ShowValueTip(hwnd, text);
                RefreshSettingsDialog();
                return 0;
            }
            POINT p{(short)LOWORD(lParam), (short)HIWORD(lParam)};   // ホイールは画面座標で届く
            ScreenToClient(hwnd, &p);
            int col, row;
            app.CellAt(p.x, p.y, col, row);
            app.Wheel(notches, col, row, (keys & MK_SHIFT) != 0, (keys & MK_CONTROL) != 0);
        }
        return 0;
    }

    // マウス: ドラッグで範囲選択、ダブルクリックで語を選択、右クリックでコピー/ペースト
    case WM_LBUTTONDOWN: {
        int col, row;
        app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
        bool hadSelection = app.selection.active;
        SetCapture(hwnd);
        app.selection.Begin(col, row);
        if(hadSelection) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        int col, row;
        app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
        SelectWordAt(app.screen, col, row, app.selection);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if(app.selection.dragging && (wParam & MK_LBUTTON)) {
            int col, row;
            app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
            bool wasActive = app.selection.active;
            int oldX = app.selection.caretX, oldY = app.selection.caretY;
            app.selection.Update(col, row);
            if(wasActive != app.selection.active || oldX != col || oldY != row)
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if(GetCapture() == hwnd) ReleaseCapture();
        app.selection.dragging = false;
        return 0;

    case WM_RBUTTONUP:
        if(app.selection.active) {
            CopySelectionToClipboard(hwnd);
            app.ClearSelection();
        } else {
            PasteFromClipboard(hwnd);
        }
        return 0;

    case WM_PAINT: {
        // 描くのはメッセージループ(垂直同期に合わせる)。ここでは「描き直しが要る」と覚えるだけ。
        // ただし窓のドラッグ中は Windows 自身のループが回っていて、こちらのループが回らないので、ここで描く
        PAINTSTRUCT paint;
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        app.NeedsDraw();
        if(g.inSizeMove) app.Frame(false);
        return 0;
    }

    case WM_SYSKEYDOWN: {
        // Alt と一緒の特殊キーと、F10(Alt なしでもメニューのキーとして WM_SYSKEYDOWN で届く)
        KeyModifiers mods;
        mods.alt = (lParam & (1 << 29)) != 0;
        mods.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        mods.control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if(wParam == VK_F4 && mods.alt) break;   // Alt+F4: 閉じる(DefWindowProc に任せる)
        if(SendKey(hwnd, wParam, mods)) return 0;
        break;
    }
    case WM_SYSCHAR: {
        if(wParam == L' ') break;   // Alt+Space: システムメニューを開く(DefWindowProc に任せる)
        app.TypeAltChar(ReceiveChar((wchar_t)wParam));
        return 0;
    }
    // IME(on-the-spot): 変換中の窓は出させず、変換中の文字列を自分で描く。
    // WM_IME_STARTCOMPOSITION / WM_IME_COMPOSITION は DefWindowProc に渡さない
    // (渡すと IME の窓が出て、確定した文字が WM_IME_CHAR → WM_CHAR でもう一度届く)
    case WM_IME_SETCONTEXT:
        lParam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
        UpdateImeOpen(hwnd);
        return DefWindowProcW(hwnd, message, wParam, lParam);

    case WM_IME_STARTCOMPOSITION:
        app.StartComposition();
        PlaceImeWindows(hwnd);
        return 0;

    case WM_IME_COMPOSITION:
        UpdateComposition(hwnd, lParam);
        PlaceImeWindows(hwnd);
        return 0;

    case WM_IME_ENDCOMPOSITION:
        app.EndComposition();
        return 0;

    case WM_IME_NOTIFY:
        if(wParam == IMN_OPENCANDIDATE || wParam == IMN_CHANGECANDIDATE) PlaceImeWindows(hwnd);
        if(wParam == IMN_SETOPENSTATUS || wParam == IMN_SETCONVERSIONMODE) UpdateImeOpen(hwnd);
        break;

    case WM_SETFOCUS:
        UpdateImeOpen(hwnd);
        break;

    case WM_DESTROY:
        g.conpty.Stop();
        g.renderer.Release();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand) {
    App& app = g.app;
    // 引数があれば、それを起動するシェルにする(設定より優先。保存はしない)。例: ahrt.exe pwsh.exe -NoLogo
    // 先頭の --defaults は、設定ファイルを読み書きせず既定の設定で動かす印(その後ろがシェル)
    if(commandLine) {
        std::wstring args = commandLine;
        size_t first = args.find_first_not_of(L" \t");
        const std::wstring flag = L"--defaults";
        if(first != std::wstring::npos && args.compare(first, flag.size(), flag) == 0 &&
           (first + flag.size() == args.size() || args[first + flag.size()] == L' ' ||
            args[first + flag.size()] == L'\t')) {
            AppSettings::useFile = false;
            first = args.find_first_not_of(L" \t", first + flag.size());
        }
        if(first != std::wstring::npos) g.shellOverride = args.substr(first);
    }
    app.settings.Load();
    g_language = app.settings.language;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};   // リサイズ中の札(ツールチップ)
    InitCommonControlsEx(&controls);
    // 窓が出る画面はまだ分からないので、主の画面の DPI で測っておく(違う画面に出たら、作った後で測り直す)
    g.dpi = GetDpiForSystem();
    app.cell = CellFromSettings();   // 窓の大きさを決めるため、窓を作る前に測る

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_DBLCLKS;   // ダブルクリックで語を選択
    windowClass.lpfnWndProc = WndProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"AhrtTerminal";
    windowClass.hCursor = LoadCursor(nullptr, IDC_IBEAM);
    // アイコン(ahrt.rc の 1 番): 大きいほうと、タイトルバー用の小さいほう
    windowClass.hIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    windowClass.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&windowClass);

    // クライアント領域がちょうど設定の桁数×行数になる大きさで作る。
    // 画面も先にその大きさにしておく(シェルを、初めからその大きさで起動する)
    app.screen.Resize(app.settings.columns, app.settings.rows);
    RECT frame = WindowFrame();
    HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName,
        L"AHRT", kWindowStyle,
        CW_USEDEFAULT, CW_USEDEFAULT,
        app.settings.columns * app.cell.width + (frame.right - frame.left),
        app.settings.rows * app.cell.height + (frame.bottom - frame.top),
        nullptr, nullptr, instance, nullptr);
    if(!hwnd) return 1;
    // 主の画面とは拡大率の違う画面に出たら、その DPI で測り直す(桁数×行数はそのまま)
    if(UINT dpi = GetDpiForWindow(hwnd); dpi && dpi != g.dpi) {
        g.dpi = dpi;
        ApplyFont(hwnd);
    }

    ShowWindow(hwnd, showCommand);
    UpdateWindow(hwnd);

    // メッセージループ: 描くものがあるとき(画面の内容が変わった、アニメーション中、描き直しが要る)は、
    // スワップチェーンが「次のフレームを描いてよい」と合図するのを待って1フレーム描く(垂直同期、
    // 溜めるフレームは1枚)。描くものが無いときは、メッセージだけを待つ(CPU を使わない)
    for(;;) {
        bool want = app.WantsFrame();
        HANDLE wait = g.renderer.FrameWaitHandle();
        DWORD count = (want && wait) ? 1 : 0;
        DWORD timeout = !want ? INFINITE : (wait ? INFINITE : 16);   // 合図が無い環境では約16msごと
        // 同期出力を待っている間は描かない。l が来ないまま待ち時間が切れたら起きて描く
        if(!want && app.SyncWaitMs() >= 0) timeout = (DWORD)app.SyncWaitMs();
        DWORD result = MsgWaitForMultipleObjectsEx(count, count ? &wait : nullptr, timeout,
                                                   QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if((count && result == WAIT_OBJECT_0) || result == WAIT_TIMEOUT) {
            app.Frame(count && result == WAIT_OBJECT_0);   // 合図を待って来たのなら、もう待たない
            continue;
        }
        MSG message;
        while(PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if(message.message == WM_QUIT) return (int)message.wParam;
            if(SettingsDialogMessage(&message)) continue;   // 設定画面のキー操作(Tab、Esc)
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

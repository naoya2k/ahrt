// SPDX-License-Identifier: Apache-2.0
// main.cpp — Windows の層の入り口: 窓・メッセージループ・キーとマウス・IME・クリップボード・システムメニュー。
// アプリの中身(入力をどうシェルへ送るか、フレームの進め方など)はコアロジックの App(../app.h)が決める。
// ここは Windows の出来事を App の呼び出しに読み替え、描画(Renderer)とシェル(PseudoConsole)をつなぐ
#include "win32.h"
#include <imm.h>
#include <commctrl.h>
#include <shlobj.h>
#include "../app.h"
#include "../unicode.h"
#include "conpty.h"
#include "renderer.h"
#include "capture.h"
#include "settings_dialog.h"
#include "lang.h"

// システムメニューに足す項目と、右クリックのメニューの項目(システムメニューでは下位4ビットは使えない)
constexpr UINT kSysCommandSettings = 0x0010;   // 「設定」
constexpr UINT kSysCommandCopy = 0x0020;       // 「コピー」
constexpr UINT kSysCommandPaste = 0x0030;      // 「貼り付け」
constexpr UINT kSysCommandReset = 0x0040;      // 「端末のリセット」
constexpr UINT kSysCommandRecord = 0x0050;     // 「記録を始める」「記録を止める」
constexpr UINT kSysCommandNewWindow = 0x0060;  // 「新しいウインドウ」

struct Win32State {
    App app;
    PseudoConsole conpty;
    Renderer renderer;
    std::wstring shellOverride;  // 起動時の引数で指定したシェル(空なら設定のシェル)
    wchar_t highSurrogate = 0;   // WM_CHAR で届いたサロゲートペアの前半
    std::wstring captureDir;     // Ctrl+Shift+F12 の保存先(空ならピクチャ\AHRT。起動時の --capture-dir)
    std::wstring recordPath;     // 起動したときから記録するファイル(起動時の --record。空なら記録しない)
    std::wstring recordingPath;  // いま記録しているファイル
    std::wstring playPath;       // 再生する記録(起動時の --play。空なら、ふつうにシェルを起動する)
    Cast playCast;               // 読み込んだ記録(窓を作るときに App へ渡す)
    std::wstring exportDir;      // 書き出し: 再生を 1 フレームずつ PNG にするフォルダ(起動時の --export。--play と使う)
    int exportFps = 60;          // 書き出しの 1 秒あたりのフレーム数(--fps)
    int exportFrame = 0, exportTotal = 0;   // 書き出したフレームの数と、全体の見込み(タイトルに出す)
    int exportPreroll = 0;       // 書き出し: 始めの位置(--ss)の前に、書かずに進めるフレームの数(アニメーションを追いつかせる)
    double playStart = 0;        // 再生を始める位置(秒。--ss)
    double playLength = -1;      // 再生する長さ(秒。--t。負なら最後まで)
    bool minimapDragging = false;   // ミニマップの上で左ボタンを押して、ドラッグしている
    bool minimapBar = false;        // 押したのは、横の全体のバー
    bool selecting = false;      // 左ボタンを端末の中で押した(離したら、選んだ範囲をコピーする)
    // 直前のダブルクリックの時刻と位置(トリプルクリックの判定用。Windows はダブルクリックまでしか知らせない)
    LONG doubleClickTime = 0;
    POINT doubleClickPos{};
    bool doubleClicked = false;
    int reportedButtons = 0;     // 押し下げをアプリへ報告したボタン(1 = 左, 2 = 中, 4 = 右)。離しも報告する
    bool inSizeMove = false;     // 窓をドラッグで動かす・大きさを変えている最中
    UINT dpi = USER_DEFAULT_SCREEN_DPI;   // 窓のある画面の DPI(96 = 拡大率 100%)
    // 拡大率の違う画面へ移る途中(WM_GETDPISCALEDSIZE から WM_DPICHANGED まで)。この間に届く WM_SIZE は、
    // 新しい拡大率の大きさなのに、セルはまだ古い。桁数・行数を決め直さず、移る前のものを覚えておく
    bool dpiPending = false;
    int dpiColumns = 0, dpiRows = 0;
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

// Windows の仮想キーを、コアロジックのキーの名前にする(特殊キーでなければ Key::None)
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
// IME の変換中の文字列があるか。あるときに IME が受け取らずに通したキー(Ctrl+B など)は、シェルへ送らない。
// 送ると、シェルのカーソルが動いて、変換中の文字列の置き場所と、確定した文字の入る場所がずれる。
// 変換中の文字を直そうとして押したキーなので、IME が使わないなら何もしないのがよい。
// 端末自身の操作(コピー・貼り付け・キャプチャなど)は、この手前で扱うので効く
bool DropKeyWhileComposing(const char* kind, WPARAM key) {
    if(!g.app.ime.active || g.app.ime.text.empty()) return false;
    if(FILE* log = App::AnimLog()) {
        fprintf(log, "ime drop %s 0x%02x\n", kind, (unsigned)key);
        fflush(log);
    }
    return true;
}

bool SendKey(HWND hwnd, WPARAM vk, KeyModifiers mods) {
    if(KeyFromVirtualKey(vk) != Key::None && DropKeyWhileComposing("key", vk)) return true;
    Key key = KeyFromVirtualKey(vk);
    if(key == Key::None || !g.app.KeyDown(key, mods)) return false;
    if(key == Key::Enter || key == Key::Backspace || key == Key::Tab || key == Key::Escape) {   // 文字も生むキーだけ
        MSG pending;
        PeekMessageW(&pending, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);
    }
    return true;
}

// Ctrl を押しながらのキーで、OS が文字を作らなかったもの(日本語のキーボードでは Ctrl+Alt+キーはどれも、
// Ctrl+% や Ctrl+; なども文字にならない)を、Ctrl・Alt を外したときの文字として App::KeyWithoutChar へ渡す。
// AltGr で文字ができる配列(ドイツ語の Ctrl+Alt+Q = @ など)では WM_CHAR が来るので、ここでは何もしない
bool SendKeyWithoutChar(HWND hwnd, WPARAM vk, LPARAM lParam) {
    if((GetKeyState(VK_CONTROL) & 0x8000) == 0) return false;
    switch(vk) {
    case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL:
    case VK_RCONTROL: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
        return false;
    default: break;
    }
    MSG pending;
    if(PeekMessageW(&pending, hwnd, WM_CHAR, WM_DEADCHAR, PM_NOREMOVE) ||
       PeekMessageW(&pending, hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_NOREMOVE))
        return false;
    KeyModifiers mods;
    mods.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    mods.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    mods.control = true;
    BYTE state[256] = {};
    if(mods.shift) state[VK_SHIFT] = 0x80;
    state[VK_CAPITAL] = (BYTE)(GetKeyState(VK_CAPITAL) & 1);
    wchar_t buf[4];
    // 4: キーボードの状態(デッドキー)を変えない(Windows 10 1607 以降)
    int n = ToUnicodeEx((UINT)vk, (lParam >> 16) & 0xFF, state, buf, 4, 4, GetKeyboardLayout(0));
    if(n != 1 || buf[0] < 0x20) return false;
    if(DropKeyWhileComposing("key", vk)) return true;
    return g.app.KeyWithoutChar(buf[0], mods);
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
RECT WindowFrame(UINT dpi = g.dpi) {
    RECT frame{0, 0, 0, 0};
    AdjustWindowRectExForDpi(&frame, kWindowStyle, FALSE, 0, dpi);   // 枠の太さも画面の DPI で変わる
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
    static wchar_t text[256];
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

// 打っている所を隠さない札: ふだんはウィンドウの中央に出す。カーソルの行が中央の近く(上下 kTipAvoidRows 行)にあれば、
// 窓の中の下寄り(下端から kTipBottomRows 行の所)の中央に出す
constexpr int kTipAvoidRows = 3, kTipBottomRows = 3;
void ShowValueTipAvoidingCursor(HWND hwnd, const wchar_t* text) {
    RECT client;
    GetClientRect(hwnd, &client);
    const int cellH = std::max(1, g.app.cell.height);
    const int center = (client.top + client.bottom) / 2;
    const int cursorTop = g.app.screen.CursorY() * cellH;
    const bool nearCenter = g.app.screen.ViewOffset() == 0 &&
                            cursorTop + cellH > center - kTipAvoidRows * cellH &&
                            cursorTop < center + kTipAvoidRows * cellH;
    if(!nearCenter) {
        ShowValueTip(hwnd, text);
        return;
    }
    const int y = std::min(std::max(center + kTipAvoidRows * cellH, (int)client.bottom - kTipBottomRows * cellH),
                           (int)client.bottom - cellH);   // 小さな窓でも窓の中に
    POINT topLeft{client.left, y}, bottomRight{client.right, y};
    ClientToScreen(hwnd, &topLeft);
    ClientToScreen(hwnd, &bottomRight);
    ShowTip(hwnd, text, RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y});
    SetTimer(hwnd, kTimerHideTip, kValueTipMs, nullptr);
}

// ---------------------------------------------------------------------------
// クリップボード
// ---------------------------------------------------------------------------
// 改行を、Windows のクリップボードの決まりの CR LF にそろえる(LF だけ・CR だけの改行を CR LF に。CR LF はそのまま)。
// 範囲選択のコピーも OSC 52 も、OS に依らない部分では LF のまま作り、ここで合わせる
std::wstring ToCrLf(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size() + text.size() / 16);
    for(size_t i = 0; i < text.size(); ++i) {
        if(text[i] == L'\r') {
            out += L"\r\n";
            if(i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        } else if(text[i] == L'\n') {
            out += L"\r\n";
        } else {
            out += text[i];
        }
    }
    return out;
}

bool SetClipboardText(HWND hwnd, const std::wstring& lfText) {
    if(lfText.empty() || !OpenClipboard(hwnd)) return false;
    const std::wstring text = ToCrLf(lfText);
    EmptyClipboard();
    bool ok = false;
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if(HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if(void* dest = GlobalLock(memory)) {
            memcpy(dest, text.c_str(), bytes);
            GlobalUnlock(memory);
            ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
            if(!ok) GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
    return ok;
}

// アプリがクリップボードに書いた(OSC 52): クリップボードに入れ、何文字入れたかを札で知らせる
// (知らないうちにクリップボードが書き換わらないように)
void SetClipboardFromApp(HWND hwnd, const std::wstring& text) {
    if(!SetClipboardText(hwnd, text)) return;
    size_t chars = 0;
    for(size_t i = 0; i < text.size(); ++i) {
        const wchar_t unit = text[i];
        if(unit >= 0xDC00 && unit <= 0xDFFF) continue;                                  // サロゲートの後半は数えない
        if(unit == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') continue;     // CR LF は1文字
        ++chars;
    }
    std::wstring tip = Tr(L"アプリがクリップボードにコピーしました(", L"App copied to the clipboard (") +
                       std::to_wstring(chars) + Tr(L" 文字)", chars == 1 ? L" character)" : L" characters)");
    ShowValueTipAvoidingCursor(hwnd, tip.c_str());
}

void CopySelectionToClipboard(HWND hwnd) {
    SetClipboardText(hwnd, g.app.SelectedText());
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
CellMetrics CellFromSettings(UINT dpi = g.dpi) {
    const AppSettings& s = g.app.settings;
    return Renderer::MeasureCell(s.fontName, s.wideFontName, MulDiv(s.fontSize, (int)dpi, USER_DEFAULT_SCREEN_DPI),
                                 MulDiv(s.lineGap, (int)dpi, USER_DEFAULT_SCREEN_DPI));
}

// 設定のフォント(または画面の DPI)が変わっていたら、描画・表示に渡し、桁数・行数はそのままでウィンドウの大きさを変える。
// 最大化中、または画面に収まらないときは、ウィンドウの大きさに合わせて桁数・行数のほうが変わる。
// suggested: 拡大率の違う画面へ移ったときに Windows が勧める位置(その左上に置く)
void ApplyFont(HWND hwnd, const RECT* suggested = nullptr) {
    int cols = g.app.screen.Columns(), rows = g.app.screen.Rows();
    if(g.dpiPending) {
        cols = g.dpiColumns;
        rows = g.dpiRows;
    }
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
        HMONITOR screen = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                                    : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        // ドラッグで画面の境をまたいでいる間は、はみ出していてもそのまま。ここで寄せると、
        // 元の画面へ押し戻して、拡大率の変更が何度も行き来する
        if(!(suggested && g.inSizeMove) && GetMonitorInfoW(screen, &monitor)) {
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

// ウィンドウのタイトルを、設定の形(titleFormat / titleFormatEmpty)で組み立てて付ける。
// アプリが付けたタイトル・大きさ・HDR・設定のどれかが変わったときに呼ぶ(同じなら付け直さない)
void UpdateTitle(HWND hwnd) {
    const std::wstring& appTitle = g.app.AppTitle();
    wchar_t size[32], hdr[64] = L"";
    swprintf(size, std::size(size), L"%d×%d", g.app.screen.Columns(), g.app.screen.Rows());
    if(g.renderer.HdrActive()) swprintf(hdr, std::size(hdr), L"  ·  HDR %.0f nit", g.renderer.HdrPeakNits());
    std::wstring title = FormatTitle(appTitle.empty() ? g.app.settings.titleFormatEmpty : g.app.settings.titleFormat,
                                     {{L"title", appTitle}, {L"size", size}, {L"app", L"AHRT"}, {L"hdr", hdr}});
    if(title.find_first_not_of(L" \t") == std::wstring::npos) title = L"AHRT";
    // 書き出し中は、進み具合を先頭に出す
    if(!g.exportDir.empty()) {
        wchar_t progress[96];
        swprintf(progress, std::size(progress), Tr(L"⏺ 書き出し中 %d / %d フレーム", L"⏺ Exporting %d / %d frames"),
                 g.exportFrame, g.exportTotal);
        title = std::wstring(progress) + L"  ·  " + title;
    } else if(g.app.Playing()) {   // 再生中は、再生の状態を先頭に出す
        const wchar_t* state = g.app.PlaybackEnded() ? Tr(L"■ 再生終了", L"■ Ended")
                             : g.app.PlaybackPaused() ? Tr(L"⏸ 一時停止(Space で再開)", L"⏸ Paused (Space to resume)")
                                                      : Tr(L"▶ 再生中", L"▶ Playing");
        title = std::wstring(state) + L"  ·  " + title;
    }
    // 記録している間は、いつも先頭に出す(画面に出たものがファイルに残っていることを忘れないよう)
    if(g.app.recorder.Active()) title = std::wstring(L"● ") + Tr(L"記録中", L"REC") + L"  ·  " + title;
    wchar_t current[600];
    GetWindowTextW(hwnd, current, (int)std::size(current));
    if(title != current) SetWindowTextW(hwnd, title.c_str());
}

// HDR で出すかを決め直す(窓が別の画面へ移った・画面の設定が変わった・設定を読み直した)。
// 切り替わったら、Renderer が窓の右上に札を数秒出す。タイトルにもずっと出し、調査用の記録にも書く
void RefreshHdr(HWND hwnd) {
    bool changed = g.renderer.RefreshHdr();
    if(FILE* log = App::AnimLog()) {
        fprintf(log, "hdr active=%d white=%.0fnit peak=%.0fnit changed=%d\n", g.renderer.HdrActive() ? 1 : 0,
                g.renderer.HdrWhiteNits(), g.renderer.HdrPeakNits(), changed ? 1 : 0);
        fflush(log);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateTitle(hwnd);   // タイトルの {hdr} にも出す(ずっと見える場所に)
}

// ミニマップのドラッグ: 地図の上なら、指した行が画面の真ん中に来る。横のバーなら、全体の中のその場所へ飛ぶ
void MinimapDrag(int y) {
    const float at = y - g.renderer.MinimapTop(), height = g.renderer.MinimapHeight();
    if(g.minimapBar) g.app.DragMinimapBar(at / height);
    else g.app.DragMinimap(at, height);
}

// ミニマップの上で左ボタンを押した。ミニマップの上でなければ false
bool MinimapPress(HWND hwnd, int x, int y) {
    const Renderer::MinimapPart part = g.renderer.MinimapAt(x, y);
    if(part == Renderer::kNoMinimap) return false;
    SetCapture(hwnd);
    g.minimapDragging = true;
    g.minimapBar = part == Renderer::kMinimapBar;
    g.renderer.SetMinimapDragging(true);
    MinimapDrag(y);
    return true;
}

// マウスのメッセージの修飾キー(Alt は wParam に無いので、キーの状態から)
KeyModifiers MouseModifiers(WPARAM wParam) {
    KeyModifiers mods;
    mods.shift = (wParam & MK_SHIFT) != 0;
    mods.control = (wParam & MK_CONTROL) != 0;
    mods.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    return mods;
}

// マウスの下に、つかめる選択の端があるか(Selection::End)。変わったら、端を光らせる・消すために描き直す。
// アプリがマウスを使っている間は、Shift を押しているときだけつかめる。ミニマップの上ではつかめない
int UpdateHotEnd(HWND hwnd, int x, int y) {
    Selection& selection = g.app.selection;
    if(selection.dragging) return selection.hotEnd;
    const bool blocked = g.minimapDragging || g.reportedButtons != 0 ||
                         g.app.MouseReporting((GetKeyState(VK_SHIFT) & 0x8000) != 0) ||
                         g.renderer.MinimapAt(x, y) != Renderer::kNoMinimap;
    const int end = blocked ? (int)Selection::kNoEnd : g.app.SelectionEndAt(x, y);
    if(end != selection.hotEnd) {
        selection.hotEnd = end;
        InvalidateRect(hwnd, nullptr, FALSE);
        if(end) {   // 窓の外へ出たら消す
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        }
    }
    return end;
}

// マウスのボタン(0 = 左, 1 = 中, 2 = 右)の押し下げ・離しを、アプリが求めていれば報告する。報告したら true。
// 押し下げを報告したボタンは、離しも必ず報告する(その間に Shift を押したり、モードが変わったりしても)。
// 押している間は窓の外へ出ても届くよう、マウスを捕まえる
bool ReportMouseButton(HWND hwnd, int button, bool down, WPARAM wParam, LPARAM lParam) {
    int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
    int col, row;
    g.app.CellAt(x, y, col, row);
    KeyModifiers mods = MouseModifiers(wParam);
    int bit = 1 << button;
    if(!down) {
        if(!(g.reportedButtons & bit)) return false;
        g.reportedButtons &= ~bit;
        mods.shift = false;
        g.app.MouseButton(button, false, col, row, mods, x, y);
        if(g.reportedButtons == 0 && GetCapture() == hwnd) ReleaseCapture();
        return true;
    }
    if(!g.app.MouseButton(button, true, col, row, mods, x, y)) return false;
    g.reportedButtons |= bit;
    g.doubleClicked = false;   // アプリへ送ったクリックは、トリプルクリックに数えない
    SetCapture(hwnd);
    return true;
}

// Ctrl+Shift+F5: settings.ini を読み直して、すぐ反映する([tuning] の値を試しながら変えるため)。
// 設定画面が開いている間は読み直さない(保存していない変更を、ファイルの値で上書きしてしまうため)。
// 窓の大きさ(桁数×行数)は今のまま。起動するシェルの変更は、次に起動したときから
void ReloadSettings(HWND hwnd) {
    if(!AppSettings::useFile) {
        ShowValueTip(hwnd, Tr(L"既定の設定で起動しているので、読み直す設定ファイルはありません",
                              L"Started with defaults: there is no settings file to reload"));
        return;
    }
    if(SettingsDialogOpen()) {
        ShowValueTip(hwnd, Tr(L"設定画面を閉じてから読み直してください", L"Close the settings window to reload"));
        return;
    }
    AppSettings fresh;
    fresh.Load();
    g.app.settings = fresh;
    g_language = g.app.settings.language;
    g.app.ApplySettings();
    ApplyFont(hwnd);
    RefreshHdr(hwnd);
    g.renderer.ShowHdrBadge();
    std::wstring text = Tr(L"設定を読み直しました", L"Settings reloaded");
    const std::vector<std::string>& unknown = g.app.settings.tuning.unknown;
    if(!unknown.empty()) {
        text += Tr(L"(知らないキー: ", L" (unknown keys: ");
        for(size_t i = 0; i < unknown.size() && i < 4; ++i) {
            if(i) text += L", ";
            text += std::wstring(unknown[i].begin(), unknown[i].end());
        }
        if(unknown.size() > 4) text += L" …";
        text += Tr(L")", L")");
    }
    ShowValueTip(hwnd, text.c_str());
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
        UpdateTitle(hwnd);   // 「既定に戻す」でタイトルの形も戻る
        if(previous) SetThreadDpiAwarenessContext(previous);
    };
    hooks.resetTerminal = [] { g.app.ResetTerminal(); };
    hooks.titleFormatChanged = [hwnd] { UpdateTitle(hwnd); };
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

// 再生: 記録の桁数×行数に、窓の大きさを合わせる(最大化中はそのまま。はみ出した所は描かれない)
void FitWindowToGrid(HWND hwnd, int columns, int rows) {
    if(IsZoomed(hwnd)) return;
    RECT frame = WindowFrame();
    int w = columns * g.app.cell.width + (frame.right - frame.left);
    int h = rows * g.app.cell.height + (frame.bottom - frame.top);
    RECT window;
    GetWindowRect(hwnd, &window);
    if(window.right - window.left == w && window.bottom - window.top == h) return;
    SetWindowPos(hwnd, nullptr, window.left, window.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// 記録を始める。path が空なら、窓の絵と同じフォルダ(ピクチャ\AHRT か --capture-dir)に日時の名前で作る
void StartRecording(HWND hwnd, std::wstring path) {
    if(path.empty()) path = DefaultCaptureBase(g.captureDir) + L".cast";
    FILE* out = _wfopen(path.c_str(), L"wb");
    if(!out) {
        ShowValueTip(hwnd, (std::wstring(Tr(L"記録を始められませんでした: ", L"Could not start recording: ")) + path).c_str());
        return;
    }
    g.app.StartRecording(out, (long long)time(nullptr));
    g.recordingPath = path;
    UpdateTitle(hwnd);
    ShowValueTip(hwnd, (std::wstring(Tr(L"記録しています: ", L"Recording: ")) + path).c_str());
}

void StopRecording(HWND hwnd) {
    if(!g.app.recorder.Active()) return;
    g.app.StopRecording();
    UpdateTitle(hwnd);
    ShowValueTip(hwnd, (std::wstring(Tr(L"記録を保存しました: ", L"Recording saved: ")) + g.recordingPath).c_str());
}

// 新しいウインドウを開く。自分自身をもう1つ起動する(別のプロセスなので、片方が止まっても、もう片方は動き続ける)。
// 起動時の引数のうち、設定ファイル・画像の保存先・シェルは引き継ぐ。記録と再生は、このウインドウだけのものなので引き継がない
void OpenNewWindow(HWND hwnd) {
    wchar_t exe[32768];
    DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    bool ok = n > 0 && n < std::size(exe);
    if(ok) {
        std::wstring command = std::wstring(L"\"") + exe + L"\"";
        if(!AppSettings::useFile) command += L" --defaults";
        if(!AppSettings::filePath.empty()) command += L" --settings \"" + AppSettings::filePath + L"\"";
        if(!g.captureDir.empty()) command += L" --capture-dir \"" + g.captureDir + L"\"";
        if(!g.shellOverride.empty()) command += L" " + g.shellOverride;   // シェルとその引数。必ず最後
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        ok = CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != 0;
        if(ok) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
    if(!ok) ShowValueTip(hwnd, Tr(L"新しいウインドウを開けませんでした", L"Could not open a new window"));
}

// メニューに「コピー」「貼り付け」「設定」を足す(システムメニューと、右クリックのメニュー)。言葉は開くときに入れる
void AppendMenuItems(HMENU menu) {
    AppendMenuW(menu, MF_STRING, kSysCommandCopy, L"");
    AppendMenuW(menu, MF_STRING, kSysCommandPaste, L"");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSysCommandNewWindow, L"");
    AppendMenuW(menu, MF_STRING, kSysCommandReset, L"");
    AppendMenuW(menu, MF_STRING, kSysCommandRecord, L"");
    AppendMenuW(menu, MF_STRING, kSysCommandSettings, L"");
}

// メニューを開くとき: 言葉をいまの言語にし、選択が無ければ「コピー」、クリップボードに文字が無ければ「貼り付け」を灰色に
void UpdateMenuItems(HMENU menu) {
    ModifyMenuW(menu, kSysCommandCopy, MF_BYCOMMAND | MF_STRING, kSysCommandCopy,
                Tr(L"コピー(&C)\tCtrl+Shift+C", L"&Copy\tCtrl+Shift+C"));
    ModifyMenuW(menu, kSysCommandPaste, MF_BYCOMMAND | MF_STRING, kSysCommandPaste,
                Tr(L"貼り付け(&P)\tCtrl+Shift+V", L"&Paste\tCtrl+Shift+V"));
    ModifyMenuW(menu, kSysCommandNewWindow, MF_BYCOMMAND | MF_STRING, kSysCommandNewWindow,
                Tr(L"新しいウインドウ(&N)\tCtrl+Shift+N", L"&New window\tCtrl+Shift+N"));
    ModifyMenuW(menu, kSysCommandReset, MF_BYCOMMAND | MF_STRING, kSysCommandReset,
                Tr(L"端末のリセット(&R)…", L"&Reset terminal…"));
    ModifyMenuW(menu, kSysCommandRecord, MF_BYCOMMAND | MF_STRING, kSysCommandRecord,
                g.app.recorder.Active() ? Tr(L"記録を止める(&E)", L"Stop r&ecording")
                                        : Tr(L"記録を始める(&E)", L"Start r&ecording"));
    ModifyMenuW(menu, kSysCommandSettings, MF_BYCOMMAND | MF_STRING, kSysCommandSettings,
                Tr(L"設定(&S)…", L"&Settings…"));
    EnableMenuItem(menu, kSysCommandCopy, MF_BYCOMMAND | (g.app.selection.active ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, kSysCommandPaste, MF_BYCOMMAND |
                   (IsClipboardFormatAvailable(CF_UNICODETEXT) ? MF_ENABLED : MF_GRAYED));
}

bool RunMenuCommand(HWND hwnd, UINT command) {
    switch(command) {
    case kSysCommandSettings: ShowSettings(hwnd); return true;
    case kSysCommandCopy: CopySelectionToClipboard(hwnd); return true;
    case kSysCommandPaste: PasteFromClipboard(hwnd); return true;
    case kSysCommandNewWindow: OpenNewWindow(hwnd); return true;
    case kSysCommandReset:
        if(ConfirmResetTerminal(hwnd)) g.app.ResetTerminal();
        return true;
    case kSysCommandRecord:
        if(g.app.recorder.Active()) StopRecording(hwnd); else StartRecording(hwnd, L"");
        return true;
    }
    return false;
}

// 右クリックのメニュー。p はクライアント座標
void ShowContextMenu(HWND hwnd, POINT p) {
    HMENU menu = CreatePopupMenu();
    if(!menu) return;
    AppendMenuItems(menu);
    UpdateMenuItems(menu);
    ClientToScreen(hwnd, &p);
    UINT command = (UINT)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    RunMenuCommand(hwnd, command);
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
        g.renderer.minimap = &app.minimap;
        app.pty = g.playPath.empty() ? &g.conpty : nullptr;   // 再生ではシェルをつながない
        if(app.pty) app.screen.SetWidthRule(app.pty->Widths());   // 再生では、記録から決める(App::StartPlayback)
        app.invalidate = [hwnd] { InvalidateRect(hwnd, nullptr, FALSE); };
        app.slowKeyHeld = SlowKeyDown;
        app.anyKeyHeld = AnyKeyDown;
        app.setClipboard = [hwnd](const std::wstring& text) { SetClipboardFromApp(hwnd, text); };
        app.titleChanged = [hwnd] { UpdateTitle(hwnd); };
        app.Start();
        if(!g.playPath.empty()) {
            // 再生: シェルは起動しない。IME も使わない(打った文字はシェルへ行かないので)
            ImmAssociateContextEx(hwnd, nullptr, 0);
            app.fitGrid = [hwnd](int columns, int rows) { FitWindowToGrid(hwnd, columns, rows); };
            app.playbackChanged = [hwnd] { UpdateTitle(hwnd); };
            if(!g.exportDir.empty()) {
                // 書き出し: 時計を 1 フレームずつ進める(RunExport)。HDR の札は出さず、キーでゆっくりにもしない
                app.UseVirtualClock();
                g.renderer.exportMode = true;
                app.slowKeyHeld = nullptr;
                app.anyKeyHeld = nullptr;
                const Cast& c = g.playCast;
                // フレームの数は double で数えてから int の範囲に収める(長すぎる記録で、あふれないように)
                double frames = g.playLength >= 0 ? std::max(1.0, std::ceil(g.playLength * g.exportFps))
                                                  : std::ceil(std::max(0.0, c.Length() - g.playStart) * g.exportFps) + 1 + g.exportFps;
                g.exportTotal = (int)std::min(frames, 2e9);
            }
            app.StartPlayback(std::move(g.playCast));
            // --ss: そこまで飛ばす。書き出しでは、その 2 秒前まで飛ばし、残りは書かずに 1 フレームずつ進める
            // (飛ばしたときにまとめて出た文字のアニメーションが、始めの絵に残らないように)
            double preroll = g.exportDir.empty() ? 0.0 : std::min(g.playStart, 2.0);
            app.SeekPlayback(g.playStart - preroll);
            g.exportPreroll = (int)std::lround(preroll * g.exportFps);
            if(g.playLength >= 0) app.SetPlaybackEnd(g.playStart + g.playLength);
        } else {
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
        if(!g.recordPath.empty()) StartRecording(hwnd, g.recordPath);   // 起動したときから記録する(--record)
        RefreshHdr(hwnd);
        g.renderer.ShowHdrBadge();   // 起動したときも、HDR か SDR かを数秒出す
        // 環境変数 AHRT_FRAMEGRAPH=1 なら、フレームのグラフを出した状態で始める(Ctrl+Shift+F11 と同じ)
        if(const char* fg = std::getenv("AHRT_FRAMEGRAPH"); fg && *fg && *fg != '0') g.renderer.SetFrameGraph(true);
        // システムメニュー(タイトルバーの右クリック、Alt+Space)に「コピー」「貼り付け」「設定」を足す
        if(HMENU menu = GetSystemMenu(hwnd, FALSE)) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuItems(menu);
            UpdateMenuItems(menu);
        }
        return 0;

    case WM_INITMENUPOPUP:
        if(HIWORD(lParam)) UpdateMenuItems((HMENU)wParam);   // システムメニュー
        break;

    case WM_SYSCOMMAND:
        if(RunMenuCommand(hwnd, (UINT)(wParam & 0xFFF0))) return 0;
        break;

    case WM_TERMINAL_DATA: {
        auto* packet = reinterpret_cast<OutputPacket*>(lParam);
        app.OnOutput(packet->bytes);
        delete packet;
        return 0;
    }

    // 窓の絵の保存: 次に描くフレームを保存させ、終わったら場所を札で知らせる
    case WM_AHRT_CAPTURE:
        g.renderer.RequestCapture(DefaultCaptureBase(g.captureDir));
        app.NeedsDraw();
        return 0;
    case WM_AHRT_CAPTURED: {
        std::wstring text = wParam ? Tr(L"保存しました: ", L"Saved: ") : Tr(L"保存できませんでした: ", L"Could not save: ");
        ShowValueTip(hwnd, (text + g.renderer.CaptureSummary()).c_str());
        return 0;
    }

    // 閉じるボタン、Alt+F4、タスクバーの「閉じる」。シェルの中で何か動いていれば、確かめてから閉じる
    // (サインアウトやシャットダウンでは WM_CLOSE が来ないので、妨げない)
    case WM_CLOSE: {
        static bool asking = false;
        if(asking) return 0;   // 確かめている間に、もう一度閉じようとした
        std::wstring programs = app.ProgramsEndedByClose();
        if(!programs.empty()) {
            asking = true;
            bool ok = ConfirmClose(hwnd, programs);
            asking = false;
            if(!ok || !IsWindow(hwnd)) return 0;   // 聞いている間にシェルが終わると、窓はもう無い
        }
        DestroyWindow(hwnd);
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
        if(g.dpiPending) {   // WM_DPICHANGED が来ないまま終わった: いまの大きさで決め直す
            g.dpiPending = false;
            RECT client;
            GetClientRect(hwnd, &client);
            app.ResizeToClient(client.right, client.bottom);
        }
        HideSizeTip(hwnd);
        RefreshHdr(hwnd);   // 別の画面へ移ったかもしれない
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
        if(!g.dpiPending) app.ResizeToClient(LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DISPLAYCHANGE:   // 画面の解像度・構成が変わった(Win+Alt+B での HDR の入り切りも)
        RefreshHdr(hwnd);
        return 0;

    case WM_SETTINGCHANGE:   // 「SDR コンテンツの明るさ」の変更などに追いつく
        RefreshHdr(hwnd);
        break;

    case WM_GETDPISCALEDSIZE: {
        // 拡大率の違う画面へ移る直前: 移った後の窓の大きさを答える。答えないと Windows が単純な比率で決めるが、
        // セルの大きさは px に丸まるので、桁数×行数ぶんの大きさと合わない
        if(IsZoomed(hwnd)) break;
        if(!g.dpiPending) {
            g.dpiPending = true;
            g.dpiColumns = app.screen.Columns();
            g.dpiRows = app.screen.Rows();
        }
        CellMetrics cell = CellFromSettings((UINT)wParam);
        RECT frame = WindowFrame((UINT)wParam);
        auto* size = reinterpret_cast<SIZE*>(lParam);
        size->cx = g.dpiColumns * cell.width + (frame.right - frame.left);
        size->cy = g.dpiRows * cell.height + (frame.bottom - frame.top);
        return TRUE;
    }

    case WM_DPICHANGED:
        // 拡大率の違う画面へ移った(または拡大率の設定が変わった): 文字をその DPI で測り直し、
        // 桁数×行数はそのままで窓の大きさを変える(勧められた位置の左上に置く)
        g.dpi = HIWORD(wParam);
        ApplyFont(hwnd, reinterpret_cast<const RECT*>(lParam));
        if(g.dpiPending) {
            g.dpiPending = false;
            RECT client;
            GetClientRect(hwnd, &client);
            app.ResizeToClient(client.right, client.bottom);
        }
        if(FILE* log = App::AnimLog()) {   // 調査用: 勧められた位置と、実際にした大きさ
            const RECT& s = *reinterpret_cast<const RECT*>(lParam);
            RECT w, c;
            GetWindowRect(hwnd, &w);
            GetClientRect(hwnd, &c);
            fprintf(log, "resize dpi=%u(window %u) drag=%d suggested=%ld,%ld %ldx%ld window=%ld,%ld %ldx%ld client=%ldx%ld "
                    "cell=%dx%d screen=%dx%d\n", g.dpi, GetDpiForWindow(hwnd), g.inSizeMove, s.left, s.top,
                    s.right - s.left, s.bottom - s.top, w.left, w.top, w.right - w.left, w.bottom - w.top,
                    c.right, c.bottom, app.cell.width, app.cell.height, app.screen.Columns(), app.screen.Rows());
            fflush(log);
        }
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
        if(controlDown && shiftDown && wParam == 0x0E) {   // Ctrl+Shift+N: 新しいウインドウ(押し続けても1つだけ)
            if(!(lParam & (1 << 30))) OpenNewWindow(hwnd);
            return 0;
        }
        if(DropKeyWhileComposing("char", wParam)) return 0;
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
        if(wParam == VK_F12 && controlDown && shiftDown) {   // Ctrl+Shift+F12: 窓の絵を保存する
            PostMessageW(hwnd, WM_AHRT_CAPTURE, 0, 0);
            return 0;
        }
        if(wParam == VK_F11 && controlDown && shiftDown) {   // Ctrl+Shift+F11: フレームのグラフを出し入れする
            g.renderer.SetFrameGraph(!g.renderer.FrameGraph());
            app.NeedsDraw();
            return 0;
        }
        if(wParam == VK_F5 && controlDown && shiftDown) {   // Ctrl+Shift+F5: 設定を読み直す
            ReloadSettings(hwnd);
            return 0;
        }
        KeyModifiers mods;
        mods.shift = shiftDown;
        mods.control = controlDown;
        if(!SendKey(hwnd, wParam, mods)) SendKeyWithoutChar(hwnd, wParam, lParam);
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

    // マウス: ドラッグで範囲選択、ダブルクリックで語を、トリプルクリックで行を選択、Shift+クリックで選択を伸ばす。
    // ボタンを離したときにコピーする。中クリックで貼り付け、右クリックでメニュー(mintty の既定と同じ)。
    // アプリがマウスの報告を求めているときは、クリック・ドラッグ・ホバーをアプリへ送る(ReportMouseButton)。
    // そのときも Shift を押しながらなら、ここに書いた端末の操作になる
    case WM_LBUTTONDOWN: {
        if(MinimapPress(hwnd, (short)LOWORD(lParam), (short)HIWORD(lParam))) return 0;   // その場所へ飛ぶ
        if(ReportMouseButton(hwnd, 0, true, wParam, lParam)) return 0;
        int col, row;
        app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
        // トリプルクリック: ダブルクリックの後、ダブルクリックの時間内に、ほぼ同じ所をもう一度押した。
        // 行を選ぶ。4回目は(Windows がダブルクリックとして知らせるので)また語の選択になる
        if(g.doubleClicked) {
            g.doubleClicked = false;
            LONG now = GetMessageTime();
            int dx = std::abs((short)LOWORD(lParam) - g.doubleClickPos.x);
            int dy = std::abs((short)HIWORD(lParam) - g.doubleClickPos.y);
            if((DWORD)(now - g.doubleClickTime) <= GetDoubleClickTime() &&
               dx * 2 <= GetSystemMetrics(SM_CXDOUBLECLK) && dy * 2 <= GetSystemMetrics(SM_CYDOUBLECLK)) {
                app.SelectLine(row);
                SetCapture(hwnd);
                g.selecting = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        bool hadSelection = app.selection.active;
        const int grabbed = UpdateHotEnd(hwnd, (short)LOWORD(lParam), (short)HIWORD(lParam));
        SetCapture(hwnd);
        g.selecting = true;
        if(grabbed) {   // 選択の端をつかんだ
            app.GrabSelectionEnd(grabbed);
        } else if(hadSelection && (wParam & MK_SHIFT)) {   // 近いほうの端を、ここへ動かす
            app.selection.ExtendNearest(col, row, app.screen.Columns());
        } else {
            app.selection.Begin(col, row);
        }
        if(hadSelection) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        if(MinimapPress(hwnd, (short)LOWORD(lParam), (short)HIWORD(lParam))) return 0;
        if(ReportMouseButton(hwnd, 0, true, wParam, lParam)) return 0;   // アプリへは2回目の押し下げとして送る
        int col, row;
        app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
        SelectWordAt(app.screen, col, row, app.selection);
        g.selecting = true;
        g.doubleClicked = true;
        g.doubleClickTime = GetMessageTime();
        g.doubleClickPos = POINT{(short)LOWORD(lParam), (short)HIWORD(lParam)};
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if(g.minimapDragging && (wParam & MK_LBUTTON)) {
            MinimapDrag((short)HIWORD(lParam));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if(!app.selection.dragging) UpdateHotEnd(hwnd, (short)LOWORD(lParam), (short)HIWORD(lParam));
        if(!app.selection.dragging) {   // ドラッグ(押したボタンを報告した後)とホバー
            int col, row;
            app.CellAt((short)LOWORD(lParam), (short)HIWORD(lParam), col, row);
            int held = (g.reportedButtons & 1) ? 0 : (g.reportedButtons & 2) ? 1 : (g.reportedButtons & 4) ? 2 : -1;
            KeyModifiers mods = MouseModifiers(wParam);
            if(held >= 0) mods.shift = false;   // 報告し始めたドラッグは、途中で Shift を押しても報告し続ける
            if(app.MouseMove(col, row, held, mods)) return 0;
        }
        if(app.selection.dragging && (wParam & MK_LBUTTON)) {
            RECT client;   // 端まで行ったら、自動でスクロールして選択を伸ばす(App::Frame)
            GetClientRect(hwnd, &client);
            if(app.DragSelection((short)LOWORD(lParam), (short)HIWORD(lParam), client.bottom))
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if(ReportMouseButton(hwnd, 0, false, wParam, lParam)) return 0;
        if(GetCapture() == hwnd) ReleaseCapture();
        if(g.minimapDragging) {
            g.minimapDragging = false;
            app.StopMinimapDrag();
            g.renderer.SetMinimapDragging(false);
            app.NeedsDraw();
            return 0;
        }
        app.StopAutoScroll();
        app.selection.dragging = false;
        if(g.selecting && app.selection.active) CopySelectionToClipboard(hwnd);   // 選択は残す
        g.selecting = false;
        UpdateHotEnd(hwnd, (short)LOWORD(lParam), (short)HIWORD(lParam));
        app.NeedsDraw();   // 選択のために出していたミニマップを消し始める
        return 0;

    // 選択の端の上では、左右の矢印(形はユーザーのポインターの設定に従う)。ほかは窓のクラスの形(I ビーム)
    case WM_SETCURSOR:
        if((HWND)wParam == hwnd && LOWORD(lParam) == HTCLIENT) {
            const DWORD at = GetMessagePos();
            POINT p{(short)LOWORD(at), (short)HIWORD(at)};
            ScreenToClient(hwnd, &p);
            if(UpdateHotEnd(hwnd, p.x, p.y)) {
                SetCursor(LoadCursor(nullptr, IDC_SIZEWE));
                return TRUE;
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);

    case WM_MOUSELEAVE:
        if(!app.selection.dragging && app.selection.hotEnd) {
            app.selection.hotEnd = Selection::kNoEnd;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_CAPTURECHANGED:   // マウスをほかの窓に取られた(離しが届かない)ときに、スクロールし続けないように
        if((HWND)lParam != hwnd) {
            app.StopAutoScroll();
            app.StopMinimapDrag();
        }
        return 0;

    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
        if(ReportMouseButton(hwnd, 1, true, wParam, lParam)) return 0;
        if(message == WM_MBUTTONDOWN) PasteFromClipboard(hwnd);
        return 0;

    case WM_MBUTTONUP:
        ReportMouseButton(hwnd, 1, false, wParam, lParam);
        return 0;

    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        ReportMouseButton(hwnd, 2, true, wParam, lParam);
        return 0;

    case WM_RBUTTONUP:
        if(ReportMouseButton(hwnd, 2, false, wParam, lParam)) return 0;
        ShowContextMenu(hwnd, POINT{(short)LOWORD(lParam), (short)HIWORD(lParam)});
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
        if(DropKeyWhileComposing("altchar", wParam)) return 0;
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
        app.StopRecording();
        g.conpty.Stop();
        g.renderer.Release();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// 書き出したフォルダに、PNG を MP4 にする make-mp4.cmd を書く(ffmpeg を呼ぶ)。端末の細い線をぼかさないように:
//   ・2 倍に、補間せずに(neighbor)拡大する。yuv420p は色を縦横 1/2 の細かさでしか持たないので、
//     そのままだと色のついた 1 px の線がにじむ。2×2 の同じ色の塊にしておけば、色を間引いても変わらない
//     (幅と高さも偶数になる)。再生する側で拡大されるときのぼけも減る
//   ・画質を上げる(-crf 14、-tune animation: 平らな色とくっきりした縁の絵向け)
//   ・色の変換を BT.709 に決めて、そう書いておく(決めないと、プレーヤーによって色がずれる)
static void WriteMp4Script(const std::wstring& dir, int fps) {
    FILE* f = _wfopen((dir + L"\\make-mp4.cmd").c_str(), L"wb");
    if(!f) return;
    std::fprintf(f,
                 "@echo off\r\n"
                 "rem AHRT: frame*.png -> out.mp4 (needs ffmpeg)\r\n"
                 "cd /d \"%%~dp0\"\r\n"
                 "ffmpeg -y -framerate %d -i frame%%%%05d.png "
                 "-vf \"scale=iw*2:ih*2:flags=neighbor:out_color_matrix=bt709:out_range=tv,format=yuv420p\" "
                 "-c:v libx264 -preset slow -crf 14 -tune animation "
                 "-color_primaries bt709 -color_trc bt709 -colorspace bt709 -movflags +faststart out.mp4\r\n"
                 "if errorlevel 1 pause\r\n",
                 fps);
    std::fclose(f);
}

// 時刻の文字列(秒 "90.5"、または "1:30" "0:01:30.5")を秒にする。読めなければ -1
static double ParseTimeArg(const std::wstring& s) {
    double total = 0, part = 0;
    bool any = false;
    size_t i = 0;
    for(;;) {
        wchar_t* end = nullptr;
        part = std::wcstod(s.c_str() + i, &end);
        size_t used = end - (s.c_str() + i);
        if(used == 0 || part < 0) return -1;
        any = true;
        i += used;
        if(i < s.size() && s[i] == L':') {
            total = (total + part) * 60;
            ++i;
            continue;
        }
        break;
    }
    double value = (any && i == s.size()) ? total + part : -1;
    return (value >= 0 && value < 1e9) ? value : -1;   // inf や途方もない値は読めないものとして扱う
}

// 書き出し: 時計を 1/fps 秒ずつ進めて 1 フレームずつ描き、PNG にする(frame00000.png から)。
// 描くのにかかる時間に左右されないので、描くのが遅くても、どのフレームも同じ間隔の絵になる。
// 再生が終わった後も 1 秒ぶん書き(アニメーションが落ち着くまで)、終えたら知らせて窓を閉じる
int RunExport(HWND hwnd) {
    App& app = g.app;
    const double step = 1.0 / g.exportFps;
    int after = 0;
    for(;;) {
        MSG message;
        while(PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if(message.message == WM_QUIT) return (int)message.wParam;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if(g.exportPreroll > 0) {   // 始めの位置の前: 描くが、書かない
            --g.exportPreroll;
            app.Frame(true);
            app.AdvanceVirtualClock(step);
            continue;
        }
        wchar_t name[32];
        swprintf(name, std::size(name), L"\\frame%05d.png", g.exportFrame);
        g.renderer.RequestFramePng(g.exportDir + name);
        app.Frame(true);
        if(!g.renderer.LastFrameSaved()) {
            std::wstring text = std::wstring(Tr(L"フレームを保存できませんでした: ", L"Could not save a frame: ")) +
                                g.exportDir + name;
            MessageBoxW(hwnd, text.c_str(), L"AHRT", MB_ICONERROR);
            DestroyWindow(hwnd);
            continue;
        }
        ++g.exportFrame;
        if(g.exportFrame % g.exportFps == 0) UpdateTitle(hwnd);
        // --t があればその長さで、無ければ再生が終わってから 1 秒(アニメーションが落ち着くまで)で終える
        if(g.playLength >= 0 ? g.exportFrame >= g.exportTotal : (app.PlaybackEnded() && ++after > g.exportFps)) {
            UpdateTitle(hwnd);
            WriteMp4Script(g.exportDir, g.exportFps);
            wchar_t text[1024];
            swprintf(text, std::size(text),
                     Tr(L"%d フレーム(%d fps)を書き出しました。\n\n%ls\n\n動画(out.mp4)にするには、このフォルダの make-mp4.cmd を実行します(ffmpeg が要ります)。",
                        L"Exported %d frames (%d fps).\n\n%ls\n\nTo make a video (out.mp4), run make-mp4.cmd in this folder (needs ffmpeg)."),
                     g.exportFrame, g.exportFps, g.exportDir.c_str());
            MessageBoxW(hwnd, text, L"AHRT", MB_ICONINFORMATION);
            DestroyWindow(hwnd);
            continue;
        }
        app.AdvanceVirtualClock(step);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand) {
    App& app = g.app;
    // 引数があれば、それを起動するシェルにする(設定より優先。保存はしない)。例: ahrt.exe pwsh.exe -NoLogo
    // 先頭の印(その後ろがシェル):
    //   --defaults          設定ファイルを読み書きせず、既定の設定で動かす
    //   --settings <file>   %APPDATA%\ahrt\settings.ini の代わりに、このファイルを読み書きする(無ければ既定の設定で
    //                       始め、保存したときに作る)。見た目を変えずにテストする・設定の案を試すため
    //   --capture-dir <dir> Ctrl+Shift+F12 で窓の絵を保存するフォルダ(既定はピクチャ\AHRT)
    //   --record <file>     起動したときから記録する(asciicast v2。メニューの「記録を始める」と同じ。recorder.h)
    //   --play <file>       記録を再生する(シェルは起動しない。Space で一時停止・再開。App::StartPlayback)
    //   --export <dir>      --play の再生を、1 フレームずつ PNG にしてこのフォルダに書き、終えたら閉じる(RunExport)
    //   --fps <n>           書き出しの 1 秒あたりのフレーム数(既定 60)
    //   --ss <時刻>         再生・書き出しを、記録のこの位置から始める(秒、または 1:30 の形。-ss でもよい)
    //   --t <長さ>          再生・書き出しを、この長さで終える(同じ形。-t でもよい)
    if(commandLine) {
        std::wstring args = commandLine;
        size_t first = args.find_first_not_of(L" \t");
        // first の位置の語が word なら、その後ろの次の語の位置へ進めて true
        auto take = [&](const wchar_t* word) {
            const size_t n = wcslen(word);
            if(first == std::wstring::npos || args.compare(first, n, word) != 0) return false;
            if(first + n != args.size() && args[first + n] != L' ' && args[first + n] != L'\t') return false;
            first = args.find_first_not_of(L" \t", first + n);
            return true;
        };
        int pathTarget = 0;   // 0: --settings 1: --capture-dir 2: --record 3: --play 4: --export
        for(bool more = true; more;) {
            more = false;
            pathTarget = 0;
            if(take(L"--defaults")) {
                AppSettings::useFile = false;
                more = true;
            } else if((take(L"--ss") || take(L"-ss")) && first != std::wstring::npos) {
                size_t end = args.find_first_of(L" \t", first);
                if(end == std::wstring::npos) end = args.size();
                g.playStart = std::max(0.0, ParseTimeArg(args.substr(first, end - first)));
                first = args.find_first_not_of(L" \t", end);
                more = true;
            } else if((take(L"--t") || take(L"-t")) && first != std::wstring::npos) {
                size_t end = args.find_first_of(L" \t", first);
                if(end == std::wstring::npos) end = args.size();
                g.playLength = ParseTimeArg(args.substr(first, end - first));
                first = args.find_first_not_of(L" \t", end);
                more = true;
            } else if(take(L"--fps") && first != std::wstring::npos) {
                size_t end = args.find_first_of(L" \t", first);
                if(end == std::wstring::npos) end = args.size();
                g.exportFps = std::clamp(_wtoi(args.substr(first, end - first).c_str()), 1, 240);
                first = args.find_first_not_of(L" \t", end);
                more = true;
            } else if((take(L"--settings") || (pathTarget = 1, take(L"--capture-dir")) ||
                       (pathTarget = 2, take(L"--record")) || (pathTarget = 3, take(L"--play")) ||
                       (pathTarget = 4, take(L"--export"))) &&
                      first != std::wstring::npos) {
                // パスは "..." で囲んでもよい
                size_t end;
                std::wstring path;
                if(args[first] == L'"') {
                    end = args.find(L'"', first + 1);
                    path = args.substr(first + 1, end == std::wstring::npos ? std::wstring::npos : end - first - 1);
                    end = end == std::wstring::npos ? args.size() : end + 1;
                } else {
                    end = args.find_first_of(L" \t", first);
                    if(end == std::wstring::npos) end = args.size();
                    path = args.substr(first, end - first);
                }
                // 設定ファイルの関数は、相対パスを Windows のフォルダから探すので、絶対パスにしておく
                wchar_t full[MAX_PATH];
                DWORD n = GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr);
                std::wstring abs = (n > 0 && n < MAX_PATH) ? full : path;
                if(pathTarget == 1) g.captureDir = abs;
                else if(pathTarget == 2) g.recordPath = abs;
                else if(pathTarget == 3) g.playPath = abs;
                else if(pathTarget == 4) g.exportDir = abs;
                else AppSettings::filePath = abs;
                pathTarget = 0;
                first = args.find_first_not_of(L" \t", end);
                more = true;
            }
        }
        if(first != std::wstring::npos) g.shellOverride = args.substr(first);
    }
    app.settings.Load();
    g_language = app.settings.language;
    if(!g.exportDir.empty()) {   // 書き出しは再生と使う。書き出すフォルダを作っておく
        if(g.playPath.empty()) {
            MessageBoxW(nullptr, Tr(L"--export は --play <記録> と一緒に使ってください。", L"Use --export together with --play <recording>."),
                        L"AHRT", MB_ICONERROR);
            return 1;
        }
        SHCreateDirectoryExW(nullptr, g.exportDir.c_str(), nullptr);
    }
    if(!g.playPath.empty()) {   // 再生する記録を、窓を作る前に読む(読めなければ知らせて終わる)
        std::string text, error;
        bool ok = false;
        if(FILE* in = _wfopen(g.playPath.c_str(), L"rb")) {
            char buf[65536];
            for(size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
            fclose(in);
            ok = ParseCast(text, g.playCast, error);
        } else {
            error = "cannot open the file";
        }
        if(!ok) {
            std::wstring message = std::wstring(Tr(L"記録を再生できませんでした。\n\n", L"Could not play the recording.\n\n")) +
                                   g.playPath + L"\n\n" + std::wstring(error.begin(), error.end());
            MessageBoxW(nullptr, message.c_str(), L"AHRT", MB_ICONERROR);
            return 1;
        }
    }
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

    if(!g.exportDir.empty()) return RunExport(hwnd);

    // メッセージループ: 描くものがあるとき(画面の内容が変わった、アニメーション中、描き直しが要る)は、
    // スワップチェーンが「次のフレームを描いてよい」と合図するのを待って1フレーム描く(垂直同期、
    // 溜めるフレームは1枚)。描くものが無いときは、メッセージだけを待つ(CPU を使わない)
    // 合図は無限には待たない(kFrameWaitLimitMs で諦めて描く)。合図を受け取ったのに画面に出さなかったフレームが
    // あると(描く先が一時的に無かったときなど)、合図が二度と来ず、窓は動くのに画面が止まったままになる
    constexpr DWORD kFrameWaitLimitMs = 250;
    int recoveriesShown = 0;
    for(;;) {
        bool want = app.WantsFrame();
        HANDLE wait = g.renderer.FrameWaitHandle();
        DWORD count = (want && wait) ? 1 : 0;
        DWORD timeout = !want ? INFINITE : (wait ? kFrameWaitLimitMs : 16);   // 合図が無い環境では約16msごと
        // 同期出力を待っている間は描かない。l が来ないまま待ち時間が切れたら起きて描く
        if(!want && app.SyncWaitMs() >= 0) timeout = (DWORD)app.SyncWaitMs();
        DWORD result = MsgWaitForMultipleObjectsEx(count, count ? &wait : nullptr, timeout,
                                                   QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if((count && result == WAIT_OBJECT_0) || result == WAIT_TIMEOUT) {
            if(count && result == WAIT_TIMEOUT) {   // 合図が来なかった(調査用に記録し、合図なしで描く)
                if(FILE* log = App::AnimLog()) { std::fprintf(log, "frame wait timed out\n"); std::fflush(log); }
            }
            app.Frame(count && result == WAIT_OBJECT_0);   // 合図を待って来たのなら、もう待たない
            if(g.renderer.deviceRecoveries != recoveriesShown) {   // GPU のデバイスを失って、描画を作り直した
                recoveriesShown = g.renderer.deviceRecoveries;
                wchar_t text[160];
                std::swprintf(text, std::size(text), Tr(L"GPU がリセットされたので、描画を作り直しました (0x%08X)",
                                                        L"The GPU was reset; rebuilt the renderer (0x%08X)"),
                              (unsigned)g.renderer.lastLostReason);
                ShowValueTip(hwnd, text);
                if(FILE* log = App::AnimLog()) { std::fprintf(log, "device lost 0x%08X, renderer rebuilt\n", (unsigned)g.renderer.lastLostReason); std::fflush(log); }
            }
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

// main.cpp — ウィンドウ・描画の土台・キー入力・アプリ全体の組み立て
#include "common.h"
#include <imm.h>
#include "unicode.h"
#include "animation.h"
#include "conpty.h"
#include "screen.h"
#include "selection.h"
#include "vt_parser.h"

constexpr UINT_PTR kTimerId = 1;
constexpr UINT kTimerMs = 16;

struct BackBuffer {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    int width = 0;
    int height = 0;

    void Ensure(HDC target, int newWidth, int newHeight) {
        if(dc && width == newWidth && height == newHeight) return;
        Reset();
        dc = CreateCompatibleDC(target);
        bitmap = CreateCompatibleBitmap(target, std::max(1, newWidth), std::max(1, newHeight));
        oldBitmap = SelectObject(dc, bitmap);
        width = newWidth;
        height = newHeight;
    }

    void Reset() {
        if(dc && oldBitmap) SelectObject(dc, oldBitmap);
        if(bitmap) DeleteObject(bitmap);
        if(dc) DeleteDC(dc);
        dc = nullptr;
        bitmap = nullptr;
        oldBitmap = nullptr;
    }

    ~BackBuffer() { Reset(); }
};

struct App {
    TerminalScreen screen;
    VtParser parser{screen};
    PseudoConsole conpty;
    BackBuffer backBuffer;
    FontCache fonts;
    VisualTerminal visual;
    Selection selection;
    Utf8Decoder utf8;
    wchar_t highSurrogate = 0;   // WM_CHARで届いたサロゲートペアの前半
    bool dirty = true;        // 画面内容が変わった(Tickが必要)
    bool animating = false;   // アニメーション継続中
    LARGE_INTEGER lastTick{};
    LARGE_INTEGER frequency{};
    int packetsSinceTick = 0;   // 調査用: 前回の Tick から届いた ConPTY の出力の回数とバイト数
    size_t bytesSinceTick = 0;
} g;

// デバッグ用: 環境変数 VTTERM_ANIMLOG にファイル名を入れると、Tick ごとの出現の分類を追記する
void LogTick(float dt) {
    static FILE* log = [] {
        char path[MAX_PATH];
        if(GetEnvironmentVariableA("VTTERM_ANIMLOG", path, sizeof(path)) == 0) return (FILE*)nullptr;
        return fopen(path, "a");
    }();
    if(!log) return;
    static const char* names[] = {"typed", "burst", "bulk", "reveal", "move", "vanish", "-"};
    const auto& s = g.visual.stats;
    if(g.packetsSinceTick == 0 && s.written == 0 && s.moved == 0 && s.vanished == 0 && s.revealed == 0)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    fprintf(log, "%10.1fms dt=%4.1f pk=%d bytes=%zu | new=%d rows=%d -> %s | rewriteMove=%d runShift=%d move=%d vanish=%d reveal=%d\n",
        now.QuadPart * 1000.0 / g.frequency.QuadPart, dt, g.packetsSinceTick, g.bytesSinceTick,
        s.written, s.writtenRows, names[(int)s.appear], s.rewrittenMoves, s.runShifts, s.moved,
        s.vanished, s.revealed);
    fflush(log);
}

void FeedUtf8(const std::string& bytes) {
    // デバッグ用: 環境変数 VTTERM_TRACE にファイル名を入れると、受信した生バイトを追記する
    static FILE* trace = [] {
        char path[MAX_PATH];
        if(GetEnvironmentVariableA("VTTERM_TRACE", path, sizeof(path)) == 0) return (FILE*)nullptr;
        return fopen(path, "ab");
    }();
    if(trace) {
        fwrite(bytes.data(), 1, bytes.size(), trace);
        fflush(trace);
    }

    std::vector<char32_t> text;
    g.utf8.Feed(bytes, text);
    g.parser.Feed(text);
}

// WM_CHARで届く UTF-16 の1単位をコードポイントにする。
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

// 特殊キーをシェルへ送る。送ったら true
bool SendSpecialKey(WPARAM key) {
    const char* bytes = nullptr;
    switch(key) {
    case VK_RETURN: bytes = "\r"; break;
    case VK_BACK: bytes = "\x7f"; break;
    case VK_TAB: bytes = "\t"; break;
    case VK_UP: bytes = "\x1b[A"; break;
    case VK_DOWN: bytes = "\x1b[B"; break;
    case VK_RIGHT: bytes = "\x1b[C"; break;
    case VK_LEFT: bytes = "\x1b[D"; break;
    case VK_HOME: bytes = "\x1b[H"; break;
    case VK_END: bytes = "\x1b[F"; break;
    case VK_DELETE: bytes = "\x1b[3~"; break;
    case VK_ESCAPE: bytes = "\x1b"; break;   // WM_CHARでは来ないのでここで送る
    case VK_PRIOR: bytes = "\x1b[5~"; break;
    case VK_NEXT: bytes = "\x1b[6~"; break;
    case VK_INSERT: bytes = "\x1b[2~"; break;
    default: return false;
    }
    g.conpty.Write(bytes);
    return true;
}

// ---------------------------------------------------------------------------
// 範囲選択・コピー・ペースト
// ---------------------------------------------------------------------------
void ClearSelection(HWND hwnd) {
    if(!g.selection.active && !g.selection.dragging) return;
    g.selection.Clear();
    InvalidateRect(hwnd, nullptr, FALSE);
}

// ウィンドウ上の位置(lParam)を、画面のセル座標にする
void CellFromPoint(LPARAM lParam, int& col, int& row) {
    col = std::clamp((int)(short)LOWORD(lParam) / kCellWidth, 0, g.screen.Columns() - 1);
    row = std::clamp((int)(short)HIWORD(lParam) / kCellHeight, 0, g.screen.Rows() - 1);
}

// ---------------------------------------------------------------------------
// ウィンドウのリサイズ
// ---------------------------------------------------------------------------
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
constexpr int kMinColumns = 20;
constexpr int kMinRows = 5;

// 枠(タイトルバー・境界)の大きさ。クライアント領域 0×0 のウィンドウの矩形
RECT WindowFrame() {
    RECT frame{0, 0, 0, 0};
    AdjustWindowRectEx(&frame, kWindowStyle, FALSE, 0);
    return frame;
}

// ドラッグ中の矩形を、セルの整数倍(かつ最小の桁数・行数以上)にそろえる。動かしている辺だけを動かす
void SnapSizingRect(WPARAM edge, RECT& r) {
    RECT frame = WindowFrame();
    int frameW = (int)(frame.right - frame.left), frameH = (int)(frame.bottom - frame.top);
    int cols = std::max(kMinColumns, (int)(r.right - r.left - frameW + kCellWidth / 2) / kCellWidth);
    int rows = std::max(kMinRows, (int)(r.bottom - r.top - frameH + kCellHeight / 2) / kCellHeight);
    int w = cols * kCellWidth + frameW, h = rows * kCellHeight + frameH;
    if(edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r.left = r.right - w;
    else r.right = r.left + w;
    if(edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r.top = r.bottom - h;
    else r.bottom = r.top + h;
}

// クライアント領域の大きさから桁数・行数を決め、変わったら画面と ConPTY を作り直す
void ResizeTerminal(HWND hwnd, int clientW, int clientH) {
    int cols = std::max(kMinColumns, clientW / kCellWidth);
    int rows = std::max(kMinRows, clientH / kCellHeight);
    if(cols == g.screen.Columns() && rows == g.screen.Rows()) return;
    g.screen.Resize(cols, rows);
    g.conpty.Resize(cols, rows);
    g.selection.Clear();   // セル座標の選択は、大きさが変わると意味を失う
    g.dirty = true;
    InvalidateRect(hwnd, nullptr, FALSE);
}

void CopySelectionToClipboard(HWND hwnd) {
    std::wstring text = SelectionText(g.screen, g.selection);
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
    if(text.empty()) return;
    ClearSelection(hwnd);
    g.conpty.Write(PasteText(text, g.screen.BracketedPaste()));
}

// IMEの変換中文字列と候補窓を、カーソルの位置へ出す(指定しないと画面左上に出る)
void PlaceImeWindows(HWND hwnd) {
    HIMC imc = ImmGetContext(hwnd);
    if(!imc) return;

    int x = 0, y = 0;
    g.visual.CursorPixel(x, y);

    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = POINT{x, y};
    ImmSetCompositionWindow(imc, &composition);

    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_CANDIDATEPOS;
    candidate.ptCurrentPos = POINT{x, y + kCellHeight};
    ImmSetCandidateWindow(imc, &candidate);

    LOGFONTW font{};
    font.lfHeight = -kWideFontHeight;
    font.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(font.lfFaceName, kWideFontName, LF_FACESIZE - 1);
    ImmSetCompositionFontW(imc, &font);

    ImmReleaseContext(hwnd, imc);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch(message) {
    case WM_CREATE:
        QueryPerformanceFrequency(&g.frequency);
        QueryPerformanceCounter(&g.lastTick);
        SetTimer(hwnd, kTimerId, kTimerMs, nullptr);
        if(!g.conpty.Start(hwnd, g.screen.Columns(), g.screen.Rows())) {
            MessageBoxW(hwnd, L"ConPTYを開始できませんでした。Windows 10 1809以降が必要です。",
                L"Terminal", MB_ICONERROR);
            return -1;
        }
        return 0;

    case WM_TERMINAL_DATA: {
        auto* packet = reinterpret_cast<OutputPacket*>(lParam);
        FeedUtf8(packet->bytes);
        ++g.packetsSinceTick;
        g.bytesSinceTick += packet->bytes.size();
        delete packet;
        g.dirty = true;   // 描画はタイマーで行う(まとめて反映)
        return 0;
    }

    case WM_TERMINAL_EXIT:
        DestroyWindow(hwnd);
        return 0;

    case WM_TIMER: {
        if(wParam != kTimerId) break;
        if(!g.dirty && !g.animating) return 0;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        // 経過時間は tick(1/240秒)で渡す。止まっていた後の大きな飛びは12tick(50ms)で抑える
        float dt = (float)((now.QuadPart - g.lastTick.QuadPart) * kTicksPerSecond / g.frequency.QuadPart);
		// アニメを意図的に10倍遅くしたいときはこっち
        // float dt = (float)((now.QuadPart - g.lastTick.QuadPart) * kTicksPerSecond / 10 / g.frequency.QuadPart);
        g.lastTick = now;
        dt = std::clamp(dt, 0.0f, 12.0f);
        g.animating = g.visual.Tick(g.screen, dt);
        LogTick(dt);
        g.packetsSinceTick = 0;
        g.bytesSinceTick = 0;
        g.dirty = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZING:
        SnapSizingRect(wParam, *reinterpret_cast<RECT*>(lParam));
        return TRUE;

    case WM_SIZE:
        if(wParam != SIZE_MINIMIZED) ResizeTerminal(hwnd, LOWORD(lParam), HIWORD(lParam));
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
        ClearSelection(hwnd);   // 入力したら選択は解除する

        if(controlDown && wParam <= 0x1f) {
            char controlCode = (char)wParam;
            g.conpty.Write(std::string(1, controlCode));
        } else if(wParam >= 0x20) {
            char32_t cp = ReceiveChar((wchar_t)wParam);
            if(cp) g.conpty.Write(ToUtf8(cp));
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
        if(SendSpecialKey(wParam)) ClearSelection(hwnd);
        return 0;
    }

    // マウス: ドラッグで範囲選択、ダブルクリックで語を選択、右クリックでコピー/ペースト
    case WM_LBUTTONDOWN: {
        int col, row;
        CellFromPoint(lParam, col, row);
        bool hadSelection = g.selection.active;
        SetCapture(hwnd);
        g.selection.Begin(col, row);
        if(hadSelection) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        int col, row;
        CellFromPoint(lParam, col, row);
        SelectWordAt(g.screen, col, row, g.selection);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if(g.selection.dragging && (wParam & MK_LBUTTON)) {
            int col, row;
            CellFromPoint(lParam, col, row);
            bool wasActive = g.selection.active;
            int oldX = g.selection.caretX, oldY = g.selection.caretY;
            g.selection.Update(col, row);
            if(wasActive != g.selection.active || oldX != col || oldY != row)
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if(GetCapture() == hwnd) ReleaseCapture();
        g.selection.dragging = false;
        return 0;

    case WM_RBUTTONUP:
        if(g.selection.active) {
            CopySelectionToClipboard(hwnd);
            ClearSelection(hwnd);
        } else {
            PasteFromClipboard(hwnd);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(hwnd, &paint);
        RECT client;
        GetClientRect(hwnd, &client);
        g.backBuffer.Ensure(dc, client.right, client.bottom);
        g.visual.Draw(g.backBuffer.dc, client, g.screen, g.fonts, g.selection);
        BitBlt(dc, 0, 0, client.right, client.bottom, g.backBuffer.dc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &paint);
        return 0;
    }

    case WM_SYSKEYDOWN: {
	switch(wParam) {
	case VK_LEFT:
	    g.conpty.Write("\x1b");
	    g.conpty.Write("\x1b[D");
	    return 0;
	case VK_RIGHT:
	    g.conpty.Write("\x1b");
	    g.conpty.Write("\x1b[C");
	    return 0;
	case VK_UP:
	    g.conpty.Write("\x1b");
	    g.conpty.Write("\x1b[A");
	    return 0;
	case VK_DOWN:
	    g.conpty.Write("\x1b");
	    g.conpty.Write("\x1b[B");
	    return 0;
	}
	break;
    }
    case WM_SYSCHAR: {
	g.conpty.Write("\x1b");
	
	char32_t cp = ReceiveChar((wchar_t)wParam);
	if(cp) g.conpty.Write(ToUtf8(cp));
	
	return 0;
    }
    // IME: 既定の窓をそのまま使うが、位置だけカーソルに合わせる(break → DefWindowProc)
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
        PlaceImeWindows(hwnd);
        break;

    case WM_IME_NOTIFY:
        if(wParam == IMN_OPENCANDIDATE || wParam == IMN_CHANGECANDIDATE) PlaceImeWindows(hwnd);
        break;

    case WM_DESTROY:
        KillTimer(hwnd, kTimerId);
        g.conpty.Stop();
        g.fonts.Clear();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    WNDCLASSW windowClass{};
    windowClass.style = CS_DBLCLKS;   // ダブルクリックで語を選択
    windowClass.lpfnWndProc = WndProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"AnimatedVt100Terminal";
    windowClass.hCursor = LoadCursor(nullptr, IDC_IBEAM);
    RegisterClassW(&windowClass);

    // クライアント領域がちょうど既定の桁数×行数になる大きさで作る
    RECT frame = WindowFrame();
    HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName,
        L"Animated VT Terminal", kWindowStyle,
        CW_USEDEFAULT, CW_USEDEFAULT,
        kColumns * kCellWidth + (frame.right - frame.left),
        kRows * kCellHeight + (frame.bottom - frame.top),
        nullptr, nullptr, instance, nullptr);
    if(!hwnd) return 1;

    ShowWindow(hwnd, showCommand);
    UpdateWindow(hwnd);

    MSG message;
    while(GetMessageW(&message, nullptr, 0, 0)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return (int)message.wParam;
}

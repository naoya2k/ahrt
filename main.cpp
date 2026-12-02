// main.cpp — ウィンドウ・描画の土台・キー入力・アプリ全体の組み立て
#include "common.h"
#include <imm.h>
#include "unicode.h"
#include "animation.h"
#include "conpty.h"
#include "renderer.h"
#include "screen.h"
#include "selection.h"
#include "vt_parser.h"


struct App {
    TerminalScreen screen;
    VtParser parser{screen};
    PseudoConsole conpty;
    Renderer renderer;
    VisualTerminal visual;
    Selection selection;
    Utf8Decoder utf8;
    wchar_t highSurrogate = 0;   // WM_CHARで届いたサロゲートペアの前半
    bool dirty = true;        // 画面内容が変わった(Tickが必要)
    bool animating = false;   // アニメーション継続中
    bool needsDraw = true;    // 描き直しが要る(WM_PAINT、選択の変化など)
    bool inSizeMove = false;  // 窓をドラッグで動かす・大きさを変えている最中
    LARGE_INTEGER lastTick{};
    LARGE_INTEGER frequency{};
    int packetsSinceTick = 0;   // 調査用: 前回の Tick から届いた ConPTY の出力の回数とバイト数
    size_t bytesSinceTick = 0;
} g;

// デバッグ用: 環境変数 VTTERM_ANIMLOG にファイル名を入れると、Tick ごとの出現の分類を追記する
FILE* AnimLog() {
    static FILE* log = [] {
        char path[MAX_PATH];
        if(GetEnvironmentVariableA("VTTERM_ANIMLOG", path, sizeof(path)) == 0) return (FILE*)nullptr;
        return fopen(path, "a");
    }();
    return log;
}

double MillisecondsSince(const LARGE_INTEGER& start) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (now.QuadPart - start.QuadPart) * 1000.0 / g.frequency.QuadPart;
}

void LogTick(float dt) {
    FILE* log = AnimLog();
    if(!log) return;
    static const char* names[] = {"typed", "burst", "bulk", "reveal", "move", "vanish", "-"};
    const auto& s = g.visual.stats;
    if(g.packetsSinceTick == 0 && s.written == 0 && s.moved == 0 && s.vanished == 0 && s.revealed == 0 &&
       s.scrolledOut == 0)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // draw / glyphs は直前に描いたフレームのもの(EndDraw の垂直同期の待ちを含む)
    fprintf(log, "%10.1fms dt=%4.1f pk=%d bytes=%zu | new=%d rows=%d -> %s | rewriteMove=%d runShift=%d move=%d vanish=%d reveal=%d | scroll=%d%s%s out=%d in=%d infer(changed=%d best=%d votes=%d rows=%d-%d) | fw=%d vanishFw=%d | draw=%.2fms endDraw=%.2fms glyphs=%d\n",
        now.QuadPart * 1000.0 / g.frequency.QuadPart, dt, g.packetsSinceTick, g.bytesSinceTick,
        s.written, s.writtenRows, names[(int)s.appear], s.rewrittenMoves, s.runShifts, s.moved,
        s.vanished, s.revealed, s.scrollDelta, s.inferredScroll ? "*" : "", s.inferFromHint ? "(key)" : "",
        s.scrolledOut, s.scrolledIn,
        s.inferChangedRows, s.inferBest, s.inferVotes, s.inferTop, s.inferBottom, s.fireworks, s.vanishFireworks,
        g.renderer.lastDrawMs, g.renderer.lastEndDrawMs, g.renderer.lastGlyphs);
    fflush(log);
}

// 1フレーム: 画面の内容が変わったか、アニメーション中なら表示の状態を進め、描いて画面に出す。
// waited: スワップチェーンの「次のフレームを描いてよい」の合図を、呼ぶ側がもう待ったか。
// 待っていなければここで待つ(待たずに出すと合図の数がずれ、その後ずっと表示が遅れる)
void Frame(bool waited) {
    if(!waited) g.renderer.WaitForFrame();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // 経過時間は tick(1/240秒)で渡す。止まっていた後の大きな飛びは12tick(50ms)で抑える
    float dt = (float)((now.QuadPart - g.lastTick.QuadPart) * kTicksPerSecond / g.frequency.QuadPart);
    // アニメを意図的に10倍遅くしたいときはこっち
    // float dt = (float)((now.QuadPart - g.lastTick.QuadPart) * kTicksPerSecond / 10 / g.frequency.QuadPart);
    g.lastTick = now;
    dt = std::clamp(dt, 0.0f, 12.0f);
    if(g.dirty || g.animating) {
        g.animating = g.visual.Tick(g.screen, dt);
        LogTick(dt);
        g.packetsSinceTick = 0;
        g.bytesSinceTick = 0;
        g.dirty = false;
    }
    g.renderer.Draw(g.screen, g.visual, g.selection);
    g.needsDraw = false;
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
    case VK_PRIOR: bytes = "\x1b[5~"; g.visual.HintPage(-1); break;   // ページ送りの手がかり
    case VK_NEXT: bytes = "\x1b[6~"; g.visual.HintPage(+1); break;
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
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    g.conpty.Resize(cols, rows);
    if(FILE* log = AnimLog()) {   // 調査用: ConPTY の大きさの変更にかかった時間
        fprintf(log, "resize %dx%d: conpty=%.2fms\n", cols, rows, MillisecondsSince(start));
        fflush(log);
    }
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
        if(!g.renderer.Init(hwnd)) {
            MessageBoxW(hwnd, L"Direct3D 11 / Direct2D / DirectWrite を初期化できませんでした。",
                L"Terminal", MB_ICONERROR);
            return -1;
        }
        // 花火を文字のインクの中心から出すため、中心の求め方を Visual層へ渡す
        g.visual.glyphCenter = [](char32_t ch, int cells, float& cx, float& cy) {
            g.renderer.InkCenter(ch, cells, cx, cy);
        };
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
        g.dirty = true;   // 描画は次のフレームでまとめて反映する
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
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZING:
        SnapSizingRect(wParam, *reinterpret_cast<RECT*>(lParam));
        return TRUE;

    case WM_SIZE:
        if(wParam == SIZE_MINIMIZED) return 0;
        {
            LARGE_INTEGER start;
            QueryPerformanceCounter(&start);
            g.renderer.Resize(LOWORD(lParam), HIWORD(lParam));   // 描画先は毎回ウィンドウの大きさに合わせる
            if(FILE* log = AnimLog()) {   // 調査用: 描画先の作り直しにかかった時間
                fprintf(log, "resize %dx%dpx: renderer=%.2fms\n", LOWORD(lParam), HIWORD(lParam),
                        MillisecondsSince(start));
                fflush(log);
            }
        }
        ResizeTerminal(hwnd, LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DISPLAYCHANGE:
        InvalidateRect(hwnd, nullptr, FALSE);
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
            if(controlCode == 0x16) g.visual.HintPage(+1);   // C-v(emacs の次のページ)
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
        // 描くのはメッセージループ(垂直同期に合わせる)。ここでは「描き直しが要る」と覚えるだけ。
        // ただし窓のドラッグ中は Windows 自身のループが回っていて、こちらのループが回らないので、ここで描く
        PAINTSTRUCT paint;
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        g.needsDraw = true;
        if(g.inSizeMove) Frame(false);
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
	if(wParam == L'v') g.visual.HintPage(-1);   // M-v(emacs の前のページ)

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
        g.conpty.Stop();
        g.renderer.Release();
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

    // メッセージループ: 描くものがあるとき(画面の内容が変わった、アニメーション中、描き直しが要る)は、
    // スワップチェーンが「次のフレームを描いてよい」と合図するのを待って1フレーム描く(垂直同期、
    // 溜めるフレームは1枚)。描くものが無いときは、メッセージだけを待つ(CPU を使わない)
    for(;;) {
        bool want = g.dirty || g.animating || g.needsDraw;
        HANDLE wait = g.renderer.FrameWaitHandle();
        DWORD count = (want && wait) ? 1 : 0;
        DWORD timeout = !want ? INFINITE : (wait ? INFINITE : 16);   // 合図が無い環境では約16msごと
        DWORD result = MsgWaitForMultipleObjectsEx(count, count ? &wait : nullptr, timeout,
                                                   QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if((count && result == WAIT_OBJECT_0) || result == WAIT_TIMEOUT) {
            Frame(count && result == WAIT_OBJECT_0);   // 合図を待って来たのなら、もう待たない
            continue;
        }
        MSG message;
        while(PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if(message.message == WM_QUIT) return (int)message.wParam;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

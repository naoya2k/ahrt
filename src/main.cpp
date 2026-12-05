// SPDX-License-Identifier: Apache-2.0
// main.cpp — ウィンドウ・描画の土台・キー入力・アプリ全体の組み立て
#include "common.h"
#include <imm.h>
#include <commctrl.h>
#include "unicode.h"
#include "animation.h"
#include "conpty.h"
#include "ime.h"
#include "keys.h"
#include "renderer.h"
#include "screen.h"
#include "selection.h"
#include "settings.h"
#include "settings_dialog.h"
#include "vt_parser.h"

constexpr UINT kSysCommandSettings = 0x0010;   // システムメニューの「設定」(下位4ビットは使えない)
constexpr UINT kSysCommandCopy = 0x0020;       // システムメニューの「コピー」
constexpr UINT kSysCommandPaste = 0x0030;      // システムメニューの「貼り付け」


struct App {
    TerminalScreen screen;
    VtParser parser{screen};
    PseudoConsole conpty;
    Renderer renderer;
    VisualTerminal visual;
    Selection selection;
    Utf8Decoder utf8;
    AppSettings settings;
    CellMetrics cell;            // セルの大きさとフォント(Renderer と VisualTerminal にも同じものを渡す)
    std::wstring shellOverride;  // 起動時の引数で指定したシェル(空なら設定のシェル)
    wchar_t highSurrogate = 0;   // WM_CHARで届いたサロゲートペアの前半
    int wheelRemainder = 0;      // ホイールの、まだ1段に満たない回転
    bool dirty = true;        // 画面内容が変わった(Tickが必要)
    bool animating = false;   // アニメーション継続中
    bool needsDraw = true;    // 描き直しが要る(WM_PAINT、選択の変化など)
    bool exposureDraw = false;   // 露出(目の慣れ)が動いている間だけ描き続ける(画面の中身は変わらない)
    bool inSizeMove = false;  // 窓をドラッグで動かす・大きさを変えている最中
    LARGE_INTEGER lastTick{};
    CompositionView ime;         // IME の変換中の文字列
    CompositionView committed;   // 確定してシェルへ送った文字列(送り返されてくるまで描き続ける)
    LARGE_INTEGER committedAt{};
    LARGE_INTEGER enterAt{};     // 最後に Enter を押した時刻(Enter の直後をゆっくりにする設定のため)
    LARGE_INTEGER frequency{};
    int packetsSinceTick = 0;   // 調査用: 前回の Tick から届いた ConPTY の出力の回数とバイト数
    size_t bytesSinceTick = 0;
} g;

// デバッグ用: 環境変数 AHRT_ANIMLOG にファイル名を入れると、Tick ごとの出現の分類を追記する
FILE* AnimLog() {
    static FILE* log = [] {
        char path[MAX_PATH];
        if(GetEnvironmentVariableA("AHRT_ANIMLOG", path, sizeof(path)) == 0) return (FILE*)nullptr;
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
    fprintf(log, "%10.1fms dt=%4.1f pk=%d bytes=%zu | new=%d rows=%d -> %s | rewriteMove=%d runShift=%d move=%d vanish=%d reveal=%d | scroll=%d%s%s out=%d in=%d infer(changed=%d best=%d votes=%d rows=%d-%d) | fw=%d(skip=%d) vanishFw=%d | draw=%.2fms endDraw=%.2fms glyphs=%d | exposure=%.2f bright=%.4f luma=%.4f around=%.4f\n",
        now.QuadPart * 1000.0 / g.frequency.QuadPart, dt, g.packetsSinceTick, g.bytesSinceTick,
        s.written, s.writtenRows, names[(int)s.appear], s.rewrittenMoves, s.runShifts, s.moved,
        s.vanished, s.revealed, s.scrollDelta, s.inferredScroll ? "*" : "", s.inferFromHint ? "(key)" : "",
        s.scrolledOut, s.scrolledIn,
        s.inferChangedRows, s.inferBest, s.inferVotes, s.inferTop, s.inferBottom, s.fireworks, s.fireworksSuppressed, s.vanishFireworks,
        g.renderer.lastDrawMs, g.renderer.lastEndDrawMs, g.renderer.lastGlyphs,
        g.renderer.Exposure(), g.renderer.ExposureMeasured(), g.renderer.BrightnessMeasured(),
        g.renderer.BrightnessAroundCursor());
    fflush(log);
}

// 1フレーム: 画面の内容が変わったか、アニメーション中なら表示の状態を進め、描いて画面に出す。
// waited: スワップチェーンの「次のフレームを描いてよい」の合図を、呼ぶ側がもう待ったか。
// 待っていなければここで待つ(待たずに出すと合図の数がずれ、その後ずっと表示が遅れる)
void Frame(bool waited) {
    if(!waited) g.renderer.WaitForFrame();
    // 露出のためだけに描くフレームでなければ、画面の中身が変わりうる(露出の測りが追いつくまで描き続けさせる)
    if(g.dirty || g.animating || g.needsDraw) g.renderer.ExpectChange();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // 経過時間は tick(1/240秒)で渡す。止まっていた後の大きな飛びは12tick(50ms)で抑える
    float dt = (float)((now.QuadPart - g.lastTick.QuadPart) * kTicksPerSecond / g.frequency.QuadPart);
    g.lastTick = now;
    dt = std::clamp(dt, 0.0f, 12.0f);
    float realDt = dt;   // 速さの設定やスローで変わらない時間(カーソルの明滅)
    // 確定した文字列が送り返されてこない(アプリが表示しない)ときは、0.2秒で描くのをやめる
    if(g.committed.active && now.QuadPart - g.committedAt.QuadPart > g.frequency.QuadPart / 5) {
        g.committed.Clear();
        if(!g.ime.active) g.renderer.composition.Clear();
    }
    // アニメーションの時間の進み方: 設定の速さに、ゆっくりにするキーを押している間はその速さを掛ける。
    // 「どのキーでも押している間は 1/2」(設定)と重なったら、遅いほうを使う(掛け合わせない)
    float speed = g.settings.animationSpeed / 100.0f;
    float hold = 1.0f;
    if(g.settings.SlowKeyDown()) hold = std::min(hold, g.settings.slowSpeed / 100.0f);
    if(g.settings.anyKeySlow && AppSettings::AnyKeyDown()) hold = std::min(hold, AppSettings::kAnyKeySpeed);
    // 押した瞬間にいきなり遅くし、離した瞬間にいきなり戻す(ゲームのスローモーションと同じ。
    // なめらかに切り替えると、押した手応えがぼやける)
    float scale = speed * hold;
    // Enter を押した直後(1/15 秒)は 1/10 の速さ(設定)。コマンドの出力の出だしをゆっくり見せる
    if(g.settings.enterSlow && g.enterAt.QuadPart != 0 &&
       (now.QuadPart - g.enterAt.QuadPart) < (LONGLONG)(g.frequency.QuadPart * AppSettings::kEnterSlowSeconds))
        scale = std::min(scale, speed * AppSettings::kEnterSlowSpeed);
    dt *= scale;
    g.renderer.exposureTimeScale = scale;
    if(g.dirty || g.animating) {
        g.animating = g.visual.Tick(g.screen, dt, realDt);
        LogTick(dt);
        g.packetsSinceTick = 0;
        g.bytesSinceTick = 0;
        g.dirty = false;
    }
    g.renderer.Draw(g.screen, g.visual, g.selection);
    // 変換中の文字列の動き(押しのけ、下線、走る光)が続いている間は描き続ける
    g.needsDraw = g.renderer.CompositionAnimating();
    g.exposureDraw = g.renderer.ExposureAdapting();
}

void FeedUtf8(const std::string& bytes) {
    // デバッグ用: 環境変数 AHRT_TRACE にファイル名を入れると、受信した生バイトを追記する
    static FILE* trace = [] {
        char path[MAX_PATH];
        if(GetEnvironmentVariableA("AHRT_TRACE", path, sizeof(path)) == 0) return (FILE*)nullptr;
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

// スクロールバッファをさかのぼって見る位置を動かす(正 = 過去へ)
void ScrollViewBy(HWND hwnd, int lines) {
    if(g.screen.ScrollView(lines) == 0) return;
    g.selection.Clear();   // 選択は見えているセルの座標なので、見る位置が動くと意味を失う
    g.dirty = true;
    InvalidateRect(hwnd, nullptr, FALSE);
}

// キー入力をシェルへ送る。さかのぼって見ていたら、いまの画面へ戻る
void WriteToShell(const std::string& bytes) {
    if(g.screen.ViewOffset() > 0) {
        g.screen.ScrollViewToBottom();
        g.selection.Clear();
        g.dirty = true;
    }
    g.visual.RestartCursorBlink();   // 打っている間はカーソルを大きな矩形のままにし、明滅をやり直す
    g.dirty = true;
    g.conpty.Write(bytes);
}

// 上下左右の矢印キー(dir は 'A' 'B' 'C' 'D')。アプリケーションモード(CSI ? 1 h)なら ESC O A の形
std::string ArrowKey(char dir) {
    return std::string(g.screen.AppCursorKeys() ? "\x1bO" : "\x1b[") + dir;
}

// 特殊キーをシェルへ送る(修飾キーつきも xterm と同じ形で。keys.h)。送ったら true。
// 送ったキーが WM_CHAR / WM_SYSCHAR も生んでいたら(Ctrl+Enter の LF、Ctrl+Backspace の DEL など)、
// 同じキーを二重に送らないよう、それを捨てる
bool SendSpecialKey(HWND hwnd, WPARAM key, KeyModifiers mods) {
    std::string bytes = SpecialKeySequence((unsigned)key, mods, g.screen.AppCursorKeys());
    if(bytes.empty()) return false;
    if(mods.Code() == 1) {   // ページ送りの手がかり
        if(key == VK_PRIOR) g.visual.HintPage(-1);
        else if(key == VK_NEXT) g.visual.HintPage(+1);
    }
    WriteToShell(bytes);
    if(key == VK_RETURN || key == VK_BACK || key == VK_TAB || key == VK_ESCAPE) {   // 文字も生むキーだけ
        MSG pending;
        PeekMessageW(&pending, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);
    }
    return true;
}
// マウスホイール。notches は回した段数(正 = 奥へ = 上へ)。3つのモードがある:
//   1. アプリがマウスの報告を求めている(CSI ? 1000 h など): ホイールをボタン 64/65 として報告する
//   2. 代替画面(less、vim など)で、ホイールを矢印キーにするモード(CSI ? 1007 h、既定で有効): 上下の矢印キーを送る
//   3. それ以外: スクロールバッファをさかのぼって見る
// Shift を押しながら回すと、いつでも 3 になる(アプリに渡さず、端末の側でさかのぼる)
void HandleWheel(HWND hwnd, int notches, WPARAM wParam, LPARAM lParam) {
    WORD keys = GET_KEYSTATE_WPARAM(wParam);
    bool shift = (keys & MK_SHIFT) != 0;
    if(!shift && g.screen.MouseTracking() != 0) {
        POINT p{(short)LOWORD(lParam), (short)HIWORD(lParam)};   // ホイールは画面座標で届く
        ScreenToClient(hwnd, &p);
        int col = std::clamp((int)p.x / g.cell.width, 0, g.screen.Columns() - 1) + 1;
        int row = std::clamp((int)p.y / g.cell.height, 0, g.screen.Rows() - 1) + 1;
        int button = (notches > 0 ? 64 : 65) + ((keys & MK_CONTROL) ? 16 : 0);
        for(int i = 0; i < std::abs(notches); ++i) {
            char report[32];
            if(g.screen.MouseSgr()) {
                snprintf(report, sizeof(report), "\x1b[<%d;%d;%dM", button, col, row);
            } else {
                if(col > 223 || row > 223) return;   // 従来の形式では送れない位置
                snprintf(report, sizeof(report), "\x1b[M%c%c%c", 32 + button, 32 + col, 32 + row);
            }
            WriteToShell(report);
        }
        return;
    }
    if(!shift && g.screen.AlternateScreen() && g.screen.AlternateScroll()) {
        std::string key = ArrowKey(notches > 0 ? 'A' : 'B');
        std::string bytes;
        for(int i = 0; i < std::abs(notches) * 3; ++i) bytes += key;
        WriteToShell(bytes);
        return;
    }
    ScrollViewBy(hwnd, notches * 3);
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
    col = std::clamp((int)(short)LOWORD(lParam) / g.cell.width, 0, g.screen.Columns() - 1);
    row = std::clamp((int)(short)HIWORD(lParam) / g.cell.height, 0, g.screen.Rows() - 1);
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
    int cols = std::max(kMinColumns, (int)(r.right - r.left - frameW + g.cell.width / 2) / g.cell.width);
    int rows = std::max(kMinRows, (int)(r.bottom - r.top - frameH + g.cell.height / 2) / g.cell.height);
    int w = cols * g.cell.width + frameW, h = rows * g.cell.height + frameH;
    if(edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) r.left = r.right - w;
    else r.right = r.left + w;
    if(edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r.top = r.bottom - h;
    else r.bottom = r.top + h;
}

// リサイズ中に、桁数×行数を小さな札(ツールチップ)で、ドラッグ中のウィンドウの中央に出す。
// window はドラッグ中の矩形(画面座標。セルの整数倍にそろえた後のもの)
void ShowSizeTip(HWND hwnd, const RECT& window) {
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
    if(window.right <= window.left) {   // 隠す
        SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&info);
        return;
    }
    RECT frame = WindowFrame();
    int cols = std::max(kMinColumns, (int)(window.right - window.left - (frame.right - frame.left)) / g.cell.width);
    int rows = std::max(kMinRows, (int)(window.bottom - window.top - (frame.bottom - frame.top)) / g.cell.height);
    swprintf(text, std::size(text), L"%d × %d", cols, rows);
    SendMessageW(tip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&info);
    SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&info);
    RECT tipRect;
    GetWindowRect(tip, &tipRect);
    int x = (window.left + window.right - (tipRect.right - tipRect.left)) / 2;
    int y = (window.top + window.bottom - (tipRect.bottom - tipRect.top)) / 2;
    SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
}

void HideSizeTip(HWND hwnd) {
    ShowSizeTip(hwnd, RECT{0, 0, 0, 0});
}

// クライアント領域の大きさから桁数・行数を決め、変わったら画面と ConPTY を作り直す
void ResizeTerminal(HWND hwnd, int clientW, int clientH) {
    int cols = std::max(kMinColumns, clientW / g.cell.width);
    int rows = std::max(kMinRows, clientH / g.cell.height);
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
    WriteToShell(PasteText(text, g.screen.BracketedPaste()));
}

// ---------------------------------------------------------------------------
// 設定
// ---------------------------------------------------------------------------
// 設定の値を、表示側と描画側へ渡す
void ApplySettings() {
    // 花火の白い玉は、設定の 100% が最初の版の 1/16。レンズフレアは 100% が最初の版と同じ強さ
    g.visual.config.sparkFlash = g.settings.sparkFlash / 400.0f;
    g.renderer.flareIntensity = 0.6f * g.settings.flareStrength / 100.0f;
    g.renderer.cursorIntensity = g.settings.cursorBrightness / 100.0f;
    // 露出(目の慣れ): 100% で 2.6(最初の 1.3 では暗くなり方が物足りなかったので2倍に)
    g.renderer.exposureStrength = 2.6f * g.settings.exposureStrength / 100.0f;
    // 全体が暗いときに明るくする: 100% で、真っ暗に近い画面を最大 1.3 倍に
    g.renderer.brightenStrength = 0.3f * g.settings.brightenStrength / 100.0f;
    g.needsDraw = true;
}

void PlaceImeWindows(HWND hwnd);

// 設定のフォントから、セルの大きさを測る
CellMetrics CellFromSettings() {
    return Renderer::MeasureCell(g.settings.fontName, g.settings.wideFontName, g.settings.fontSize,
                                 g.settings.lineGap);
}

// 設定のフォントが変わっていたら、描画・表示に渡し、桁数・行数はそのままでウィンドウの大きさを変える。
// 最大化中、または画面に収まらないときは、ウィンドウの大きさに合わせて桁数・行数のほうが変わる
void ApplyFont(HWND hwnd) {
    CellMetrics cell = CellFromSettings();
    if(cell == g.cell) return;
    int cols = g.screen.Columns(), rows = g.screen.Rows();
    g.cell = cell;
    g.renderer.SetCellMetrics(cell);
    g.visual.SetCellMetrics(cell);
    g.dirty = true;
    g.needsDraw = true;

    if(!IsZoomed(hwnd)) {
        RECT frame = WindowFrame();
        int w = cols * cell.width + (frame.right - frame.left);
        int h = rows * cell.height + (frame.bottom - frame.top);
        RECT window;
        GetWindowRect(hwnd, &window);
        MONITORINFO monitor{sizeof(monitor)};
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
    ResizeTerminal(hwnd, client.right, client.bottom);
    if(g.ime.active) PlaceImeWindows(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// 端末のリセット: 画面・スクロールバッファ・色・モードを初期状態に戻し、ConPTY に画面全体を送り直させる。
// ConPTY は前に送った画面との差分しか送らないので、こちらで消しただけでは、変わらない所が空のままになる。
// 大きさを一度変えて戻すと、ConPTY は画面全体を描き直して送ってくる(シェルにも大きさの変更が伝わる)
void ResetTerminal(HWND hwnd) {
    g.screen.Reset();
    g.selection.Clear();
    int cols = g.screen.Columns(), rows = g.screen.Rows();
    g.conpty.Resize(cols - 1, rows);
    g.conpty.Resize(cols, rows);
    g.dirty = true;
    InvalidateRect(hwnd, nullptr, FALSE);
}

void ShowSettings(HWND hwnd) {
    SettingsDialogHooks hooks;
    hooks.changed = [hwnd] {
        ApplySettings();
        ApplyFont(hwnd);
    };
    hooks.resetTerminal = [hwnd] { ResetTerminal(hwnd); };
    hooks.listFonts = Renderer::ListFonts;
    hooks.currentSize = [](int& columns, int& rows) {
        columns = g.screen.Columns();
        rows = g.screen.Rows();
    };
    OpenSettingsDialog(hwnd, &g.settings, hooks);
}

// ---------------------------------------------------------------------------
// IME(on-the-spot): 変換中の文字列を、IME の窓ではなく端末の画面の中(カーソルの位置)に描く
// ---------------------------------------------------------------------------
// 変換中の文字列の並べ始め(いまのカーソルのセル)
void CompositionOrigin(int& col, int& row) {
    col = g.screen.CursorX();
    row = g.screen.CursorY() + g.screen.ViewOffset();
}

// 変換中の文字列の中で、候補の窓を出す位置(変換中の文節の先頭。無ければカーソル)のセル
void CompositionAnchor(int& col, int& row) {
    int c0, r0;
    CompositionOrigin(c0, r0);
    std::vector<CompositionCell> cells;
    LayoutComposition(g.ime, c0, r0, g.screen.Columns(), cells);
    size_t at = (size_t)std::clamp(g.ime.caret, 0, (int)g.ime.text.size());
    for(size_t i = 0; i < g.ime.target.size(); ++i) {
        if(g.ime.target[i]) { at = i; break; }
    }
    col = cells[at].col;
    row = cells[at].row;
}

std::wstring ImmString(HIMC imc, DWORD kind) {
    LONG bytes = ImmGetCompositionStringW(imc, kind, nullptr, 0);
    if(bytes <= 0) return L"";
    std::wstring s(bytes / sizeof(wchar_t), L'\0');
    ImmGetCompositionStringW(imc, kind, s.data(), bytes);
    return s;
}

// IME から変換中の文字列・文節・カーソルを読み、確定した文字列があればシェルへ送る
void UpdateComposition(HWND hwnd, LPARAM flags) {
    HIMC imc = ImmGetContext(hwnd);
    if(!imc) return;
    if(flags & GCS_RESULTSTR) {
        std::u32string result = Utf16ToCodepoints(ImmString(imc, GCS_RESULTSTR));
        std::string bytes;
        for(char32_t cp : result) bytes += ToUtf8(cp);
        // 確定: シェルへ送る。送り返されてきた文字が、ふつうの出現として(波と花火つきで)現れる。
        // 送り返されてくるまでの一瞬に何も見えなくならないよう、確定した文字列をしばらく描き続ける
        if(!bytes.empty()) {
            WriteToShell(bytes);
            g.committed = g.ime;
            g.committed.text = result;
            g.committed.target.assign(result.size(), 0);
            g.committed.clauseStart.assign(result.size(), 0);
            g.committed.caret = (int)result.size();
            g.committed.active = true;
            QueryPerformanceCounter(&g.committedAt);
        }
    }
    if(flags & GCS_COMPSTR) {
        std::wstring text16 = ImmString(imc, GCS_COMPSTR);
        std::vector<int> index;
        CompositionView next;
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

        // 打った文字(文字列が伸び、カーソルの左に新しい文字が来た)から、入力と同じ火花を出す。
        // 変換(Space)で文字列が入れ替わるときは出さない
        if(next.text.size() > g.ime.text.size() && next.caret > 0 && next.caret <= (int)next.text.size() &&
           next.text.compare(0, g.ime.text.size(), g.ime.text) == 0) {
            int c0, r0;
            CompositionOrigin(c0, r0);
            std::vector<CompositionCell> cells;
            LayoutComposition(next, c0, r0, g.screen.Columns(), cells);
            const CompositionCell& c = cells[next.caret - 1];
            g.visual.Spark(next.text[next.caret - 1], c.cells, (float)(c.col * g.cell.width),
                           (float)(c.row * g.cell.height));
        }
        g.ime = next;
    } else if(flags & GCS_RESULTSTR) {
        g.ime.Clear();   // 確定だけで、変換中の文字列が残っていない
    }
    ImmReleaseContext(hwnd, imc);
    g.renderer.composition = g.ime.active ? g.ime : g.committed;
    g.visual.RestartCursorBlink();
    g.dirty = true;
    InvalidateRect(hwnd, nullptr, FALSE);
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
    if(on != g.renderer.imeOn) {
        g.renderer.imeOn = on;
        g.needsDraw = true;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// IME の候補の窓を、変換中の文節の下へ出す(文字列の行を覆わないように)
void PlaceImeWindows(HWND hwnd) {
    HIMC imc = ImmGetContext(hwnd);
    if(!imc) return;

    int col, row;
    CompositionAnchor(col, row);
    int x = col * g.cell.width, y = row * g.cell.height;

    // IME によっては、候補の窓の位置を変換中の窓の位置から決めるので、こちらも合わせておく(窓は出さない)
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = POINT{x, y};
    ImmSetCompositionWindow(imc, &composition);

    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_EXCLUDE;
    candidate.ptCurrentPos = POINT{x, y + g.cell.height};
    candidate.rcArea = RECT{x, y, x + g.cell.width * 2, y + g.cell.height};
    ImmSetCandidateWindow(imc, &candidate);

    LOGFONTW font{};
    font.lfHeight = -g.cell.wideFontHeight;
    font.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(font.lfFaceName, g.cell.wideFont.c_str(), LF_FACESIZE - 1);
    ImmSetCompositionFontW(imc, &font);

    ImmReleaseContext(hwnd, imc);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch(message) {
    case WM_CREATE:
        QueryPerformanceFrequency(&g.frequency);
        QueryPerformanceCounter(&g.lastTick);
        g.visual.SetCellMetrics(g.cell);
        if(!g.renderer.Init(hwnd, g.cell)) {
            MessageBoxW(hwnd, L"Direct3D 11 / Direct2D / DirectWrite を初期化できませんでした。",
                L"Terminal", MB_ICONERROR);
            return -1;
        }
        // 花火を文字のインクの中心から出すため、中心の求め方を Visual層へ渡す
        g.visual.glyphCenter = [](char32_t ch, int cells, float& cx, float& cy) {
            g.renderer.InkCenter(ch, cells, cx, cy);
        };
        // カラーの絵文字の花火を、その絵文字の色にするため、主な色の求め方を渡す
        g.visual.glyphPalette = [](char32_t ch, COLORREF* colors, int max) {
            return g.renderer.Palette(ch, colors, max);
        };
        {
            const std::wstring& shell = g.shellOverride.empty() ? g.settings.shell : g.shellOverride;
            if(!g.conpty.Start(hwnd, g.screen.Columns(), g.screen.Rows(), shell)) {
                std::wstring text = L"シェルを起動できませんでした。\n\n" + shell +
                    L"\n\nコマンドを確かめてください(設定画面の「シェル」、または起動時の引数)。"
                    L"ConPTY には Windows 10 1809 以降が必要です。";
                MessageBoxW(hwnd, text.c_str(), L"Terminal", MB_ICONERROR);
                // 設定のシェルが悪いと二度と起動できなくなるので、次回は既定に戻す
                if(g.shellOverride.empty()) {
                    g.settings.shell = AppSettings::kDefaultShell;
                    g.settings.Save();
                }
                return -1;
            }
        }
        ApplySettings();
        // システムメニュー(タイトルバーの右クリック、Alt+Space)に「コピー」「貼り付け」「設定」を足す
        if(HMENU menu = GetSystemMenu(hwnd, FALSE)) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kSysCommandCopy, L"コピー(&C)\tCtrl+Shift+C");
            AppendMenuW(menu, MF_STRING, kSysCommandPaste, L"貼り付け(&P)\tCtrl+Shift+V");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kSysCommandSettings, L"設定(&S)…");
        }
        return 0;

    case WM_INITMENUPOPUP:
        // システムメニューを開くとき: 選択が無ければ「コピー」、クリップボードに文字が無ければ「貼り付け」を灰色に
        if(HIWORD(lParam)) {
            HMENU menu = (HMENU)wParam;
            EnableMenuItem(menu, kSysCommandCopy, MF_BYCOMMAND | (g.selection.active ? MF_ENABLED : MF_GRAYED));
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
        FeedUtf8(packet->bytes);
        ++g.packetsSinceTick;
        g.bytesSinceTick += packet->bytes.size();
        delete packet;
        g.dirty = true;   // 描画は次のフレームでまとめて反映する
        // 確定した文字列は、シェルが送り返してきたら描くのをやめる(本物の文字が出現する)
        if(g.committed.active) {
            g.committed.Clear();
            if(!g.ime.active) g.renderer.composition.Clear();
        }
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

    case WM_ERASEBKGND:
        return 1;

    case WM_SIZING:
        SnapSizingRect(wParam, *reinterpret_cast<RECT*>(lParam));
        ShowSizeTip(hwnd, *reinterpret_cast<RECT*>(lParam));   // 桁数×行数を札で出す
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

        if(controlDown && wParam == L' ') {
            WriteToShell(std::string(1, '\0'));   // Ctrl+Space: NUL(emacs の set-mark など)
        } else if(controlDown && wParam <= 0x1f) {
            char controlCode = (char)wParam;
            if(controlCode == 0x16) g.visual.HintPage(+1);   // C-v(emacs の次のページ)
            WriteToShell(std::string(1, controlCode));
        } else if(wParam >= 0x20) {
            char32_t cp = ReceiveChar((wchar_t)wParam);
            if(cp) WriteToShell(ToUtf8(cp));
        }
        return 0;
    }

    case WM_KEYDOWN: {
        if(wParam == VK_RETURN) QueryPerformanceCounter(&g.enterAt);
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
        // Shift+PageUp / PageDown: スクロールバッファを1ページずつさかのぼる・戻る(主画面だけ)
        if((wParam == VK_PRIOR || wParam == VK_NEXT) && shiftDown && !controlDown &&
           !g.screen.AlternateScreen()) {
            int page = std::max(1, g.screen.Rows() - 1);
            ScrollViewBy(hwnd, wParam == VK_PRIOR ? page : -page);
            return 0;
        }
        KeyModifiers mods;
        mods.shift = shiftDown;
        mods.control = controlDown;
        if(SendSpecialKey(hwnd, wParam, mods)) ClearSelection(hwnd);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        g.wheelRemainder += GET_WHEEL_DELTA_WPARAM(wParam);
        int notches = g.wheelRemainder / WHEEL_DELTA;   // 細かく回るホイールは、1段ぶん溜まってから
        g.wheelRemainder -= notches * WHEEL_DELTA;
        if(notches != 0) HandleWheel(hwnd, notches, wParam, lParam);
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
        // Alt と一緒の特殊キーと、F10(Alt なしでもメニューのキーとして WM_SYSKEYDOWN で届く)
        KeyModifiers mods;
        mods.alt = (lParam & (1 << 29)) != 0;
        mods.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        mods.control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if(wParam == VK_F4 && mods.alt) break;   // Alt+F4: 閉じる(DefWindowProc に任せる)
        // Alt だけの矢印: ESC を前に付けて送る(従来どおり。emacs の M-←など)
        if(mods.alt && !mods.shift && !mods.control) {
            switch(wParam) {
            case VK_LEFT: WriteToShell("\x1b" + ArrowKey('D')); return 0;
            case VK_RIGHT: WriteToShell("\x1b" + ArrowKey('C')); return 0;
            case VK_UP: WriteToShell("\x1b" + ArrowKey('A')); return 0;
            case VK_DOWN: WriteToShell("\x1b" + ArrowKey('B')); return 0;
            }
        }
        if(SendSpecialKey(hwnd, wParam, mods)) {
            ClearSelection(hwnd);
            return 0;
        }
        break;
    }
    case WM_SYSCHAR: {
        if(wParam == L' ') break;   // Alt+Space: システムメニューを開く(DefWindowProc に任せる)
        if(wParam == L'v') g.visual.HintPage(-1);   // M-v(emacs の前のページ)
        char32_t cp = ReceiveChar((wchar_t)wParam);
        WriteToShell("\x1b" + (cp ? ToUtf8(cp) : std::string()));
        return 0;
    }
    // IME: 既定の窓をそのまま使うが、位置だけカーソルに合わせる(break → DefWindowProc)
    // IME(on-the-spot): 変換中の窓は出させず、変換中の文字列を自分で描く。
    // WM_IME_STARTCOMPOSITION / WM_IME_COMPOSITION は DefWindowProc に渡さない
    // (渡すと IME の窓が出て、確定した文字が WM_IME_CHAR → WM_CHAR でもう一度届く)
    case WM_IME_SETCONTEXT:
        lParam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
        UpdateImeOpen(hwnd);
        return DefWindowProcW(hwnd, message, wParam, lParam);

    case WM_IME_STARTCOMPOSITION:
        if(g.screen.ViewOffset() > 0) {   // さかのぼって見ていたら、いまの画面へ戻る(入力の場所を見せる)
            g.screen.ScrollViewToBottom();
            g.selection.Clear();
            g.dirty = true;
        }
        g.ime.Clear();
        PlaceImeWindows(hwnd);
        return 0;

    case WM_IME_COMPOSITION:
        UpdateComposition(hwnd, lParam);
        PlaceImeWindows(hwnd);
        return 0;

    case WM_IME_ENDCOMPOSITION:
        g.ime.Clear();
        g.renderer.composition = g.committed;   // 確定した文字列は、送り返されてくるまで描き続ける
        g.dirty = true;
        InvalidateRect(hwnd, nullptr, FALSE);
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
    g.settings.Load();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};   // リサイズ中の札(ツールチップ)
    InitCommonControlsEx(&controls);
    g.cell = CellFromSettings();   // 窓の大きさを決めるため、窓を作る前に測る
    // 引数があれば、それを起動するシェルにする(設定より優先。保存はしない)。例: ahrt.exe pwsh.exe -NoLogo
    if(commandLine) {
        std::wstring args = commandLine;
        size_t first = args.find_first_not_of(L" \t");
        if(first != std::wstring::npos) g.shellOverride = args.substr(first);
    }

    WNDCLASSEXW windowClass{sizeof(windowClass)};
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
    g.screen.Resize(g.settings.columns, g.settings.rows);
    RECT frame = WindowFrame();
    HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName,
        L"AHRT", kWindowStyle,
        CW_USEDEFAULT, CW_USEDEFAULT,
        g.settings.columns * g.cell.width + (frame.right - frame.left),
        g.settings.rows * g.cell.height + (frame.bottom - frame.top),
        nullptr, nullptr, instance, nullptr);
    if(!hwnd) return 1;

    ShowWindow(hwnd, showCommand);
    UpdateWindow(hwnd);

    // メッセージループ: 描くものがあるとき(画面の内容が変わった、アニメーション中、描き直しが要る)は、
    // スワップチェーンが「次のフレームを描いてよい」と合図するのを待って1フレーム描く(垂直同期、
    // 溜めるフレームは1枚)。描くものが無いときは、メッセージだけを待つ(CPU を使わない)
    for(;;) {
        bool want = g.dirty || g.animating || g.needsDraw || g.exposureDraw;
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
            if(SettingsDialogMessage(&message)) continue;   // 設定画面のキー操作(Tab、Esc)
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

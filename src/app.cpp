// SPDX-License-Identifier: Apache-2.0
// app.cpp — アプリのコアロジック(app.h)。OS に依らない入力・出力・フレームの進め方
#include "app.h"
#include "keywords.h"
#include <algorithm>
#include <cstdlib>

FILE* App::AnimLog() {
    static FILE* log = [] {
        const char* path = std::getenv("AHRT_ANIMLOG");
        return (path && *path) ? fopen(path, "a") : (FILE*)nullptr;
    }();
    return log;
}

double App::MillisecondsSince(Clock::time_point start) const {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

static std::wstring WideFromUtf8(const std::string& utf8) {
    Utf8Decoder decoder;
    std::vector<char32_t> chars;
    decoder.Feed(utf8, chars);
    std::wstring text;
    text.reserve(chars.size());
    for(char32_t c : chars) {
        wchar_t unit[2];
        text.append(unit, ToUtf16(c, unit));
    }
    return text;
}

App::App() {
    // アプリがクリップボードに書く(OSC 52): UTF-8 を UTF-16 にして OS の層へ渡す。読み出しには答えない。
    // 改行はアプリが送ったまま渡す(OS の決まりに合わせるのは OS の層)
    parser.clipboardWrite = [this](const std::string& utf8) {
        if(!settings.clipboardWrite || !setClipboard) return;
        if(playing_) return;   // 再生中は書かない(記録の中身はよそから来たものかもしれない。貼り付けると、
                               // 仕込まれたコマンドが走る)
        std::wstring text = WideFromUtf8(utf8);
        if(!text.empty()) setClipboard(text);
    };
    parser.titleChanged = [this](const std::u32string& title) { SetAppTitle(SanitizeTitle(title)); };
    // 端末への問い合わせの返事: 疑似端末が自分で答えないとき(forkpty)だけ送る。再生中は送らない
    parser.reply = [this](const std::string& bytes) {
        if(pty && pty->AnswersQueries() && !playing_) pty->Write(bytes);
    };
}

void App::SetAppTitle(std::wstring title) {
    if(title == appTitle_) return;
    appTitle_ = std::move(title);
    if(titleChanged) titleChanged();
}

std::wstring App::ProgramsEndedByClose() const {
    if(!settings.confirmClose || !pty || playing_) return {};
    constexpr size_t kMaxNames = 6;   // 確かめる窓が大きくなりすぎないように
    std::vector<std::string> names;
    for(std::string& name : pty->RunningPrograms())
        if(std::find(names.begin(), names.end(), name) == names.end()) names.push_back(std::move(name));
    std::wstring text;
    for(size_t i = 0; i < names.size() && i < kMaxNames; ++i) text += (i ? L", " : L"") + WideFromUtf8(names[i]);
    if(names.size() > kMaxNames) text += L", …";
    return text;
}

void App::Start() {
    lastTick_ = Now();
    visual.SetCellMetrics(cell);
    // 花火を文字のインクの中心から出すため、中心の求め方を Visual層へ渡す
    visual.glyphCenter = [this](char32_t ch, int cells, float& cx, float& cy) {
        display->InkCenter(ch, cells, cx, cy);
    };
    // カラーの絵文字の花火を、その絵文字の色にするため、主な色の求め方を渡す
    visual.glyphPalette = [this](char32_t ch, Color* colors, int max) {
        return display->Palette(ch, colors, max);
    };
}

void App::LogTick(float dt) {
    FILE* log = AnimLog();
    if(!log) return;
    const auto& s = visual.stats;
    // カーソル(影のカーソルの調査用): 落ち着いていない間か、影が出ている間、または見え方が変わったとき
    static bool lastVisible = true;
    if(s.candCol != s.targetCol || s.candRow != s.targetRow || s.ghostAlpha > 0 || s.cursorVisible != lastVisible) {
        double ms = std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
        fprintf(log, "%10.1fms cursor vis=%d cand=%d,%d target=%d,%d ghost=%.2f pk=%d\n", ms,
                s.cursorVisible, s.candCol, s.candRow, s.targetCol, s.targetRow, s.ghostAlpha,
                packetsSinceTick_);
    }
    lastVisible = s.cursorVisible;
    if(packetsSinceTick_ == 0 && s.written == 0 && s.moved == 0 && s.vanished == 0 && s.revealed == 0 &&
       s.scrolledOut == 0 && s.recolored == 0 && s.restyled == 0)
        return;
    double nowMs = std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
    DisplayStats d = display->Stats();
    // draw / glyphs は直前に描いたフレームのもの(垂直同期の待ちを含む)
    fprintf(log, "%10.1fms dt=%4.1f pk=%d bytes=%zu | new=%d rows=%d -> %s recolor=%d keyword=%d restyle=%d | rewriteMove=%d runShift=%d move=%d vanish=%d reveal=%d | scroll=%d%s%s out=%d in=%d infer(changed=%d best=%d votes=%d rows=%d-%d) | fw=%d(skip=%d) vanishFw=%d | lig=%d shaped=%d tick=%.2fms | draw=%.2fms endDraw=%.2fms glyphs=%d | exposure=%.2f bright=%.4f luma=%.4f around=%.4f | sync=%d\n",
        nowMs, dt, packetsSinceTick_, bytesSinceTick_,
        s.written, s.writtenRows, AnimKindName(s.appear), s.recolored, s.keywords, s.restyled, s.rewrittenMoves, s.runShifts, s.moved,
        s.vanished, s.revealed, s.scrollDelta, s.inferredScroll ? "*" : "", s.inferFromHint ? "(key)" : "",
        s.scrolledOut, s.scrolledIn,
        s.inferChangedRows, s.inferBest, s.inferVotes, s.inferTop, s.inferBottom, s.fireworks, s.fireworksSuppressed, s.vanishFireworks,
        s.ligatures, s.shapedRuns, tickMs_, d.drawMs, d.endDrawMs, d.glyphs, d.exposure, d.bright, d.luma, d.around, syncHeldFrames_);
    fflush(log);
}

// 1フレーム: 画面の内容が変わったか、アニメーション中なら表示の状態を進め、描いて画面に出す。
// 「次のフレームを描いてよい」の合図を呼ぶ側が待っていなければ、ここで待つ
// (待たずに出すと合図の数がずれ、その後ずっと表示が遅れる)
void App::Frame(bool waited) {
    if(!waited) display->WaitForFrame();
    // 記録: スクロールバッファをさかのぼって見る位置が変わっていたら書く(ホイール、Shift+PageUp、ミニマップ、
    // 入力でいまの画面へ戻ったときなど。どこで変わっても、ここでまとめて拾う)
    if(recorder.Active() && screen.ViewOffset() != recordedView_) {
        recordedView_ = screen.ViewOffset();
        recorder.Mark("view " + std::to_string(recordedView_));
    }
    // 露出のためだけに描くフレームでなければ、画面の中身が変わりうる(露出の測りが追いつくまで描き続けさせる)
    if(dirty_ || animating_ || needsDraw_) display->ExpectChange();
    Clock::time_point now = Now();
    if(virtualClock_) display->SetVirtualTime(std::chrono::duration<double>(now.time_since_epoch()).count());
    // 経過時間は tick(1/240秒)で渡す。止まっていた後の大きな飛びは12tick(50ms)で抑える
    float dt = (float)(std::chrono::duration<double>(now - lastTick_).count() * kTicksPerSecond);
    lastTick_ = now;
    dt = std::clamp(dt, 0.0f, 12.0f);
    float realDt = dt;   // 速さの設定やスローで変わらない時間(カーソルの明滅)
    StepAutoScroll(realDt / (float)kTicksPerSecond);
    StepMinimapPush(realDt / (float)kTicksPerSecond);
    // 確定した文字列が送り返されてこない(アプリが表示しない)ときは、0.2秒で描くのをやめる
    if(committed.active && now - committedAt_ > std::chrono::milliseconds(200)) {
        committed.Clear();
        ShowComposition();
    }
    // アニメーションの時間の進み方: 設定の速さに、ゆっくりにするキーを押している間はその速さを掛ける。
    // 「どのキーでも押している間は 1/2」(設定)と重なったら、遅いほうを使う(掛け合わせない)
    float speed = settings.animationSpeed / 100.0f;
    float hold = 1.0f;
    if(slowKeyHeld && slowKeyHeld(settings.slowKey)) hold = std::min(hold, settings.slowSpeed / 100.0f);
    if(settings.anyKeySlow && anyKeyHeld && anyKeyHeld()) hold = std::min(hold, AppSettings::kAnyKeySpeed);
    // 押した瞬間にいきなり遅くし、離した瞬間にいきなり戻す(ゲームのスローモーションと同じ。
    // なめらかに切り替えると、押した手応えがぼやける)
    float scale = speed * hold;
    // 再生: 実際に過ぎた時間だけ進める(ゆっくりにするキーを押している間は、その速さで)。
    // 速さの設定と Enter の直後のゆっくりは、アニメーションだけに効かせ、出力の届く時刻は変えない
    if(PlaybackRunning()) {
        double seconds = std::chrono::duration<double>(now - playClock_).count();
        playClock_ = now;
        AdvancePlayback(seconds * hold);
    }
    // Enter を押した直後(1/15 秒)は 1/10 の速さ(設定)。コマンドの出力の出だしをゆっくり見せる
    if(settings.enterSlow && enterPressed_ &&
       std::chrono::duration<double>(now - enterAt_).count() < AppSettings::kEnterSlowSeconds)
        scale = std::min(scale, speed * AppSettings::kEnterSlowSpeed);
    dt *= scale;
    display->SetTimeScale(scale);
    double tickMs = 0;
    if(dirty_ || animating_) {
        const auto tickStart = Clock::now();
        visual.SetLift(LiftRows());
        if(committed.active) visual.AwaitLiftScroll();
        animating_ = visual.Tick(screen, dt, realDt);
        tickMs_ = MillisecondsSince(tickStart);
        tickMs = tickMs_;
        LogTick(dt);
        syncHeldFrames_ = 0;
        packetsSinceTick_ = 0;
        bytesSinceTick_ = 0;
        dirty_ = false;
    }
    display->NoteTickMs(tickMs);
    display->Draw(screen, visual, selection);
    // 変換中の文字列の動き(押しのけ、下線、走る光)が続いている間は描き続ける
    needsDraw_ = display->CompositionAnimating();
    exposureDraw_ = display->ExposureAdapting();
}

void App::FeedUtf8(const std::string& bytes, std::vector<char32_t>* decoded) {
    // デバッグ用: 環境変数 AHRT_TRACE にファイル名を入れると、受信した生バイトを追記する
    static FILE* trace = [] {
        const char* path = std::getenv("AHRT_TRACE");
        return (path && *path) ? fopen(path, "ab") : (FILE*)nullptr;
    }();
    if(trace) {
        fwrite(bytes.data(), 1, bytes.size(), trace);
        fflush(trace);
    }
    std::vector<char32_t> text;
    utf8_.Feed(bytes, text);
    parser.Feed(text);
    if(decoded) *decoded = std::move(text);
}

// 同期出力を待つのは、h を受けてから l を受けるまで(kSyncTimeout で打ち切る)と、l を受けた後の
// 「ConPTY の次の描画が届くまで」(kSyncTail で打ち切る)。
// ConPTY は、アプリの h / l を受けたその場で送ってくるが、画面の中身は自分の描画の周期(約16ms)で送る。
// そのため、l の前にアプリが書いた中身の一部が、l より後に届く(試したところ、l の 10〜13ms 後)。
// l を受けてすぐ描くと、1画面が2回に分かれて届いたのと同じになる
bool App::SyncHeld() const {
    Clock::time_point now = Now();
    if(screen.SyncOutput()) return now - syncSince_ < kSyncTimeout;
    return syncTail_ && now - syncEndAt_ < kSyncTail;
}

int App::SyncWaitMs() const {
    Clock::time_point until;
    if(screen.SyncOutput()) until = syncSince_ + kSyncTimeout;
    else if(syncTail_) until = syncEndAt_ + kSyncTail;
    else return -1;
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Now());
    return left.count() > 0 ? (int)left.count() + 1 : -1;
}

void App::OnOutput(const std::string& bytes) {
    bool syncWas = screen.SyncOutput();
    uint64_t beginsWas = screen.SyncBegins();
    const bool alternateWas = screen.AlternateScreen();
    // l の後に、次の出力が届いた: ConPTY の描画が追いついたので、もう待たない(この出力も含めて描く)
    syncTail_ = false;
    recorder.Output(bytes);
    std::vector<char32_t> decoded;
    FeedUtf8(bytes, committed.active ? &decoded : nullptr);
    if(screen.AlternateScreen() != alternateWas) selection.Clear();   // 画面が入れ替わったので、選んだ文字はもう無い
    SyncSelection();
    // 同期出力: 新しく h を受けたら(続けて受けたときも)、そこから待ち時間を数える。
    // この出力で l を受けたら(h と l が同じ出力に入っていたときも)、ConPTY の次の描画を待ち始める
    if(screen.SyncBegins() != beginsWas && screen.SyncOutput()) syncSince_ = Now();
    if(!screen.SyncOutput() && (syncWas || screen.SyncBegins() != beginsWas)) {
        syncTail_ = true;
        syncEndAt_ = Now();
    }
    if(screen.SyncOutput() || syncTail_) ++syncHeldFrames_;
    ++packetsSinceTick_;
    bytesSinceTick_ += bytes.size();
    dirty_ = true;   // 描画は次のフレームでまとめて反映する
    // 確定した文字列は、シェルが送り返してきたら描くのをやめる(本物の文字が出現する)。
    // 途中までしか届いていなければ、残りは描き続ける(行末では、空白やカーソル移動だけが先に届くこともある)。
    // 1文字も合わず、別の文字が届いたら、別の形で表示するアプリなのでやめる
    if(committed.active) {
        bool other = false;
        const size_t echoed = EchoedCount(committed.text, decoded, other);
        for(size_t i = 0; i < echoed; ++i) compositionGone_ += std::max(1, CharWidth(committed.text[i]));
        if((echoed == 0 && other) || echoed == committed.text.size()) {
            committed.Clear();
        } else if(echoed > 0) {
            committed.text.erase(0, echoed);
            committed.target.assign(committed.text.size(), 0);
            committed.clauseStart.assign(committed.text.size(), 0);
            committed.caret = (int)committed.text.size();
        }
        ShowComposition();
    }
}

void App::ScrollViewBy(int lines) {
    if(screen.ScrollView(lines) == 0) return;
    SyncSelection();
    dirty_ = true;
    if(invalidate) invalidate();
}

void App::SyncSelection() {
    const long long top = screen.TopLine();
    if(top == selectionTop_) return;
    if(selection.active || selection.dragging) selection.Shift((int)(selectionTop_ - top));
    if(!selection.dragging) selection.hotEnd = Selection::kNoEnd;   // 端がマウスの下から動いた
    selectionTop_ = top;
}

bool App::DragSelection(int x, int y, int clientHeight) {
    if(!selection.dragging) return false;
    // 端の 1 px も外に数える(最大化した窓では、マウスはその外へ出られない)
    float beyond = 0;
    if(y <= 0) beyond = (float)y / cell.height - 1.0f;
    else if(y >= clientHeight - 1) beyond = (float)(y - (clientHeight - 1)) / cell.height + 1.0f;
    if(beyond * autoScroll_ <= 0) autoScrollRest_ = autoScrollHeld_ = 0;   // 始めたか、向きが変わった
    autoScroll_ = beyond;
    int col, row;
    CellAt(x, y, col, row);
    const bool wasActive = selection.active;
    const int oldX = selection.caretX, oldY = selection.caretY;
    if(selection.adjusting) {   // 端の縁は、いちばん近い文字の境目に付ける
        const int border = std::clamp((int)std::lround((float)x / cell.width), 0, screen.Columns());
        selection.MoveToBorder(border, row, screen.Columns());
    } else {
        selection.Update(col, row);
    }
    return wasActive != selection.active || oldX != selection.caretX || oldY != selection.caretY;
}

int App::SelectionEndAt(int x, int y) const {
    const float reach = std::max(cell.width * 0.5f, 5.0f * cell.Scale());
    int best = Selection::kNoEnd;
    float nearest = reach;
    for(int end : {Selection::kStart, Selection::kEnd}) {
        int border, row, col, at;
        if(!SelectionBorder(screen, selection, end, border, row)) continue;
        CellAt(x, y, col, at);
        const float distance = std::fabs((float)(x - border * cell.width));
        if(at != row || y < 0 || distance > nearest) continue;
        nearest = distance;
        best = end;
    }
    return best;
}

void App::GrabSelectionEnd(int end) {
    if(!selection.active || end == Selection::kNoEnd) return;
    selection.MoveEnd(end);
    selection.dragging = selection.adjusting = true;
    needsDraw_ = true;
}

bool App::AutoScrolling() const {
    if(!selection.dragging || autoScroll_ == 0 || screen.AlternateScreen()) return false;
    return autoScroll_ < 0 ? screen.ViewOffset() < screen.HistorySize() : screen.ViewOffset() > 0;
}

// 端に触れただけなら 1 秒に 12 行。端から離れるほど(距離の 1.5 乗で)、1 秒を過ぎたら続けるほど(8 倍まで)速くなる。
// 離れられない最大化した窓でも、待てば長い範囲を選べる
void App::StepAutoScroll(float seconds) {
    if(!AutoScrolling()) return;
    autoScrollHeld_ += seconds;
    const float speed = std::min(12.0f * std::pow(std::fabs(autoScroll_), 1.5f) * std::clamp(autoScrollHeld_, 1.0f, 8.0f), 1500.0f);
    autoScrollRest_ += speed * seconds;
    const int lines = (int)autoScrollRest_;
    if(lines == 0) return;
    autoScrollRest_ -= (float)lines;
    ScrollViewBy(autoScroll_ < 0 ? lines : -lines);
}

// ドラッグ中は、いまの画面まで戻り切らない(戻るとミニマップが消えて、ドラッグが続けられない)
void App::ViewFromMinimap(int top) {
    const int history = screen.HistorySize();
    if(history > 0) ScrollViewBy(std::clamp(history - top, 1, history) - screen.ViewOffset());
}

void App::DragMinimap(float y, float height) {
    float beyond = 0;
    if(y < 0) beyond = y / cell.height - 1.0f;
    else if(y > height) beyond = (y - height) / cell.height + 1.0f;
    if(beyond * minimapPush_ <= 0) minimapPushHeld_ = minimapPushRest_ = 0;   // 始めたか、向きが変わった
    minimapPush_ = beyond;
    if(!MinimapPushing()) ViewFromMinimap(minimap.ViewTopAt(y / std::max(1.0f, height), screen.Rows()));
}

void App::DragMinimapBar(float t) {
    minimapPush_ = 0;
    ViewFromMinimap(minimap.JumpTo(t, screen.Rows()));
}

bool App::MinimapPushing() const {
    if(minimapPush_ == 0 || screen.AlternateScreen()) return false;
    return minimapPush_ < 0 ? screen.ViewOffset() < screen.HistorySize() && minimap.first > 0
                            : screen.ViewOffset() > 1 && minimap.first + minimap.count < minimap.total;
}

// 1 秒に、地図の高さの 1/4 から。離れるほど、続けるほど速くする(1 秒に、地図 3 枚分まで)
void App::StepMinimapPush(float seconds) {
    if(!MinimapPushing()) return;
    minimapPushHeld_ += seconds;
    const float speed = minimap.count * std::min(0.25f * std::fabs(minimapPush_) * std::clamp(minimapPushHeld_, 1.0f, 4.0f), 3.0f);
    minimapPushRest_ += speed * seconds;
    const int lines = (int)minimapPushRest_;
    if(lines == 0) return;
    minimapPushRest_ -= (float)lines;
    // 見ている所を地図の端に付けて押すと、描くときに地図がずれる(MinimapWindow::Update)
    ViewFromMinimap(minimapPush_ < 0 ? minimap.first - lines : minimap.first + minimap.count - screen.Rows() + lines);
}

void App::WriteToShell(const std::string& bytes) {
    if(screen.ViewOffset() > 0) {
        screen.ScrollViewToBottom();
        selection.Clear();
        SyncSelection();
        dirty_ = true;
    }
    visual.RestartCursorBlink();   // 打っている間はカーソルを大きな矩形のままにし、明滅をやり直す
    dirty_ = true;
    // デバッグ用: 環境変数 AHRT_INPUTLOG にファイル名を入れると、シェルへ送ったバイト(キー入力、貼り付け、
    // マウスの報告など)を追記する(AHRT_TRACE は受け取った側)
    static FILE* inputLog = [] {
        const char* path = std::getenv("AHRT_INPUTLOG");
        return (path && *path) ? fopen(path, "ab") : (FILE*)nullptr;
    }();
    if(inputLog) {
        fwrite(bytes.data(), 1, bytes.size(), inputLog);
        fflush(inputLog);
    }
    if(pty) pty->Write(bytes);
}

// 上下左右の矢印キー(dir は 'A' 'B' 'C' 'D')。アプリケーションモード(CSI ? 1 h)なら ESC O A の形
std::string App::ArrowKey(char dir) const {
    return std::string(screen.AppCursorKeys() ? "\x1bO" : "\x1b[") + dir;
}

bool App::KeyDown(Key key, KeyModifiers mods) {
    // 再生中は、シェルへは何も送らない(スクロールバッファをさかのぼるキーだけ効かせる)
    if(playing_ && !((key == Key::PageUp || key == Key::PageDown) && mods.shift)) return true;
    if(key == Key::Enter && !mods.alt) {   // Enter の直後をゆっくりにする設定のため
        enterAt_ = Now();
        enterPressed_ = true;
        recorder.Mark("enter");
    }
    // Shift+PageUp / PageDown: スクロールバッファを1ページずつさかのぼる・戻る(主画面だけ)
    if((key == Key::PageUp || key == Key::PageDown) && mods.shift && !mods.control && !mods.alt &&
       !screen.AlternateScreen()) {
        int page = std::max(1, screen.Rows() - 1);
        ScrollViewBy(key == Key::PageUp ? page : -page);
        return true;
    }
    // Alt だけの矢印: ESC を前に付けて送る(従来どおり。emacs の M-←など)
    if(mods.alt && !mods.shift && !mods.control) {
        switch(key) {
        case Key::Left: WriteToShell("\x1b" + ArrowKey('D')); return true;
        case Key::Right: WriteToShell("\x1b" + ArrowKey('C')); return true;
        case Key::Up: WriteToShell("\x1b" + ArrowKey('A')); return true;
        case Key::Down: WriteToShell("\x1b" + ArrowKey('B')); return true;
        default: break;
        }
    }
    // 特殊キーをシェルへ送る(修飾キーつきも xterm と同じ形で。keys.h)
    std::string bytes = SpecialKeySequence(key, mods, screen.AppCursorKeys());
    if(bytes.empty()) return false;
    if(mods.Code() == 1) {   // ページ送り・矢印キーの手がかり
        if(key == Key::PageUp) visual.HintPage(-1);
        else if(key == Key::PageDown) visual.HintPage(+1);
        else if(key == Key::Up) visual.HintArrow(0, -1);
        else if(key == Key::Down) visual.HintArrow(0, +1);
        else if(key == Key::Left) visual.HintArrow(-1, 0);
        else if(key == Key::Right) visual.HintArrow(+1, 0);
    }
    WriteToShell(bytes);
    ClearSelection();   // 入力したら選択は解除する
    return true;
}

void App::TypeChar(char32_t ch, bool control) {
    if(playing_) {   // 再生中: Space で一時停止・再開。ほかの文字は使わない
        if(ch == U' ' && !control) TogglePlaybackPause();
        return;
    }
    ClearSelection();   // 入力したら選択は解除する
    if(control && ch == U' ') {
        WriteToShell(std::string(1, '\0'));   // Ctrl+Space: NUL(emacs の set-mark など)
    } else if(control && ch <= 0x1f) {
        char controlCode = (char)ch;
        if(controlCode == 0x16) visual.HintPage(+1);   // C-v(emacs の次のページ)
        WriteToShell(std::string(1, controlCode));
    } else if(ch >= 0x20) {
        WriteToShell(ToUtf8(ch));
    }
}

bool App::KeyWithoutChar(char32_t ch, KeyModifiers mods) {
    if(!mods.control || ch < 0x20 || ch == 0x7f) return false;
    // 制御文字にできる文字(英字は大文字・小文字とも)
    int code = -1;
    if(ch >= U'a' && ch <= U'z') code = (int)(ch - 0x60);
    else if(ch >= U'@' && ch <= U'_') code = (int)(ch - 0x40);
    else if(ch == U'?') code = 0x7f;
    else if(ch == U' ') code = 0;
    if(code >= 0) {
        ClearSelection();
        WriteToShell((mods.alt ? std::string("\x1b") : std::string()) + std::string(1, (char)code));
        return true;
    }
    if(!settings.modifyOtherKeys) return false;
    ClearSelection();
    WriteToShell("\x1b[27;" + std::to_string(mods.Code()) + ";" + std::to_string((uint32_t)ch) + "~");
    return true;
}

void App::TypeAltChar(char32_t ch) {
    if(ch == U'v') visual.HintPage(-1);   // M-v(emacs の前のページ)
    WriteToShell("\x1b" + (ch ? ToUtf8(ch) : std::string()));
}

// マウスホイール。3つのモードがある:
//   1. アプリがマウスの報告を求めている(CSI ? 1000 h など): ホイールをボタン 64/65 として報告する
//   2. 代替画面(less、vim など)で、ホイールを矢印キーにするモード(CSI ? 1007 h、既定で有効): 上下の矢印キーを送る
//   3. それ以外: スクロールバッファをさかのぼって見る
// Shift を押しながら回すと、いつでも 3 になる(アプリに渡さず、端末の側でさかのぼる)
void App::Wheel(int notches, int col, int row, bool shift, bool control) {
    if(!shift && screen.MouseTracking() != 0) {
        if(ime.active) return;   // 変換中はアプリへ送らない(下の MouseReporting と同じ)
        int button = (notches > 0 ? 64 : 65) + (control ? 16 : 0);
        for(int i = 0; i < std::abs(notches); ++i) SendMouseReport(button, col, row, false);
        return;
    }
    if(!shift && screen.AlternateScreen() && screen.AlternateScroll()) {
        std::string key = ArrowKey(notches > 0 ? 'A' : 'B');
        std::string bytes;
        for(int i = 0; i < std::abs(notches) * 3; ++i) bytes += key;
        WriteToShell(bytes);
        return;
    }
    ScrollViewBy(notches * 3);
}

// マウスの報告の形(xterm と同じ):
//   code = ボタン(0 左, 1 中, 2 右。従来の形での「離した」は 3)+ 動き 32 + Shift 4 + Alt 8 + Ctrl 16
//   SGR 形式(CSI ? 1006 h): ESC [ < code ; 列 ; 行 M(押した・動いた)/ m(離した)
//   従来の形: ESC [ M と、code・列・行に 32 を足した3バイト(列・行が 223 を超えると送れない)
void App::SendMouseReport(int code, int col, int row, bool release) {
    int c = std::clamp(col, 0, screen.Columns() - 1) + 1;   // 報告は 1 から数える
    int r = std::clamp(row, 0, screen.Rows() - 1) + 1;
    char report[32];
    if(screen.MouseSgr()) {
        snprintf(report, sizeof(report), "\x1b[<%d;%d;%d%c", code, c, r, release ? 'm' : 'M');
    } else {
        if(c > 223 || r > 223) return;   // 従来の形では送れない位置
        if(release) code = (code & ~3) | 3;
        snprintf(report, sizeof(report), "\x1b[M%c%c%c", 32 + code, 32 + c, 32 + r);
    }
    WriteToShell(report);
}

bool App::MouseReporting(bool shift) const {
    return !shift && screen.MouseTracking() != 0 && !ime.active && screen.ViewOffset() == 0;
}

static int MouseModifierBits(KeyModifiers mods) {
    return (mods.shift ? 4 : 0) + (mods.alt ? 8 : 0) + (mods.control ? 16 : 0);
}

bool App::MouseButton(int button, bool down, int col, int row, KeyModifiers mods, int x, int y) {
    if(!MouseReporting(mods.shift)) return false;
    int mode = screen.MouseTracking();
    if(mode == 9) {   // X10: 押したときだけ、修飾なしで
        if(down) SendMouseReport(button, col, row, false);
    } else {
        SendMouseReport(button + MouseModifierBits(mods), col, row, !down);
    }
    mouseCol_ = col;
    mouseRow_ = row;
    // アプリへクリックが届いた手応えとして、押した所から小さな火花を出す
    if(down) {
        visual.SparkClick((float)x, (float)y);
        animating_ = true;
        if(invalidate) invalidate();
    }
    return true;
}

bool App::MouseMove(int col, int row, int held, KeyModifiers mods) {
    if(!MouseReporting(mods.shift)) return false;
    int mode = screen.MouseTracking();
    bool wants = mode == 1003 || (mode == 1002 && held >= 0);
    if(!wants) return mode != 9 && held >= 0;   // 1000: ボタンを押しての移動は送らないが、範囲選択にもしない
    col = std::clamp(col, 0, screen.Columns() - 1);
    row = std::clamp(row, 0, screen.Rows() - 1);
    if(col == mouseCol_ && row == mouseRow_) return true;
    mouseCol_ = col;
    mouseRow_ = row;
    SendMouseReport((held >= 0 ? held : 3) + 32 + MouseModifierBits(mods), col, row, false);
    return true;
}

void App::CellAt(int x, int y, int& col, int& row) const {
    col = std::clamp(x / cell.width, 0, screen.Columns() - 1);
    row = std::clamp((y + (int)visual.LiftPx()) / cell.height, 0, screen.Rows() - 1);
}

void App::ClearSelection() {
    if(!selection.active && !selection.dragging) return;
    selection.Clear();
    if(invalidate) invalidate();
}

void App::SelectLine(int row) {
    SelectLineAt(screen, row, selection);
    int sx, sy, ex, ey;
    selection.Normalized(sx, sy, ex, ey);
    for(int y = sy; y <= ey; ++y) {
        int first = -1, last = -1;
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& c = screen.CellAt(x, y);
            if(c.ch == U' ' && c.width != 0) continue;
            if(first < 0) first = x;
            last = x;
        }
        if(first < 0) continue;   // 空の行からは出さない
        visual.SparkLine((float)(first * cell.width), (float)((last + 1) * cell.width), (float)(y * cell.height));
    }
    animating_ = true;
    if(invalidate) invalidate();
}

std::wstring App::SelectedText() const {
    return SelectionText(screen, selection);
}

void App::Paste(const std::wstring& text) {
    if(text.empty()) return;
    ClearSelection();
    WriteToShell(PasteText(text, screen.BracketedPaste()));
}

void App::ResizeToClient(int width, int height) {
    if(playing_) return;   // 再生中は記録の大きさのまま(SetPlaybackSize)
    int cols = std::max(kMinColumns, width / cell.width);
    int rows = std::max(kMinRows, height / cell.height);
    if(cols == screen.Columns() && rows == screen.Rows()) return;
    screen.Resize(cols, rows);
    recorder.Resize(cols, rows);
    Clock::time_point start = Clock::now();
    if(pty) pty->Resize(cols, rows);
    if(FILE* log = AnimLog()) {   // 調査用: シェルの大きさの変更にかかった時間
        fprintf(log, "resize %dx%d: conpty=%.2fms\n", cols, rows, MillisecondsSince(start));
        fflush(log);
    }
    selection.Clear();   // セル座標の選択は、大きさが変わると意味を失う
    SyncSelection();
    dirty_ = true;
    if(invalidate) invalidate();
    if(titleChanged) titleChanged();   // タイトルの形に {size} があれば変わる
}

void App::ApplySettings() {
    // 花火の白い玉と火花の、設定 100% のときの倍率は tuning.h の spark.flash・spark.brightness。
    // (白い玉は最初の版の 1/16 から始まり、光の量で描くときは 0.3.0 の 25%(白い玉)・50%(火花)にし、
    // 0.3.1 の後、どちらの描き方でもさらに半分にした)。レンズフレアは 100% が最初の版と同じ強さ
    // 明るさのつまみの % は「見た目の明るさ」の倍率。光の量で描くときは、光の量を (%)^2.2 倍にする
    // (光の量を半分にしても、ガンマをかけて表示すると 0.73 倍にしか見えず、つまみの効きが弱かった)。
    // 100% のときはどちらの描き方でも今までと同じ
    auto seen = [&](int percent) {
        float k = percent / 100.0f;
        return settings.linearLight ? std::pow(k, 2.2f) : k;
    };
    // 細かい調整の値(settings.ini の [tuning])を、いまの描き方に合わせて決める。100% のときの倍率もここから
    const Tuning tune = ResolveTuning(settings.tuning, settings.linearLight);
    visual.config.tune = tune;
    visual.config.sparkFlash = tune.sparkFlash * seen(settings.sparkFlash);
    visual.config.sparkBrightness = settings.sparksEnabled ? tune.sparkBrightness * seen(settings.sparkBrightness) : 0.0f;
    AnimationConfig& c = visual.config;
    c.typed.popTicks = tune.typedPop;
    c.typed.popScale = settings.appearEnabled ? tune.typedPopScale : 0.0f;
    c.typed.glowTicks = tune.typedGlow;
    c.typed.glowHueSpeed = tune.typedHueSpeed;
    c.burst.flashTicks = tune.burstFlash;
    c.burst.flashIntensity = tune.burstFlashIntensity;
    c.burst.startDelayTicks = tune.burstStartDelay;
    c.recolor.holdTicks = tune.recolorHold;
    c.recolor.fadeTicks = tune.recolorFade;
    c.recolor.hueSpeed = tune.recolorHueSpeed;
    c.bulk.holdTicks = tune.bulkHold;
    c.bulk.fadeTicks = tune.bulkFade;
    c.bulk.intensity = tune.bulkIntensity;
    c.bulk.white = tune.bulkWhite;
    c.reveal.fadeInTicks = tune.revealFadeIn;
    c.ligature.popTicks = tune.ligaturePop;
    c.ligature.popScale = tune.ligaturePopScale;
    c.ligature.glowTicks = tune.ligatureGlow;
    c.ligature.hueSpeed = tune.ligatureHueSpeed;
    c.ligature.glowIntensity = tune.ligatureIntensity;
    c.ligature.sparks = (int)std::lround(tune.ligatureSparks);
    c.ligature.rainbow = tune.ligatureRainbow;
    c.ligature.separate = tune.ligatureSeparate;
    c.ligature.holdTicks = tune.ligatureHold;
    c.ligature.holdScale = tune.ligatureHoldScale;
    c.ligature.snapTicks = tune.ligatureSnap;
    c.ligature.split.popScale = tune.ligatureSplitPopScale;
    c.ligature.split.glowTicks = tune.ligatureSplitGlow;
    c.ligature.split.glowIntensity = tune.ligatureSplitIntensity;
    c.ligature.split.rainbow = tune.ligatureSplitRainbow;
    c.ligature.split.sparks = (int)std::lround(tune.ligatureSplitSparks);
    c.ligature.split.separate = tune.ligatureSplitSeparate;
    c.ligature.split.settleTicks = tune.ligatureSplitSettle;
    // 打った文字を虹色にしない設定では、合字も自分の色のまま光る(虹色になるのはキーワードだけ)
    if(!settings.typedRainbow) c.ligature.rainbow = c.ligature.split.rainbow = 0.0f;
    // 文字出現効果を切っていれば、合字もふくらまず、光らず、離れない(形はすぐに変わる。火花は花火の設定に従う)
    if(!settings.appearEnabled) {
        c.ligature.popTicks = c.ligature.glowTicks = c.ligature.split.glowTicks = 0.0f;
        c.ligature.holdTicks = c.ligature.snapTicks = 0.0f;
        c.ligature.separate = c.ligature.split.separate = 0.0f;
    }
    // 合字: 使うなら、文字の並びの形の求め方を Visual層へ渡す。使う・使わないや太字の表し方(太字の顔が変わる)を
    // 変えたら、覚えている形を忘れる(次の更新で決め直す。光らない)
    const bool ligatures = settings.ligatures;
    if(ligatures != (bool)visual.shapeRun || settings.boldStyle != appliedBoldStyle_) {
        if(ligatures) {
            visual.shapeRun = [this](const char32_t* text, int n, int style, uint16_t* forms) {
                display->ShapeRun(text, n, style, forms);
            };
        } else {
            visual.shapeRun = nullptr;
        }
        visual.ResetForms();
        appliedBoldStyle_ = settings.boldStyle;
        dirty_ = true;
    }
    c.fadeTicks = tune.eraseFade;
    c.fadeStart = tune.eraseStartLight;
    c.follow = tune.follow;
    c.cursorSettleTicks = tune.cursorSettle;
    c.cursorHideGraceTicks = tune.cursorHideGrace;
    visual.config.appearStrength = settings.appearEnabled ? settings.appearStrength / 100.0f : 0.0f;
    visual.config.inferHScroll = settings.horizontalScroll;
    visual.config.typedRainbow = settings.typedRainbow;
    visual.config.extraKeywords = ParseKeywords(settings.keywords);
    DisplayLook look;
    look.toneBrightness = settings.toneBrightness / 100.0f;
    look.linearLight = settings.linearLight;
    look.boldStyle = settings.boldStyle;
    look.tune = tune;
    if(!settings.bellShock) look.tune.bellShock = 0;
    look.flareIntensity = settings.flareEnabled ? 0.6f * seen(settings.flareStrength) : 0.0f;
    look.cursorIntensity = seen(settings.cursorBrightness);
    // 露出(目の慣れ): 100% で 2.6(最初の 1.3 では暗くなり方が物足りなかったので2倍に)
    look.exposureStrength = 2.6f * settings.exposureStrength / 100.0f;
    // 全体が暗いときに明るくする: 100% で、真っ暗に近い画面を最大 1.3 倍に
    look.brightenStrength = 0.3f * settings.brightenStrength / 100.0f;
    display->SetLook(look);
    needsDraw_ = true;
}

bool App::SetCell(const CellMetrics& next) {
    if(next == cell) return false;
    cell = next;
    recorder.Mark("cell " + std::to_string(cell.width) + "x" + std::to_string(cell.height));
    display->SetCellMetrics(cell);
    visual.SetCellMetrics(cell);
    dirty_ = true;
    needsDraw_ = true;
    return true;
}

// シェル(ConPTY)は前に送った画面との差分しか送らないので、こちらで消しただけでは、変わらない所が空のままになる。
// 大きさを一度変えて戻すと、画面全体を描き直して送ってくる(シェルにも大きさの変更が伝わる)
void App::ResetTerminal() {
    recorder.Mark("reset");
    screen.Reset();
    selection.Clear();
    SyncSelection();
    SetAppTitle(L"");
    int cols = screen.Columns(), rows = screen.Rows();
    if(pty) {
        pty->ResetModes();
        pty->Resize(cols - 1, rows);
        pty->Resize(cols, rows);
    }
    dirty_ = true;
    if(invalidate) invalidate();
}

// 変換中の文字列の並べ始め(いまのカーソルのセル)
void App::CompositionOrigin(int& col, int& row) const {
    col = screen.CursorX();
    row = screen.CursorY() + screen.ViewOffset();
}

void App::CompositionAnchor(int& col, int& row) const {
    int c0, r0;
    CompositionOrigin(c0, r0);
    std::vector<CompositionCell> cells;
    const CompositionView comp = ShownComposition();
    LayoutComposition(comp, c0, r0, screen.Columns(), cells);
    size_t at = (size_t)std::clamp(comp.caret, 0, (int)comp.text.size());
    for(size_t i = 0; i < comp.target.size(); ++i) {
        if(comp.target[i]) { at = i; break; }
    }
    col = cells[at].col;
    row = cells[at].row - LiftRows();   // 持ち上げが済んだ後の、見えている位置
}

CompositionView App::ShownComposition() const {
    CompositionView v = ime.active ? ime : committed;
    if(ime.active && committed.active) {
        const size_t n = committed.text.size();
        v.text.insert(0, committed.text);
        v.target.insert(v.target.begin(), n, 0);
        v.clauseStart.insert(v.clauseStart.begin(), n, 0);
        v.caret += (int)n;
    }
    v.gone = compositionGone_;
    return v;
}

void App::ShowComposition() {
    if(display) display->SetComposition(ShownComposition());
}

int App::LiftRows() const {
    const CompositionView comp = ShownComposition();
    if(!display || !display->SupportsLift() || !comp.active || comp.text.empty() || screen.ViewOffset() > 0) return 0;
    const int columns = screen.Columns(), rows = screen.Rows();
    int startCol, startRow;
    CompositionOrigin(startCol, startRow);
    std::vector<CompositionCell> cells;
    LayoutComposition(comp, startCol, startRow, columns, cells);
    const CompositionCell& end = cells[comp.text.size()];
    const int from = startRow * columns + startCol;
    const int shift = end.row * columns + end.col - from;
    // 押しのけた文字(同じ論理行の、カーソルより後ろ)のいちばん後ろが届く行
    int bottom = startRow;
    while(bottom + 1 < rows && screen.RowWrapped(bottom)) ++bottom;
    int reach = end.row;
    for(int at = (bottom + 1) * columns - 1; at >= from; --at) {
        if(screen.CellAt(at % columns, at / columns).id == 0) continue;
        reach = std::max(reach, (at + shift) / columns);
        break;
    }
    // 変換中の文字列の始まりが画面の上へ出るほどは持ち上げない。ただしカーソルの行は必ず見せる
    const int caret = cells[std::clamp(comp.caret, 0, (int)comp.text.size())].row;
    return std::max({0, std::min(reach - (rows - 1), startRow), caret - (rows - 1)});
}

void App::UseVirtualClock() {
    if(virtualClock_) return;
    virtualNow_ = Clock::now();   // いまから始め、AdvanceVirtualClock でだけ進める
    virtualClock_ = true;
}

void App::AdvanceVirtualClock(double seconds) {
    if(virtualClock_)
        virtualNow_ += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::max(0.0, seconds)));
}

void App::StartPlayback(Cast cast) {
    cast_ = std::move(cast);
    screen.SetWidthRule(CastWidthRule(cast_));
    playing_ = true;
    playPaused_ = false;
    playNext_ = 0;
    playPos_ = 0;
    playClock_ = Now();
    SetPlaybackSize(cast_.width, cast_.height);
    dirty_ = true;
    if(playbackChanged) playbackChanged();
}

void App::TogglePlaybackPause() {
    if(!playing_ || PlaybackEnded() || virtualClock_) return;   // 書き出し中は止めない
    playPaused_ = !playPaused_;
    if(!playPaused_) playClock_ = Now();   // 止めていた間は数えない
    if(playbackChanged) playbackChanged();
}

void App::AdvancePlayback(double seconds) {
    if(!PlaybackRunning()) return;
    playPos_ = std::min(playPos_ + std::max(0.0, seconds), playEnd_);
    while(playNext_ < cast_.events.size() && cast_.events[playNext_].time <= playPos_)
        ApplyCastEvent(cast_.events[playNext_++]);
    if(PlaybackEnded()) {
        playPos_ = std::min(cast_.Length(), playEnd_);
        if(playbackChanged) playbackChanged();
    }
}

void App::SeekPlayback(double seconds) {
    if(!playing_ || seconds <= playPos_) return;
    playPos_ = seconds;
    while(playNext_ < cast_.events.size() && cast_.events[playNext_].time <= playPos_)
        ApplyCastEvent(cast_.events[playNext_++]);
    playClock_ = Now();
    if(playbackChanged) playbackChanged();
}

void App::SetPlaybackSize(int columns, int rows) {
    columns = std::max(1, columns);
    rows = std::max(1, rows);
    if(columns != screen.Columns() || rows != screen.Rows()) {
        screen.Resize(columns, rows);
        selection.Clear();
        SyncSelection();
        dirty_ = true;
        if(invalidate) invalidate();
        if(titleChanged) titleChanged();
    }
    if(fitGrid) fitGrid(columns, rows);
}

static std::u32string DecodeUtf8(const std::string& s) {
    Utf8Decoder decoder;
    std::vector<char32_t> chars;
    decoder.Feed(s, chars);
    return std::u32string(chars.begin(), chars.end());
}

// 記録の出来事を 1 つ流す。書き方は recorder.h
void App::ApplyCastEvent(const CastEvent& e) {
    if(e.type == "o") {
        OnOutput(e.data);
        return;
    }
    if(e.type == "r") {
        int columns = 0, rows = 0;
        if(std::sscanf(e.data.c_str(), "%dx%d", &columns, &rows) == 2 && columns > 0 && rows > 0 &&
           columns <= 1000 && rows <= 1000)
            SetPlaybackSize(columns, rows);
        return;
    }
    if(e.type != "ahrt") return;   // "i"(キー入力)や "m"(しるし)は使わない
    size_t space = e.data.find(' ');
    std::string word = e.data.substr(0, space);
    std::string rest = space == std::string::npos ? std::string() : e.data.substr(space + 1);
    if(word == "enter") {
        enterAt_ = Now();
        enterPressed_ = true;
    } else if(word == "view") {   // さかのぼって見る位置(行数。0 = いまの画面)
        long lines = std::clamp(std::strtol(rest.c_str(), nullptr, 10), 0L, 10000000L);   // 壊れた値でもあふれない
        ScrollViewBy((int)lines - screen.ViewOffset());
    } else if(word == "reset") {
        ResetTerminal();
    } else if(word == "ime-start") {
        StartComposition();
    } else if(word == "ime-end") {
        EndComposition();
    } else if(word == "commit") {
        std::u32string text = DecodeUtf8(rest);
        UpdateComposition(&text, nullptr);
    } else if(word == "ime") {
        // "<caret> <target> <clause> <text>"(text には空白が入りうる)
        int caret = 0;
        char target[1024] = "", clause[1024] = "";
        int used = 0;
        if(std::sscanf(rest.c_str(), "%d %1023s %1023s %n", &caret, target, clause, &used) < 3) return;
        CompositionView view;
        view.active = true;
        view.text = DecodeUtf8(rest.substr(std::min((size_t)used, rest.size())));
        for(size_t i = 0; i < view.text.size(); ++i) {
            view.target.push_back(i < sizeof target && target[i] == '1');
            view.clauseStart.push_back(i < sizeof clause && clause[i] == '1');
        }
        view.caret = std::clamp(caret, 0, (int)view.text.size());
        UpdateComposition(nullptr, &view);
    }
    // "cell"(セルの大きさ)は使わない: 再生はいまのフォントで描く
}

// 記録に書く、変換中の文字列: "ime <caret> <target> <clause> <text>"(target / clause は文字ごとの 0 / 1)
static std::string CompositionRecord(const CompositionView& v) {
    auto bits = [&](const std::vector<uint8_t>& b) {
        std::string s;
        for(size_t i = 0; i < v.text.size(); ++i) s += (i < b.size() && b[i]) ? '1' : '0';
        return s.empty() ? std::string("-") : s;
    };
    std::string s = "ime " + std::to_string(v.caret) + " " + bits(v.target) + " " + bits(v.clauseStart) + " ";
    for(char32_t cp : v.text) s += ToUtf8(cp);
    return s;
}

void App::StartRecording(FILE* out, long long unixTime) {
    recorder.Start(out, screen.Columns(), screen.Rows(), unixTime, Recorder::Snapshot(screen));
    recorder.Mark(screen.GetWidthRule() == WidthRule::ConPty ? "widths conpty" : "widths unicode");
    recordedView_ = 0;   // 最初の画面(Snapshot)はいまの画面。さかのぼって見ていたら、次のフレームで書く
    recorder.Mark("cell " + std::to_string(cell.width) + "x" + std::to_string(cell.height));
}

void App::StartComposition() {
    if(screen.ViewOffset() > 0) {   // さかのぼって見ていたら、いまの画面へ戻る(入力の場所を見せる)
        screen.ScrollViewToBottom();
        selection.Clear();
        SyncSelection();
        dirty_ = true;
    }
    ime.Clear();
    recorder.Mark("ime-start");
}

void App::UpdateComposition(const std::u32string* committedText, const CompositionView* composing) {
    if(committedText) {
        std::string bytes;
        for(char32_t cp : *committedText) bytes += ToUtf8(cp);
        // 確定: シェルへ送る。送り返されてきた文字が、ふつうの出現として(波と花火つきで)現れる。
        // 送り返されてくるまでの一瞬に何も見えなくならないよう、確定した文字列をしばらく描き続ける
        if(!bytes.empty()) {
            recorder.Mark("commit " + bytes);
            WriteToShell(bytes);
            // 前に確定した文字列がまだ送り返されてきていなければ、その後ろにつなぐ
            committed.text = committed.active ? committed.text + *committedText : *committedText;
            committed.target.assign(committed.text.size(), 0);
            committed.clauseStart.assign(committed.text.size(), 0);
            committed.caret = (int)committed.text.size();
            committed.active = true;
            committedAt_ = Now();
            visual.AwaitLiftScroll();   // 次のフレームより前に送り返されてくることもあるので、ここで待ち始める
        }
    }
    if(composing) {
        const CompositionView& next = *composing;
        // 打った文字(文字列が伸び、カーソルの左に新しい文字が来た)から、入力と同じ火花を出す。
        // 変換(Space)で文字列が入れ替わるときは出さない
        if(next.text.size() > ime.text.size() && next.caret > 0 && next.caret <= (int)next.text.size() &&
           next.text.compare(0, ime.text.size(), ime.text) == 0) {
            int c0, r0;
            CompositionOrigin(c0, r0);
            std::vector<CompositionCell> cells;
            CompositionView shown = next;
            if(committed.active) shown.text.insert(0, committed.text);
            LayoutComposition(shown, c0, r0, screen.Columns(), cells);
            const CompositionCell& c = cells[shown.text.size() - next.text.size() + next.caret - 1];
            visual.Spark(next.text[next.caret - 1], c.cells, (float)(c.col * cell.width),
                         (float)(c.row * cell.height));
        }
        ime = next;
        if(recorder.Active()) recorder.Mark(CompositionRecord(ime));
    } else if(committedText) {
        ime.Clear();   // 確定だけで、変換中の文字列が残っていない
    }
    ShowComposition();
    visual.RestartCursorBlink();
    dirty_ = true;
    if(invalidate) invalidate();
}

void App::EndComposition() {
    recorder.Mark("ime-end");
    ime.Clear();
    ShowComposition();   // 確定した文字列は、送り返されてくるまで描き続ける
    dirty_ = true;
    if(invalidate) invalidate();
}

void App::SetImeOn(bool on) {
    if(on == display->ImeOn()) return;
    display->SetImeOn(on);
    needsDraw_ = true;
    if(invalidate) invalidate();
}

// SPDX-License-Identifier: Apache-2.0
// app.h — アプリのコアロジック: 端末・表示の状態・選択・設定を持ち、入力と出力とフレームの進め方を決める。
//
// OS に依らない。OS の層(Windows: win32/main.cpp)は、窓・キー・マウス・IME・クリップボードの
// 出来事を、ここの関数の呼び出しに読み替える。描画は Display、シェルとの入出力は Pty を通して行う。
//
//   OS の層 ──(キー・マウス・IME・シェルの出力)──▶ App ──▶ Pty(シェルへ送る)
//                                                  └─▶ Display(描く)
#pragma once
#include "animation.h"
#include "cast.h"
#include "display.h"
#include "ime.h"
#include "keys.h"
#include "minimap.h"
#include "pty.h"
#include "recorder.h"
#include "screen.h"
#include "selection.h"
#include "settings.h"
#include "title_format.h"
#include "unicode.h"
#include "vt_parser.h"
#include <chrono>
#include <functional>

class App {
public:
    using Clock = std::chrono::steady_clock;
    App();
    App(const App&) = delete;              // parser の知らせ先が this を持つので、写さない
    App& operator=(const App&) = delete;

    TerminalScreen screen;
    VtParser parser{screen};
    VisualTerminal visual;
    Selection selection;
    AppSettings settings;
    CellMetrics cell;            // セルの大きさとフォント(Display と VisualTerminal にも同じものを渡す)
    CompositionView ime;         // IME の変換中の文字列
    CompositionView committed;   // 確定してシェルへ送った文字列(送り返されてくるまで描き続ける)
    int wheelRemainder = 0;      // ホイールの、まだ1段に満たない回転(単位は OS の層が決める)
    Recorder recorder;           // 記録(シェルの出力・大きさ・IME などを時刻つきで書き出す。recorder.h)

    // OS の層がつなぐもの
    Pty* pty = nullptr;
    Display* display = nullptr;
    std::function<void()> invalidate;              // 窓の描き直しを頼む(窓のドラッグ中は、そこで描かれる)
    std::function<bool(SlowKey key)> slowKeyHeld;  // ゆっくりにするキーがいま押されているか
    std::function<bool()> anyKeyHeld;              // どれかのキーがいま押されているか
    // アプリがクリップボードに書いた(OSC 52)。OS のクリップボードに入れる。設定の clipboardWrite が有効なときだけ呼ぶ
    std::function<void(const std::wstring& text)> setClipboard;
    // アプリが付けたタイトル(OSC 0 / 2)か、桁数・行数が変わった。タイトルは AppTitle()。OS の層が、設定の形でタイトルバーに出す
    std::function<void()> titleChanged;
    // 再生で、記録の大きさ(桁数×行数)が変わった。OS の層は、窓をその大きさに合わせる
    std::function<void(int columns, int rows)> fitGrid;
    // 再生の状態(再生中・一時停止・終わり)が変わった。OS の層は、タイトルなどに出す
    std::function<void()> playbackChanged;
    // 閉じる前に確かめるべきか: シェルの中で動いているプログラムの名前(「vim、make」。重なりは除く)。
    // 何も動いていない、再生中、設定(confirmClose)で切ってあるなら空。OS の層は、空でなければ、閉じてよいかを聞く
    std::wstring ProgramsEndedByClose() const;
    // アプリが付けたタイトル(制御文字を取り除いたもの。付いていなければ空。リセットで空に戻る)
    const std::wstring& AppTitle() const { return appTitle_; }

    // display と cell を決めた後、最初に1回呼ぶ
    void Start();

    // 描くものがあるか(画面の内容が変わった、アニメーション中、描き直しが要る、露出が動いている)。
    // アプリが同期出力で1画面分の書き換えを囲んでいる間は、描かない(SyncHeld)
    // 再生中は、次の出来事の時刻まで待たずに描き続ける(時刻は Frame で進める)
    bool WantsFrame() const {
        return (!SyncHeld() && (dirty_ || animating_ || needsDraw_ || exposureDraw_ || AutoScrolling() ||
                               MinimapPushing())) ||
               PlaybackRunning();
    }
    // 同期出力(CSI ? 2026 h)で書きかけの画面を待っているか。kSyncTimeout を過ぎたら待たない
    // (l を送らずに止まったアプリで、画面が固まらないように。ほかの端末も同じように時間で打ち切る)
    bool SyncHeld() const;
    // 同期出力を待っている残りの時間(ms)。待っていなければ -1(メッセージループが、その時間で起きて描く)
    int SyncWaitMs() const;
    static constexpr std::chrono::milliseconds kSyncTimeout{150};
    // l を受けた後、ConPTY の次の描画(l より前に書かれた中身の残り)を待つ長さ。ConPTY の描画の周期は約16ms
    static constexpr std::chrono::milliseconds kSyncTail{20};
    // 1フレーム進めて描く。waited: 「次のフレームを描いてよい」の合図を、呼ぶ側がもう待ったか
    void Frame(bool waited);
    // 窓が描き直しを求めている(OS の再描画の要求)
    void NeedsDraw() { needsDraw_ = true; }

    // シェルの出力が届いた
    void OnOutput(const std::string& bytes);
    // キー入力などをシェルへ送る。さかのぼって見ていたら、いまの画面へ戻る
    void WriteToShell(const std::string& bytes);

    // 特殊キー(矢印・F キーなど)が押された。シェルへ送るか、端末の側で使ったら true
    bool KeyDown(Key key, KeyModifiers mods);
    // 文字が打たれた(control: Ctrl を押しながら。0x00〜0x1f の制御文字も届く)
    void TypeChar(char32_t ch, bool control);
    // Alt を押しながら文字が打たれた(ESC を前につけて送る。ch = 0 なら ESC だけ)
    void TypeAltChar(char32_t ch);
    // Ctrl を押しながらのキーで、OS が文字を作らなかったもの(日本語のキーボードの Ctrl+Alt+キー、Ctrl+% など)。
    // ch は Ctrl・Alt を外したときにできる文字。送ったら true
    //   * Ctrl+Alt+英字や @[\]^_?: ESC + 制御文字(C-M-a = ESC ^A。いつも)
    //   * それ以外: 設定の modifyOtherKeys が有効なら ESC [ 27 ; 修飾 ; 文字コード ~(C-M-% = ESC [ 27 ; 8 ; 37 ~)
    bool KeyWithoutChar(char32_t ch, KeyModifiers mods);
    // マウスホイール。notches は回した段数(正 = 奥へ = 上へ)。col / row はマウスのあるセル
    void Wheel(int notches, int col, int row, bool shift, bool control);
    // スクロールバッファをさかのぼって見る位置を動かす(正 = 過去へ)
    void ScrollViewBy(int lines);

    // マウスの報告(CSI ? 9 / 1000 / 1002 / 1003 h)。アプリが求めていて、Shift を押していなくて、IME で変換中でなく、
    // いまの画面を見ている(さかのぼっていない)ときだけ報告する。Shift を押しながらなら、いつでも端末の範囲選択になる
    bool MouseReporting(bool shift) const;
    // ボタンを押した・離した(button: 0 = 左, 1 = 中, 2 = 右)。col / row はセル、x / y は窓の中の px(火花の位置)。
    // 報告したら true(OS の層は、範囲選択や貼り付けをしない)
    bool MouseButton(int button, bool down, int col, int row, KeyModifiers mods, int x, int y);
    // マウスが動いた(held: 押しているボタン。-1 = なし)。セルが変わったときだけ、モードが求める動きを報告する
    // (1002: ボタンを押しての移動 = ドラッグ、1003: ボタンなしの移動も = ホバー)。報告したら true
    bool MouseMove(int col, int row, int held, KeyModifiers mods);

    // 窓の中の位置(px)を、画面のセル座標にする
    void CellAt(int x, int y, int& col, int& row) const;
    void ClearSelection();
    // ドラッグで選んでいる間に、マウスが (x, y)(窓の中の px。窓の外なら負や窓の大きさ以上)へ動いた。選択が変わったら true。
    // clientHeight(窓の中の高さ)の上端・下端か、その外にあれば、離れるほど速く、Frame でその向きへ見る位置を動かして
    // 選択を伸ばす。ボタンを離すか、マウスを取られたら StopAutoScroll を呼ぶ
    bool DragSelection(int x, int y, int clientHeight);
    void StopAutoScroll() { autoScroll_ = 0; selection.adjusting = false; }
    // (x, y)(窓の中の px)でつかめる選択の端(Selection::End。端の縦の縁から、左右に半文字ほど)
    int SelectionEndAt(int x, int y) const;
    // 端をつかんだ(SelectionEndAt が返したもの)。この後は、ふつうの選択と同じく DragSelection で動かす
    void GrabSelectionEnd(int end);
    // 自動スクロールで、まだ動ける行があるか
    bool AutoScrolling() const;
    // ミニマップが見せている範囲(描く側が、描くたびに Update する)
    MinimapWindow minimap;
    // ミニマップの上で押した・ドラッグした。y は地図の上端からの px、height は地図の高さ。指した行を画面の真ん中にする。
    // 地図は動かさない。上下にはみ出している間は、離れるほど速く、Frame でその先へ地図ごと動かす
    void DragMinimap(float y, float height);
    // 横の、全体を表すバーを押した・ドラッグした(t: 0 = いちばん古い行、1 = 最新の行)
    void DragMinimapBar(float t);
    void StopMinimapDrag() { minimapPush_ = 0; }
    bool MinimapPushing() const;
    // トリプルクリック: 行(折り返しでつながった行は全体)を選び、その文字の上から火花を散らす
    void SelectLine(int row);
    std::wstring SelectedText() const;      // コピーする文字列(選択が無ければ空。改行は LF)
    void Paste(const std::wstring& text);   // 貼り付ける(ブラケットペーストの要求に従う)

    // 窓の中の大きさ(px)から桁数・行数を決め、変わったら画面とシェルの大きさを変える
    void ResizeToClient(int width, int height);
    static constexpr int kMinColumns = 20;
    static constexpr int kMinRows = 5;
    // 設定の値を、表示側と描画側へ渡す
    void ApplySettings();
    // セルの大きさ・フォントを変える(変わったら true)。窓の大きさは OS の層が合わせる
    bool SetCell(const CellMetrics& cell);
    // 端末のリセット: 画面・スクロールバッファ・色・モードを初期状態に戻し、シェルに画面全体を送り直させる
    void ResetTerminal();

    // IME(on-the-spot): 変換中の文字列は、IME の窓ではなく端末の画面の中(カーソルの位置)に描く
    void StartComposition();
    // committedText: 確定した文字列(無ければ nullptr)。composing: 新しい変換中の文字列(変わらなければ nullptr)
    void UpdateComposition(const std::u32string* committedText, const CompositionView* composing);
    void EndComposition();
    // 変換中の文字列の中で、候補の窓を出す位置(変換中の文節の先頭。無ければカーソル)のセル
    void CompositionAnchor(int& col, int& row) const;
    // IME で文字を作るモード(ひらがななど)か
    void SetImeOn(bool on);

    // 記録を始める(out はファイル。いまの画面を最初に書く)・止める
    void StartRecording(FILE* out, long long unixTime);
    void StopRecording() { recorder.Stop(); }

    // 再生: 記録(cast.h)を、時刻どおりに画面へ流す。シェルはつながない(pty は nullptr のまま)。
    // 画面の大きさは記録のとおりにする(窓の大きさでは変えない。fitGrid で窓を合わせてもらう)。
    // Space で一時停止・再開。ゆっくりにするキーを押している間は、再生もその速さになる(Shift+PageUp などはふつうに効く)
    void StartPlayback(Cast cast);
    bool Playing() const { return playing_; }
    bool PlaybackPaused() const { return playPaused_; }
    bool PlaybackEnded() const { return playing_ && (playNext_ >= cast_.events.size() || playPos_ >= playEnd_); }
    bool PlaybackRunning() const { return playing_ && !playPaused_ && !PlaybackEnded(); }
    // 再生の位置を seconds へ飛ばす(そこまでの出来事を、すぐにまとめて流す。前へは戻れない)
    void SeekPlayback(double seconds);
    // 再生を seconds(記録を始めてからの秒)で終える
    void SetPlaybackEnd(double seconds) { playEnd_ = seconds; }
    void TogglePlaybackPause();
    double PlaybackPosition() const { return playPos_; }
    const Cast& PlaybackCast() const { return cast_; }
    // 再生を seconds 秒進め、そこまでの出来事を流す(Frame が呼ぶ。テストからも呼ぶ)
    void AdvancePlayback(double seconds);

    // 書き出し用の時計: 実際の時刻の代わりに、AdvanceVirtualClock で進めた時刻を使う(アニメーション・再生・
    // 描画の動き。描くのにかかった時間に左右されず、1 フレームずつ同じ間隔で進む)。一度使うと戻さない
    void UseVirtualClock();
    void AdvanceVirtualClock(double seconds);
    bool VirtualClock() const { return virtualClock_; }
    // いまの時刻(書き出し中は、進めた時刻)
    Clock::time_point Now() const { return virtualClock_ ? virtualNow_ : Clock::now(); }

    // 調査用: 環境変数 AHRT_ANIMLOG にファイル名を入れると、Tick ごとの出現の分類などを追記する
    static FILE* AnimLog();

private:
    void FeedUtf8(const std::string& bytes, std::vector<char32_t>* decoded = nullptr);
    std::string ArrowKey(char dir) const;
    void CompositionOrigin(int& col, int& row) const;
    // 変換中の文字列(と、押しのけた文字)が画面のいちばん下からあふれる行数(VisualTerminal::SetLift)
    int LiftRows() const;
    // 描く変換中の文字列: 確定してまだ送り返されてこない文字列に、変換中の文字列をつないだもの。
    // 長く打つと、IME は先頭の文節だけを確定して、残りの変換を続ける。残りだけを描くと、送り返されてくるまでの
    // 間、確定した分だけ手前へ戻って見える
    CompositionView ShownComposition() const;
    void ShowComposition();
    // マウスの報告を1つ送る。code: ボタンと動きと修飾を足した番号、release: SGR 形式の「離した」
    void SendMouseReport(int code, int col, int row, bool release);
    int mouseCol_ = -1, mouseRow_ = -1;   // 最後に報告した動きのセル(同じセルの中の動きは送らない)
    // 見えている中身が動いた分だけ、選択をずらす。画面の中身か見る位置を変えたら呼ぶ
    void SyncSelection();
    void StepAutoScroll(float seconds);
    void StepMinimapPush(float seconds);
    void ViewFromMinimap(int top);
    float minimapPush_ = 0;          // 地図の端からはみ出した向きと距離(autoScroll_ と同じ数え方)
    float minimapPushHeld_ = 0, minimapPushRest_ = 0;
    long long selectionTop_ = 0;     // 選択の行を最後に合わせたときの TerminalScreen::TopLine
    float autoScroll_ = 0;           // 自動スクロールの向きと、端からの距離(セルの高さ単位 + 1。負 = 過去へ。0 = しない)
    float autoScrollRest_ = 0;       // まだ 1 行に満たない分
    float autoScrollHeld_ = 0;       // 続けている秒数(長いほど速くする)
    void LogTick(float dt);
    double MillisecondsSince(Clock::time_point start) const;

    void SetAppTitle(std::wstring title);
    std::wstring appTitle_;
    Utf8Decoder utf8_;
    bool dirty_ = true;          // 画面内容が変わった(Tick が必要)
    double tickMs_ = 0;          // 直前の Visual層の Tick にかかった時間(合字の並べ直しを含む。調査用)
    BoldStyle appliedBoldStyle_ = BoldStyle::Light;   // 合字の形を決めたときの太字の表し方(変わったら決め直す)
    bool animating_ = false;     // アニメーション継続中
    bool needsDraw_ = true;      // 描き直しが要る(窓の再描画、選択の変化など)
    bool exposureDraw_ = false;  // 露出(目の慣れ)が動いている間だけ描き続ける(画面の中身は変わらない)
    Clock::time_point lastTick_{};
    Clock::time_point committedAt_{};
    int compositionGone_ = 0;   // CompositionView::gone
    Clock::time_point enterAt_{};
    bool enterPressed_ = false;  // Enter を押したことがあるか(enterAt_ が意味を持つか)
    Clock::time_point syncSince_{};   // 同期出力の始まり(h を受けた時刻)
    Clock::time_point syncEndAt_{};   // 同期出力の終わり(l を受けた時刻)
    bool syncTail_ = false;           // l を受けた後、ConPTY の次の描画を待っている
    int syncHeldFrames_ = 0;          // 調査用: 同期出力を待って描かなかった間に届いた出力の回数
    int packetsSinceTick_ = 0;   // 調査用: 前回の Tick から届いたシェルの出力の回数とバイト数
    size_t bytesSinceTick_ = 0;

    void ApplyCastEvent(const CastEvent& event);
    void SetPlaybackSize(int columns, int rows);
    bool virtualClock_ = false;
    Clock::time_point virtualNow_{};
    int recordedView_ = 0;           // 記録に最後に書いた、さかのぼって見る位置
    Cast cast_;                      // 再生している記録
    bool playing_ = false;
    bool playPaused_ = false;
    size_t playNext_ = 0;            // 次に流す出来事
    double playEnd_ = 1e300;         // ここで再生を終える(SetPlaybackEnd)
    double playPos_ = 0;             // 再生の位置(記録を始めてからの秒)
    Clock::time_point playClock_{};  // 再生の位置を最後に進めた時刻
};

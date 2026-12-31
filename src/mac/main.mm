// SPDX-License-Identifier: Apache-2.0
// main.mm — macOS の層の入り口: 窓・フレームの進め方・キーとマウス・IME・クリップボード・メニュー。
// アプリの中身(入力をどうシェルへ送るか、フレームの進め方など)はコアロジックの App(../app.h)が決める。
// ここは AppKit の出来事を App の呼び出しに読み替え、描画(MetalRenderer)とシェル(UnixPty)をつなぐ
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#import <QuartzCore/QuartzCore.h>
#include "../app.h"
#include "../unicode.h"
#include "capture.h"
#include "renderer.h"
#include "unix_pty.h"
#include "lang.h"
#include "settings_dialog.h"
#include <sys/stat.h>

@class TerminalView;

// 起動の引数(アプリで 1 つ。記録・再生・窓の絵の保存の時刻は、最初の窓だけに効く)
struct Launch {
    std::wstring shellOverride;   // 起動時の引数で指定したシェル(空なら設定のシェル)。新しい窓にも引き継ぐ
    std::string recordPath;       // 起動したときから記録するファイル(--record)
    std::string captureDir;       // 窓の絵の保存先(--capture-dir。空ならピクチャ/AHRT)
    std::vector<double> captureAt;   // 再生のこの位置(秒)で窓の絵を保存し、最後のを保存したら終える(--capture-at)
    std::string playPath;         // 再生する記録(--play)
    Cast playCast;
    std::string exportDir;        // 書き出し(--export。--play と使う)
    int exportFps = 60;
    int exportFrame = 0, exportTotal = 0, exportPreroll = 0;
    double playStart = 0, playLength = -1;
} L;

// 保存する設定(設定画面・設定ファイル)。窓ごとの App::settings はこの写しで、
// 文字の大きさと画面の明るさだけは、窓ごとに変えられる(保存しない。窓の大きさと同じ)
static AppSettings gSettings;

// 窓 1 枚(タブ 1 つ)ぶんの端末
struct Term {
    App app;
    UnixPty pty;
    MetalRenderer renderer;
    NSWindow* window = nil;
    __weak TerminalView* view = nil;
    double scale = 1;             // 窓のある画面の拡大率(Retina は 2)
    bool selecting = false;
    bool minimapDragging = false;
    int reportedButtons = 0;
    bool closeConfirmed = false;  // 閉じてよいと分かっている(確かめた、シェルが終わった)。もう一度は聞かない
    int fontSize = 0;             // この窓だけの文字の大きさ(0: 設定のとおり)
    int toneBrightness = -1;      // この窓だけの画面の明るさ(-1: 設定のとおり)
    std::vector<double> captureAt;   // --capture-at(最初の窓だけ)
    size_t captureNext = 0;
};
static std::vector<std::unique_ptr<Term>> gTerms;   // 開いている窓。閉じたら取り除く

static NSString* ToNS(const std::wstring& s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding];
}
static std::wstring FromNS(NSString* s) {
    std::wstring out;
    if(!s) return out;
    NSData* data = [s dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
    out.assign((const wchar_t*)data.bytes, data.length / sizeof(wchar_t));
    return out;
}
static std::string ToUtf8String(const std::wstring& s) {
    std::string out;
    for(wchar_t c : s) out += ToUtf8((char32_t)c);
    return out;
}
// NSString(UTF-16)を、UTF-16 の単位を 1 つずつ wchar_t に入れた文字列にする(ime.h の Utf16ToCodepoints に渡す)
static std::wstring Utf16Units(NSString* s) {
    std::wstring out(s.length, 0);
    for(NSUInteger i = 0; i < s.length; ++i) out[i] = [s characterAtIndex:i];
    return out;
}

// 設定のフォントから、セルの大きさを測る(設定の文字の大きさと行間は 100% のときの px。画面の拡大率を掛ける)
static CellMetrics CellFromSettings(const AppSettings& s, double scale) {
    return MetalRenderer::MeasureCell(s.fontName, s.wideFontName, (int)std::lround(s.fontSize * scale),
                                      (int)std::lround(s.lineGap * scale));
}

static void UpdateTitle(Term& t);
static void RefreshHdr(Term& t);
static void BuildMenu();
static void Capture(Term& t);
static void StartRecording(Term& t, std::string path);
static void ApplySettings(Term& t);

// ---------------------------------------------------------------------------
// 端末の窓の中身
// ---------------------------------------------------------------------------
@interface TerminalView : NSView <NSTextInputClient>
- (instancetype)initWithFrame:(NSRect)frame term:(Term*)term;
- (void)wake;
- (void)shutdown;
- (void)showTip:(NSString*)text;
- (void)applyFont;
- (void)fitGridColumns:(int)columns rows:(int)rows;
@end

@implementation TerminalView {
    Term* _t;             // この窓の端末(gTerms が持つ。窓を閉じたら shutdown の後で消える)
    CADisplayLink* _link;
    NSMutableAttributedString* _marked;
    NSTrackingArea* _tracking;
    NSMutableSet<NSNumber*>* _keysDown;
    CGFloat _wheel;       // まだ 1 段に満たないホイールの回転(行)
    unsigned short _lastKeyCode;   // 直前に押したキー(insertText で、¥ キーから来た ¥ かを見分ける)
    NSTimer* _syncTimer;
    NSTextField* _tip;
    NSTimer* _tipTimer;
}

- (instancetype)initWithFrame:(NSRect)frame term:(Term*)term {
    if((self = [super initWithFrame:frame])) {
        _t = term;
        self.wantsLayer = YES;
        self.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
        _marked = [NSMutableAttributedString new];
        _keysDown = [NSMutableSet new];
    }
    return self;
}

- (CALayer*)makeBackingLayer {
    CAMetalLayer* layer = [CAMetalLayer layer];
    layer.device = MTLCreateSystemDefaultDevice();
    layer.opaque = YES;
    return layer;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    if(!self.window || _link) return;
    _link = [self displayLinkWithTarget:self selector:@selector(tick:)];
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(inputSourceChanged:)
                                               name:NSTextInputContextKeyboardSelectionDidChangeNotification
                                             object:nil];
}

// 描くものがあるかもしれない: 画面の更新の合図を待ち始める
- (void)wake {
    _link.paused = NO;
}

// 窓を閉じる: 合図とタイマーを止める(このあと _t は消える)
- (void)shutdown {
    [_link invalidate];
    _link = nil;
    [_syncTimer invalidate];
    [_tipTimer invalidate];
    [NSNotificationCenter.defaultCenter removeObserver:self];
    _t = nullptr;
}

// 画面の更新ごと: 描くものがあれば 1 フレーム描く。無ければ合図を止めて、CPU を使わずに待つ
- (void)tick:(CADisplayLink*)link {
    if(!_t || !_t->app.display) return;
    RefreshHdr(*_t);   // 画面の明るさを変えると、出せる光の上限も変わる
    // --capture-at: 再生がその位置を過ぎたら、次に描くフレームを保存する
    if(_t->captureNext < _t->captureAt.size() && _t->app.Playing() &&
       (_t->app.PlaybackPosition() >= _t->captureAt[_t->captureNext] || _t->app.PlaybackEnded())) {
        ++_t->captureNext;
        Capture(*_t);
    }
    if(_t->app.WantsFrame()) {
        _t->app.Frame(true);
        return;
    }
    _link.paused = YES;
    // 同期出力を待っている: l が来ないまま待ち時間が切れたら起きて描く
    int wait = _t->app.SyncWaitMs();
    if(wait >= 0) {
        [_syncTimer invalidate];
        _syncTimer = [NSTimer scheduledTimerWithTimeInterval:wait / 1000.0 repeats:NO block:^(NSTimer*) {
            [self wake];
        }];
    }
}

- (double)scale { return self.window ? self.window.backingScaleFactor : _t->scale; }

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self resized];
}

- (void)resized {
    if(!_t || !_t->app.display) return;
    double s = [self scale];
    int w = (int)std::lround(self.bounds.size.width * s), h = (int)std::lround(self.bounds.size.height * s);
    ((CAMetalLayer*)self.layer).contentsScale = s;
    _t->renderer.Resize(w, h);
    _t->app.ResizeToClient(w, h);
    _t->app.NeedsDraw();
    [self wake];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if(!_t || !_t->app.display || !self.window) return;
    if(std::fabs(self.window.backingScaleFactor - _t->scale) > 1e-3) {
        _t->scale = self.window.backingScaleFactor;
        [self applyFont];
    }
    [self resized];
}

// 設定のフォント(または画面の拡大率)が変わっていたら描画・表示に渡し、桁数・行数はそのままで窓の大きさを変える
- (void)applyFont {
    int cols = _t->app.screen.Columns(), rows = _t->app.screen.Rows();
    if(!_t->app.SetCell(CellFromSettings(_t->app.settings, _t->scale))) return;
    _t->pty.SetCellPixels(_t->app.cell.width, _t->app.cell.height);
    [self fitGridColumns:cols rows:rows];
    [self resized];
}

// 窓の中を、桁数×行数ぶんの大きさにする(全画面のときはそのまま)
- (void)fitGridColumns:(int)columns rows:(int)rows {
    NSWindow* w = self.window;
    if(!w) return;
    const double s = _t->scale;
    const CellMetrics& cell = _t->app.cell;
    w.contentResizeIncrements = NSMakeSize(cell.width / s, cell.height / s);
    w.contentMinSize = NSMakeSize(App::kMinColumns * cell.width / s, App::kMinRows * cell.height / s);
    if(w.styleMask & NSWindowStyleMaskFullScreen) return;
    NSSize size = NSMakeSize(columns * cell.width / s, rows * cell.height / s);
    NSRect frame = [w frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
    NSRect old = w.frame;
    frame.origin = NSMakePoint(old.origin.x, NSMaxY(old) - frame.size.height);   // 左上をそのままに
    [w setFrame:frame display:YES];
}

// ---- マウス ------------------------------------------------------------------
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if(_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:self.bounds
                                             options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow |
                                                     NSTrackingInVisibleRect | NSTrackingCursorUpdate |
                                                     NSTrackingMouseEnteredAndExited
                                               owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

// 選択の端の上では左右の矢印、ほかは I ビーム
- (void)cursorUpdate:(NSEvent*)event {
    [(_t && _t->app.selection.hotEnd ? NSCursor.resizeLeftRightCursor : NSCursor.IBeamCursor) set];
}

// マウスの下に、つかめる選択の端があるか(Selection::End)。変わったら、端を光らせる・消すために描き直す。
// アプリがマウスを使っている間は、Shift を押しているときだけつかめる。ミニマップの上ではつかめない
// (win32/main.cpp の UpdateHotEnd と同じ)
- (int)updateHotEnd:(NSPoint)p shift:(bool)shift {
    Selection& selection = _t->app.selection;
    if(selection.dragging) return selection.hotEnd;
    int line;
    const bool blocked = _t->minimapDragging || _t->reportedButtons != 0 || _t->app.MouseReporting(shift) ||
                         _t->renderer.MinimapLineAt((int)p.x, (int)p.y, false, line);
    const int end = blocked ? (int)Selection::kNoEnd : _t->app.SelectionEndAt((int)p.x, (int)p.y);
    if(end != selection.hotEnd) {
        selection.hotEnd = end;
        [(end ? NSCursor.resizeLeftRightCursor : NSCursor.IBeamCursor) set];
        _t->app.NeedsDraw();
        [self wake];
    }
    return end;
}

- (void)mouseExited:(NSEvent*)event {
    if(_t && !_t->app.selection.dragging && _t->app.selection.hotEnd) {
        _t->app.selection.hotEnd = Selection::kNoEnd;
        _t->app.NeedsDraw();
        [self wake];
    }
}

// 窓の中の高さ(px)
- (int)heightPx { return (int)std::lround(self.bounds.size.height * [self scale]); }

- (NSPoint)pixelOf:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    double s = [self scale];
    return NSMakePoint(p.x * s, p.y * s);
}

// 押している Option キーを Meta として使うか(設定の optionMeta。左右は、機種による修飾キーの印で見分ける)
static bool OptionIsMeta(NSEventModifierFlags f, const AppSettings& settings) {
    if(!(f & NSEventModifierFlagOption)) return false;
    const bool left = (f & 0x20) != 0, right = (f & 0x40) != 0;   // NX_DEVICELALTKEYMASK / NX_DEVICERALTKEYMASK
    switch(settings.optionMeta) {
    case OptionMeta::Both: return true;
    case OptionMeta::Left: return left;
    case OptionMeta::Right: return right;
    default: return false;
    }
}

// Meta として使わない Option は、修飾に数えない(記号の入力に使う)
static KeyModifiers ModifiersOf(NSEventModifierFlags f, const AppSettings& settings) {
    KeyModifiers mods;
    mods.shift = (f & NSEventModifierFlagShift) != 0;
    mods.control = (f & NSEventModifierFlagControl) != 0;
    mods.alt = OptionIsMeta(f, settings);
    return mods;
}

// 日本語キーボードの ¥ キーで打った ¥ を、設定によりバックスラッシュにする
static char32_t YenKey(char32_t ch, unsigned short keyCode, const AppSettings& settings) {
    return ch == 0xA5 && keyCode == kVK_JIS_Yen && settings.yenAsBackslash ? U'\\' : ch;
}

- (BOOL)minimapAt:(NSPoint)p dragging:(bool)dragging {
    int line;
    if(!_t->renderer.MinimapLineAt((int)p.x, (int)p.y, dragging, line)) return NO;
    TerminalScreen& screen = _t->app.screen;
    int top = line - screen.Rows() / 2;
    int offset = std::clamp(screen.HistorySize() - top, 1, screen.HistorySize());
    _t->app.ScrollViewBy(offset - screen.ViewOffset());
    [self wake];
    return YES;
}

// ボタンの押し下げ・離しを、アプリが求めていれば報告する(win32/main.cpp の ReportMouseButton と同じ)
- (BOOL)report:(int)button down:(bool)down event:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    int col, row;
    _t->app.CellAt((int)p.x, (int)p.y, col, row);
    KeyModifiers mods = ModifiersOf(event.modifierFlags, _t->app.settings);
    int bit = 1 << button;
    if(!down) {
        if(!(_t->reportedButtons & bit)) return NO;
        _t->reportedButtons &= ~bit;
        mods.shift = false;
        _t->app.MouseButton(button, false, col, row, mods, (int)p.x, (int)p.y);
        [self wake];
        return YES;
    }
    if(!_t->app.MouseButton(button, true, col, row, mods, (int)p.x, (int)p.y)) return NO;
    _t->reportedButtons |= bit;
    [self wake];
    return YES;
}

- (void)mouseDown:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    if([self minimapAt:p dragging:false]) {
        _t->minimapDragging = true;
        _t->renderer.SetMinimapDragging(true);
        return;
    }
    if([self report:0 down:true event:event]) return;
    int col, row;
    _t->app.CellAt((int)p.x, (int)p.y, col, row);
    const bool shift = (event.modifierFlags & NSEventModifierFlagShift) != 0;
    const int grabbed = event.clickCount == 1 ? [self updateHotEnd:p shift:shift] : (int)Selection::kNoEnd;
    if(event.clickCount == 2) {
        SelectWordAt(_t->app.screen, col, row, _t->app.selection);
    } else if(event.clickCount >= 3) {
        _t->app.SelectLine(row);
    } else if(grabbed) {   // 選択の端をつかんだ
        _t->app.GrabSelectionEnd(grabbed);
    } else if(_t->app.selection.active && shift) {   // 近いほうの端を、ここへ動かす
        _t->app.selection.ExtendNearest(col, row, _t->app.screen.Columns());
    } else {
        _t->app.selection.Begin(col, row);
    }
    _t->selecting = true;
    _t->app.NeedsDraw();
    [self wake];
}

- (void)mouseDragged:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    if(_t->minimapDragging) {
        [self minimapAt:p dragging:true];
        return;
    }
    int col, row;
    _t->app.CellAt((int)p.x, (int)p.y, col, row);
    if(!_t->app.selection.dragging) {
        int held = (_t->reportedButtons & 1) ? 0 : (_t->reportedButtons & 2) ? 1 : (_t->reportedButtons & 4) ? 2 : -1;
        KeyModifiers mods = ModifiersOf(event.modifierFlags, _t->app.settings);
        if(held >= 0) mods.shift = false;
        if(_t->app.MouseMove(col, row, held, mods)) { [self wake]; return; }
    }
    // 端まで行ったら、自動でスクロールして選択を伸ばす(App::Frame)。窓の外へ出ても、ドラッグは届き続ける
    if(_t->app.selection.dragging && _t->app.DragSelection((int)p.x, (int)p.y, [self heightPx])) {
        _t->app.NeedsDraw();
        [self wake];
    }
}

- (void)mouseMoved:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    int col, row;
    _t->app.CellAt((int)p.x, (int)p.y, col, row);
    [self updateHotEnd:p shift:(event.modifierFlags & NSEventModifierFlagShift) != 0];
    if(_t->app.MouseMove(col, row, -1, ModifiersOf(event.modifierFlags, _t->app.settings))) [self wake];
}

- (void)mouseUp:(NSEvent*)event {
    if([self report:0 down:false event:event]) return;
    if(_t->minimapDragging) {
        _t->minimapDragging = false;
        _t->renderer.SetMinimapDragging(false);
        _t->app.NeedsDraw();
        [self wake];
        return;
    }
    _t->app.StopAutoScroll();
    _t->app.selection.dragging = false;
    if(_t->selecting && _t->app.selection.active) [self copy:nil];   // 選んだ範囲をコピーする(選択は残す)
    _t->selecting = false;
    [self updateHotEnd:[self pixelOf:event] shift:(event.modifierFlags & NSEventModifierFlagShift) != 0];
    _t->app.NeedsDraw();   // 選択のために出していたミニマップを消し始める
    [self wake];
}

- (void)rightMouseDown:(NSEvent*)event {
    if([self report:2 down:true event:event]) return;
    [NSMenu popUpContextMenu:[self contextMenu] withEvent:event forView:self];
}
- (void)rightMouseDragged:(NSEvent*)event { [self mouseDragged:event]; }
- (void)rightMouseUp:(NSEvent*)event { [self report:2 down:false event:event]; }
- (void)otherMouseDown:(NSEvent*)event {
    if(event.buttonNumber != 2) return;
    if([self report:1 down:true event:event]) return;
    [self paste:nil];
}
- (void)otherMouseDragged:(NSEvent*)event { [self mouseDragged:event]; }
- (void)otherMouseUp:(NSEvent*)event {
    if(event.buttonNumber == 2) [self report:1 down:false event:event];
}

- (NSMenu*)contextMenu {
    NSMenu* menu = [NSMenu new];
    [menu addItemWithTitle:Tr(@"コピー", @"Copy") action:@selector(copy:) keyEquivalent:@""];
    [menu addItemWithTitle:Tr(@"貼り付け", @"Paste") action:@selector(paste:) keyEquivalent:@""];
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:Tr(@"端末のリセット", @"Reset Terminal") action:@selector(resetTerminal:) keyEquivalent:@""];
    [menu addItem:NSMenuItem.separatorItem];
    // 宛先は決めず、窓の delegate(AppDelegate)まで順にたどって届く
    [menu addItemWithTitle:Tr(@"設定…", @"Settings…") action:@selector(showSettings:) keyEquivalent:@""];
    return menu;
}

- (void)scrollWheel:(NSEvent*)event {
    CGFloat dy = event.scrollingDeltaY;
    // トラックパッドなどの細かい回転は px で来る。1 行ぶん(セルの高さ)溜まるごとに 1 段とする
    if(event.hasPreciseScrollingDeltas) dy /= std::max(1.0, _t->app.cell.height / _t->scale);
    if(event.momentumPhase != NSEventPhaseNone && event.hasPreciseScrollingDeltas) dy *= 0.5;
    _wheel += dy;
    int notches = (int)_wheel;
    if(notches == 0) return;
    _wheel -= notches;
    NSEventModifierFlags f = event.modifierFlags;
    // Cmd+Shift+ホイール: 画面の明るさ。Cmd+ホイール: 文字の大きさ(どちらもこの窓だけ。保存しない)
    if(f & NSEventModifierFlagCommand) {
        if(f & NSEventModifierFlagShift) [self adjustBrightnessBy:notches];
        else [self adjustFontBy:notches > 0 ? 1 : -1];
        return;
    }
    NSPoint p = [self pixelOf:event];
    int col, row;
    _t->app.CellAt((int)p.x, (int)p.y, col, row);
    _t->app.Wheel(notches, col, row, (f & NSEventModifierFlagShift) != 0, (f & NSEventModifierFlagControl) != 0);
    [self wake];
}

// ---- キー ----------------------------------------------------------------------
static Key KeyFromKeyCode(unsigned short code) {
    switch(code) {
    case kVK_UpArrow: return Key::Up;
    case kVK_DownArrow: return Key::Down;
    case kVK_RightArrow: return Key::Right;
    case kVK_LeftArrow: return Key::Left;
    case kVK_Home: return Key::Home;
    case kVK_End: return Key::End;
    case kVK_Help: return Key::Insert;
    case kVK_ForwardDelete: return Key::Delete;
    case kVK_PageUp: return Key::PageUp;
    case kVK_PageDown: return Key::PageDown;
    case kVK_F1: return Key::F1;
    case kVK_F2: return Key::F2;
    case kVK_F3: return Key::F3;
    case kVK_F4: return Key::F4;
    case kVK_F5: return Key::F5;
    case kVK_F6: return Key::F6;
    case kVK_F7: return Key::F7;
    case kVK_F8: return Key::F8;
    case kVK_F9: return Key::F9;
    case kVK_F10: return Key::F10;
    case kVK_F11: return Key::F11;
    case kVK_F12: return Key::F12;
    case kVK_Tab: return Key::Tab;
    case kVK_Delete: return Key::Backspace;
    case kVK_Return: case kVK_ANSI_KeypadEnter: return Key::Enter;
    case kVK_Escape: return Key::Escape;
    default: return Key::None;
    }
}

static char32_t FirstCodepoint(NSString* s) {
    if(s.length == 0) return 0;
    unichar a = [s characterAtIndex:0];
    if(a >= 0xD800 && a <= 0xDBFF && s.length > 1) {
        unichar b = [s characterAtIndex:1];
        if(b >= 0xDC00 && b <= 0xDFFF) return 0x10000 + (((char32_t)a - 0xD800) << 10) + (b - 0xDC00);
    }
    return a;
}

// Cmd だけを押しながら: スクロールバッファを見る(iTerm2 と同じ割り当て)。シェルへは送らない。
// ↑↓ で 1 行、PageUp / PageDown(ノートの Mac では Fn+↑↓)で 1 画面、Home / End(Fn+←→)でいちばん上・下。
// Cmd+Shift+↑↓ は、プロンプトへ飛ぶ機能(OSC 133)のために空けておく
- (BOOL)scrollKey:(NSEvent*)event {
    const NSEventModifierFlags f = event.modifierFlags;
    if(!(f & NSEventModifierFlagCommand) ||
       (f & (NSEventModifierFlagShift | NSEventModifierFlagControl | NSEventModifierFlagOption)))
        return NO;
    const int page = std::max(1, _t->app.screen.Rows() - 1);
    int lines;
    switch(event.keyCode) {
    case kVK_UpArrow: lines = 1; break;
    case kVK_DownArrow: lines = -1; break;
    case kVK_PageUp: lines = page; break;
    case kVK_PageDown: lines = -page; break;
    case kVK_Home: lines = INT_MAX / 2; break;                       // ScrollView が履歴の長さに切り詰める
    case kVK_End: lines = -_t->app.screen.ViewOffset(); break;
    default: return NO;
    }
    _t->app.ScrollViewBy(lines);   // 代替画面(vim など)では動かない
    [self wake];
    return YES;
}

// Cmd+1〜8: その番目のタブへ。Cmd+9: いちばん右のタブへ(Safari・iTerm2 と同じ)。
// Cmd+Shift+] / [: 次・前のタブへ(Terminal.app と同じ。端まで行ったら反対の端へ)。どれもシェルへは送らない
- (BOOL)tabKey:(NSEvent*)event {
    const NSEventModifierFlags f = event.modifierFlags;
    if(!(f & NSEventModifierFlagCommand) || (f & (NSEventModifierFlagControl | NSEventModifierFlagOption))) return NO;
    NSString* key = event.charactersIgnoringModifiers;
    if(key.length != 1) return NO;
    unichar c = [key characterAtIndex:0];
    if(f & NSEventModifierFlagShift) {   // Shift をかけた文字は配列で違うので、かける前とかけた後の両方を見る
        const bool next = c == ']' || c == '}', previous = c == '[' || c == '{';
        if(!next && !previous) return NO;
        if(self.window.tabbedWindows.count > 1) {
            if(next) [self.window selectNextTab:nil];
            else [self.window selectPreviousTab:nil];
        }
        return YES;
    }
    if(c < '1' || c > '9') return NO;
    NSArray<NSWindow*>* tabs = self.window.tabbedWindows;
    if(tabs.count > 0) {
        NSUInteger n = c == '9' ? tabs.count - 1 : (NSUInteger)(c - '1');
        if(n < tabs.count) [tabs[n] makeKeyAndOrderFront:nil];
    }
    return YES;
}

- (void)keyDown:(NSEvent*)event {
    [_keysDown addObject:@(event.keyCode)];
    _lastKeyCode = event.keyCode;
    NSEventModifierFlags f = event.modifierFlags;
    // 変換中は、キーをすべて IME へ(Enter や矢印は IME が使う。シェルへ送らない)
    // Ctrl+Shift+F12: 窓の絵を保存する(Windows と同じキー。メニューの Cmd+Shift+S でも)
    if(event.keyCode == kVK_F12 && (f & NSEventModifierFlagControl) && (f & NSEventModifierFlagShift)) {
        Capture(*_t);
        return;
    }
    if([self tabKey:event]) return;
    if(_marked.length > 0) {
        [self.inputContext handleEvent:event];
        [self wake];
        return;
    }
    if([self scrollKey:event]) return;
    KeyModifiers mods = ModifiersOf(f, _t->app.settings);
    Key key = KeyFromKeyCode(event.keyCode);
    if(key != Key::None && _t->app.KeyDown(key, mods)) {
        [NSCursor setHiddenUntilMouseMoves:YES];
        [self wake];
        return;
    }
    NSString* plain = event.charactersIgnoringModifiers;   // Shift だけをかけた文字
    char32_t ch = YenKey(FirstCodepoint(plain), event.keyCode, _t->app.settings);
    if(mods.control && ch) {
        // Ctrl+英字・@[\]^_ など: 制御文字。Ctrl+Option は ESC + 制御文字。それ以外(Ctrl+% など)は KeyWithoutChar
        char32_t control = 0x80;
        if(ch >= U'a' && ch <= U'z') control = ch - 0x60;
        else if(ch >= U'@' && ch <= U'_') control = ch - 0x40;
        else if(ch == U' ' || ch == U'2') control = 0;
        else if(ch == U'6') control = 0x1e;
        else if(ch == U'-' || ch == U'/') control = 0x1f;
        if(control <= 0x1f && !mods.alt) _t->app.TypeChar(control == 0 ? U' ' : control, true);
        else _t->app.KeyWithoutChar(ch, mods);
        [NSCursor setHiddenUntilMouseMoves:YES];
        [self wake];
        return;
    }
    if(mods.alt && ch) {   // Option を Meta として: ESC を前につけて送る
        _t->app.TypeAltChar(ch);
        [NSCursor setHiddenUntilMouseMoves:YES];
        [self wake];
        return;
    }
    // ふつうの文字と IME: insertText / setMarkedText で届く
    [self.inputContext handleEvent:event];
    [NSCursor setHiddenUntilMouseMoves:YES];
    [self wake];
}

- (void)keyUp:(NSEvent*)event {
    [_keysDown removeObject:@(event.keyCode)];
}

- (void)flagsChanged:(NSEvent*)event {
    [self wake];   // ゆっくりにするキー(Ctrl)の押し下げ・離しで、アニメーションの速さが変わる
}

- (BOOL)resignFirstResponder {
    [_keysDown removeAllObjects];
    return [super resignFirstResponder];
}

- (bool)anyKeyHeld { return _keysDown.count > 0; }

// ---- IME(NSTextInputClient) ------------------------------------------------------
- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
    NSString* text = [string isKindOfClass:NSAttributedString.class] ? [string string] : string;
    std::u32string cps = Utf16ToCodepoints(Utf16Units(text));
    if(_marked.length > 0 || _t->app.ime.active) {   // 確定
        [_marked setAttributedString:[NSAttributedString new]];
        _t->app.UpdateComposition(&cps, nullptr);
        _t->app.EndComposition();
    } else {
        for(char32_t c : cps) _t->app.TypeChar(YenKey(c, _lastKeyCode, _t->app.settings), false);
    }
    [self wake];
}

- (void)doCommandBySelector:(SEL)selector {
    // IME が使わなかったキー。特殊キーは keyDown で送っているので、ここでは何もしない
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selectedRange replacementRange:(NSRange)replacementRange {
    NSAttributedString* attributed = [string isKindOfClass:NSAttributedString.class]
        ? string : [[NSAttributedString alloc] initWithString:string];
    const bool was = _marked.length > 0;
    [_marked setAttributedString:attributed];
    if(attributed.length == 0) {
        if(was) _t->app.EndComposition();
        [self wake];
        return;
    }
    if(!was) _t->app.StartComposition();
    std::vector<int> index;
    CompositionView next;
    next.text = Utf16ToCodepoints(Utf16Units(attributed.string), &index);
    next.active = !next.text.empty();
    next.target.assign(next.text.size(), 0);
    next.clauseStart.assign(next.text.size(), 0);
    const NSUInteger n = attributed.length;
    // 文節: NSMarkedClauseSegment の区切り。無ければ全体で 1 つ
    __block std::vector<NSUInteger> starts;
    [attributed enumerateAttribute:NSMarkedClauseSegmentAttributeName inRange:NSMakeRange(0, n) options:0
                        usingBlock:^(id, NSRange range, BOOL*) { starts.push_back(range.location); }];
    for(NSUInteger at : starts)
        if(at < n) next.clauseStart[index[at]] = 1;
    if(!next.clauseStart.empty()) next.clauseStart[0] = 1;
    // 変換中の文節: 選ばれている範囲(長さがあるとき)。長さが無ければ、読みを打っている間のカーソル
    if(selectedRange.location != NSNotFound && selectedRange.length > 0) {
        NSUInteger end = std::min(n, selectedRange.location + selectedRange.length);
        for(NSUInteger k = selectedRange.location; k < end; ++k) next.target[index[k]] = 1;
        next.caret = index[end];
    } else {
        NSUInteger at = selectedRange.location == NSNotFound ? n : std::min(n, selectedRange.location);
        next.caret = index[at];
    }
    _t->app.UpdateComposition(nullptr, &next);
    [self wake];
}

- (void)unmarkText {
    if(_marked.length == 0) return;
    NSString* text = _marked.string;
    [self insertText:text replacementRange:NSMakeRange(NSNotFound, 0)];
}

- (NSRange)selectedRange { return NSMakeRange(_marked.length, 0); }
- (NSRange)markedRange { return _marked.length > 0 ? NSMakeRange(0, _marked.length) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return _marked.length > 0; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual {
    return nil;
}
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText {
    return @[NSMarkedClauseSegmentAttributeName, NSUnderlineStyleAttributeName];
}
- (NSUInteger)characterIndexForPoint:(NSPoint)point { return NSNotFound; }

// 候補の窓を出す位置: 変換中の文節の先頭のセル(下に出るよう、そのセルの矩形を返す)
- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual {
    int col, row;
    _t->app.CompositionAnchor(col, row);
    const double s = [self scale];
    const CellMetrics& cell = _t->app.cell;
    NSRect r = NSMakeRect(col * cell.width / s, row * cell.height / s, cell.width * 2 / s, cell.height / s);
    r = [self convertRect:r toView:nil];
    return [self.window convertRectToScreen:r];
}

// IME で文字を作るモード(ひらがななど)か。カーソルの色を変える
- (void)inputSourceChanged:(NSNotification*)note {
    NSString* source = self.inputContext.selectedKeyboardInputSource;
    bool on = source && [source containsString:@"inputmethod"] && ![source hasSuffix:@"Roman"] &&
              ![source hasSuffix:@".ABC"];
    _t->app.SetImeOn(on);
    [self wake];
}

- (BOOL)becomeFirstResponder {
    [self inputSourceChanged:nil];
    return [super becomeFirstResponder];
}

// ---- 編集のメニュー ------------------------------------------------------------
- (void)copy:(id)sender {
    std::wstring text = _t->app.SelectedText();
    if(text.empty()) return;
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:ToNS(text) forType:NSPasteboardTypeString];
}

- (void)paste:(id)sender {
    NSString* text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
    if(!text) return;
    _t->app.Paste(FromNS(text));
    [self wake];
}

- (void)resetTerminal:(id)sender {
    if(!ConfirmResetTerminal()) return;
    _t->app.ResetTerminal();
    [self wake];
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if(!_t) return NO;
    if(item.action == @selector(copy:)) return _t->app.selection.active;
    if(item.action == @selector(toggleRecording:))
        item.title = _t->app.recorder.Active() ? Tr(@"記録を止める", @"Stop Recording")
                                               : Tr(@"記録を始める", @"Start Recording");
    return YES;
}

// ---- この窓だけのもの(メニューは、前にある窓に届く) ---------------------------------
- (void)captureWindow:(id)sender { Capture(*_t); }

- (void)toggleRecording:(id)sender {
    if(_t->app.recorder.Active()) {
        _t->app.StopRecording();
        UpdateTitle(*_t);
    } else {
        StartRecording(*_t, "");
    }
}

// 文字の大きさ・画面の明るさを、この窓だけ変える(窓の大きさと同じく、保存しない。設定画面にも出さない)
- (void)biggerFont:(id)sender { [self adjustFontBy:+1]; }
- (void)smallerFont:(id)sender { [self adjustFontBy:-1]; }
- (void)adjustFontBy:(int)delta {
    AppSettings s = _t->app.settings;
    s.fontSize += delta;
    s.Clamp();
    _t->fontSize = s.fontSize;
    ApplySettings(*_t);
    [self showTip:[NSString stringWithFormat:Tr(@"文字の大きさ %dpx", @"Font size %dpx"), s.fontSize]];
}
- (void)adjustBrightnessBy:(int)notches {
    AppSettings s = _t->app.settings;
    s.toneBrightness += notches * AppSettings::kToneStep;
    s.Clamp();
    _t->toneBrightness = s.toneBrightness;
    ApplySettings(*_t);
    [self showTip:[NSString stringWithFormat:Tr(@"画面の明るさ %d%%", @"Brightness %d%%"), s.toneBrightness]];
}

// ---- 札(値を変えたときに、窓の中央に少しだけ出す) -----------------------------------
- (void)showTip:(NSString*)text {
    if(!_tip) {
        _tip = [NSTextField labelWithString:@""];
        _tip.wantsLayer = YES;
        _tip.layer.backgroundColor = [NSColor colorWithWhite:0.1 alpha:0.85].CGColor;
        _tip.layer.cornerRadius = 6;
        _tip.textColor = NSColor.whiteColor;
        _tip.font = [NSFont systemFontOfSize:13];
        _tip.alignment = NSTextAlignmentCenter;
        [self addSubview:_tip];
    }
    _tip.stringValue = [NSString stringWithFormat:@"  %@  ", text];
    [_tip sizeToFit];
    NSSize size = _tip.frame.size;
    size.height += 8;
    _tip.frame = NSMakeRect((self.bounds.size.width - size.width) / 2, (self.bounds.size.height - size.height) / 2,
                            size.width, size.height);
    _tip.hidden = NO;
    [_tipTimer invalidate];
    _tipTimer = [NSTimer scheduledTimerWithTimeInterval:1.2 repeats:NO block:^(NSTimer*) { self->_tip.hidden = YES; }];
}
@end

// HDR で出すかを、窓のある画面の EDR の余裕から決め直す。変わったらタイトルを付け直し、描き直す
static void RefreshHdr(Term& t) {
    NSScreen* screen = t.window.screen ? t.window.screen : NSScreen.mainScreen;
    if(!screen) return;
    if(t.renderer.RefreshHdr(screen.maximumPotentialExtendedDynamicRangeColorComponentValue,
                             screen.maximumExtendedDynamicRangeColorComponentValue)) {
        UpdateTitle(t);
        t.app.NeedsDraw();
        [t.view wake];
    }
}

// 窓の絵を保存する(次に描くフレーム。終わったら札で知らせる。capture.h)
static void Capture(Term& t) {
    t.renderer.RequestCapture(DefaultCaptureBase(L.captureDir));
    t.app.NeedsDraw();
    [t.view wake];
}

// 保存する設定を、この窓に入れ直す(この窓だけの文字の大きさ・明るさは残す)
static void ApplySettings(Term& t) {
    t.app.settings = gSettings;
    if(t.fontSize > 0) t.app.settings.fontSize = t.fontSize;
    if(t.toneBrightness >= 0) t.app.settings.toneBrightness = t.toneBrightness;
    t.app.ApplySettings();
    [t.view applyFont];
    UpdateTitle(t);
    t.app.NeedsDraw();
    [t.view wake];
}

// 保存する設定が変わった: すべての窓に入れ直す。文字の大きさ・明るさが変わったら、窓ごとの値は捨てて設定に合わせる
static void ApplySettingsToAll(const AppSettings& before) {
    const bool fontChanged = before.fontSize != gSettings.fontSize;
    const bool toneChanged = before.toneBrightness != gSettings.toneBrightness;
    for(auto& t : gTerms) {
        if(fontChanged) t->fontSize = 0;
        if(toneChanged) t->toneBrightness = -1;
        ApplySettings(*t);
    }
}

// ---------------------------------------------------------------------------
// タイトル・記録
// ---------------------------------------------------------------------------
static void UpdateTitle(Term& t) {
    if(!t.window) return;
    const std::wstring& appTitle = t.app.AppTitle();
    wchar_t size[32];
    swprintf(size, 32, L"%d×%d", t.app.screen.Columns(), t.app.screen.Rows());
    wchar_t hdr[64] = L"";
    if(t.renderer.HdrActive()) swprintf(hdr, 64, L"  ·  HDR ×%.1f", t.renderer.HdrPeak());
    std::wstring title = FormatTitle(appTitle.empty() ? t.app.settings.titleFormatEmpty : t.app.settings.titleFormat,
                                     {{L"title", appTitle}, {L"size", size}, {L"app", L"AHRT"}, {L"hdr", hdr}});
    if(title.find_first_not_of(L" \t") == std::wstring::npos) title = L"AHRT";
    NSString* text = ToNS(title);
    if(t.app.Playing()) {
        NSString* state = t.app.PlaybackEnded() ? Tr(@"■ 再生終了", @"■ Ended")
                        : t.app.PlaybackPaused() ? Tr(@"⏸ 一時停止(Space で再開)", @"⏸ Paused (Space to resume)")
                                                 : Tr(@"▶ 再生中", @"▶ Playing");
        text = [NSString stringWithFormat:@"%@  ·  %@", state, text];
    }
    if(t.app.recorder.Active()) text = [NSString stringWithFormat:@"● %@  ·  %@", Tr(@"記録中", @"REC"), text];
    if(![t.window.title isEqualToString:text]) t.window.title = text;
}

static std::string DefaultRecordingPath() {
    NSString* dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Movies/AHRT"];
    [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    NSDateFormatter* f = [NSDateFormatter new];
    f.dateFormat = @"yyyyMMdd-HHmmss";
    NSString* name = [NSString stringWithFormat:@"ahrt-%@.cast", [f stringFromDate:[NSDate date]]];
    return std::string([[dir stringByAppendingPathComponent:name] UTF8String]);
}

static void StartRecording(Term& t, std::string path) {
    if(path.empty()) path = DefaultRecordingPath();
    FILE* out = fopen(path.c_str(), "wb");
    if(!out) {
        [t.view showTip:[NSString stringWithFormat:Tr(@"記録を始められませんでした: %s", @"Could not start recording: %s"),
                                                   path.c_str()]];
        return;
    }
    t.app.StartRecording(out, (long long)time(nullptr));
    UpdateTitle(t);
}

// ---------------------------------------------------------------------------
// 窓を開く・閉じる
// ---------------------------------------------------------------------------
static std::string DefaultLang();
static void Fail(NSString* message);
static id<NSWindowDelegate> gWindowDelegate;
static __weak NSWindow* gLastTermWindow;   // 最後に前にあった端末の窓(設定画面が前にあるときに使う)

static Term* TermOf(NSWindow* window) {
    for(auto& t : gTerms)
        if(t->window == window) return t.get();
    return nullptr;
}

// 前にある窓の端末(無ければ nullptr)
static Term* FrontTerm() {
    if(Term* t = TermOf(NSApp.keyWindow)) return t;
    if(Term* t = TermOf(NSApp.mainWindow)) return t;
    return TermOf(gLastTermWindow);
}

// 窓を 1 枚作って、シェル(または再生)を始める。first: 起動したときの窓(記録・再生などの引数が効く)。
// from: 新しい窓・タブの元にする窓(そのシェルの今いるフォルダで始め、位置をずらす)。tab: from のタブにする
static Term* OpenTerm(bool first, Term* from, bool tab) {
    auto owned = std::make_unique<Term>();
    Term& t = *owned;
    App& app = t.app;
    app.settings = gSettings;
    t.scale = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 2.0;
    app.cell = CellFromSettings(app.settings, t.scale);
    app.screen.Resize(app.settings.columns, app.settings.rows);

    const double s = t.scale;
    NSRect content = NSMakeRect(0, 0, app.settings.columns * app.cell.width / s, app.settings.rows * app.cell.height / s);
    NSWindow* window = [[NSWindow alloc] initWithContentRect:content
                                                   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                     backing:NSBackingStoreBuffered defer:NO];
    window.releasedWhenClosed = NO;   // 窓は Term が持つ
    window.title = @"AHRT";
    window.delegate = gWindowDelegate;
    window.tabbingIdentifier = @"AHRT";   // 同じ印の窓どうしを、タブにまとめられる
    window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    window.backgroundColor = [NSColor colorWithSRGBRed:RedOf(kDefaultBg) / 255.0 green:GreenOf(kDefaultBg) / 255.0
                                                  blue:BlueOf(kDefaultBg) / 255.0 alpha:1];
    t.window = window;
    TerminalView* view = [[TerminalView alloc] initWithFrame:content term:&t];
    t.view = view;
    window.contentView = view;
    if(from && from->window && !tab) {   // 元の窓から少しずらす
        NSPoint next = [from->window cascadeTopLeftFromPoint:NSZeroPoint];
        [window cascadeTopLeftFromPoint:next];
    } else {
        [window center];
    }
    if(window.backingScaleFactor != s) {   // 主の画面とは拡大率の違う画面に出た
        t.scale = window.backingScaleFactor;
        app.cell = CellFromSettings(app.settings, t.scale);
    }
    const double ws = t.scale;
    if(!t.renderer.Init((CAMetalLayer*)view.layer, app.cell, (int)std::lround(content.size.width * ws),
                        (int)std::lround(content.size.height * ws))) {
        Fail(Tr(@"Metal を初期化できませんでした。", @"Could not initialize Metal."));
        [view shutdown];
        return nullptr;
    }
    Term* tp = &t;
    const bool playing = first && !L.playPath.empty();
    app.display = &t.renderer;
    app.pty = playing ? nullptr : &t.pty;
    if(app.pty) app.screen.SetWidthRule(app.pty->Widths());
    app.invalidate = [tp] { [tp->view wake]; };
    app.slowKeyHeld = [](SlowKey key) {
        NSEventModifierFlags f = NSEvent.modifierFlags;
        // 左右の Ctrl(NX_DEVICELCTLKEYMASK / NX_DEVICERCTLKEYMASK)
        if(key == SlowKey::RightCtrl) return (f & 0x2000) != 0;
        if(key == SlowKey::LeftCtrl) return (f & 0x0001) != 0;
        return false;
    };
    app.anyKeyHeld = [tp] { return (bool)[tp->view anyKeyHeld]; };
    app.setClipboard = [tp](const std::wstring& text) {
        [NSPasteboard.generalPasteboard clearContents];
        [NSPasteboard.generalPasteboard setString:ToNS(text) forType:NSPasteboardTypeString];
        [tp->view showTip:[NSString stringWithFormat:Tr(@"アプリがクリップボードにコピーしました(%zu 文字)",
                                                         @"App copied to the clipboard (%zu characters)"), text.size()]];
    };
    app.titleChanged = [tp] { UpdateTitle(*tp); };
    app.Start();
    [view fitGridColumns:app.settings.columns rows:app.settings.rows];
    if(playing) {
        app.fitGrid = [tp](int columns, int rows) { [tp->view fitGridColumns:columns rows:rows]; };
        app.playbackChanged = [tp] { UpdateTitle(*tp); };
        app.StartPlayback(std::move(L.playCast));
        app.SeekPlayback(L.playStart);
        if(L.playLength >= 0) app.SetPlaybackEnd(L.playStart + L.playLength);
        t.captureAt = L.captureAt;
    } else {
        const std::wstring& shell = L.shellOverride.empty() ? app.settings.shell : L.shellOverride;
        const CellMetrics& cell = app.cell;
        const std::string cwd = from ? from->pty.CurrentDirectory() : "";
        bool ok = t.pty.Start(app.screen.Columns(), app.screen.Rows(), app.screen.Columns() * cell.width,
                              app.screen.Rows() * cell.height, ToUtf8String(shell), DefaultLang(), cwd,
                              [tp](std::string bytes) {
                                  tp->app.OnOutput(bytes);
                                  [tp->view wake];
                              },
                              [tp] {   // シェルが終わった: この窓(タブ)を閉じる
                                  tp->closeConfirmed = true;
                                  [tp->window close];
                              });
        if(!ok) {
            Fail([NSString stringWithFormat:Tr(@"シェルを起動できませんでした。\n\n%@\n\nコマンドを確かめてください(設定ファイルの shell、または起動時の引数)。",
                                               @"Could not start the shell.\n\n%@\n\nCheck the command (shell in the settings file, or the command-line argument)."),
                                            ToNS(shell)]);
            if(L.shellOverride.empty()) {   // 設定のシェルが悪いと二度と起動できなくなるので、次回は既定に戻す
                gSettings.shell = AppSettings::DefaultShell();
                gSettings.Save();
            }
            [view shutdown];
            return nullptr;
        }
    }
    app.ApplySettings();
    if(first && !L.recordPath.empty()) StartRecording(t, L.recordPath);
    t.renderer.captured = [tp](bool ok, const std::string& summary) {
        NSString* text = [NSString stringWithUTF8String:summary.c_str()];
        [tp->view showTip:[NSString stringWithFormat:@"%@%@", ok ? Tr(@"保存しました: ", @"Saved: ")
                                                                 : Tr(@"保存できませんでした: ", @"Could not save: "), text]];
        if(!tp->captureAt.empty()) {   // --capture-at: 標準エラーにも書き、最後のを保存したら終える
            fprintf(stderr, "ahrt: %s %s\n", ok ? "saved" : "could not save", summary.c_str());
            if(tp->captureNext >= tp->captureAt.size()) [NSApp terminate:nil];
        }
    };
    gTerms.push_back(std::move(owned));
    RefreshHdr(t);
    t.renderer.ShowHdrBadge();   // 開いたときも、HDR か SDR かを数秒出す
    UpdateTitle(t);
    if(tab && from && from->window) [from->window addTabbedWindow:window ordered:NSWindowAbove];
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:view];
    [view wake];
    return tp;
}

// この端末で動いているプログラム(閉じると終わるもの)。確かめが要らなければ空
static std::wstring ProgramsToAsk(Term& t) {
    return t.closeConfirmed ? std::wstring() : t.app.ProgramsEndedByClose();
}

// ---------------------------------------------------------------------------
// アプリ(メニュー・窓の出来事)
// ---------------------------------------------------------------------------
@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation AppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app { return YES; }

// 閉じるボタンと Cmd+W: この窓(タブ)だけ。シェルの中で何か動いていれば、確かめてから閉じる
- (BOOL)windowShouldClose:(NSWindow*)window {
    Term* t = TermOf(window);
    if(!t) return YES;
    std::wstring programs = ProgramsToAsk(*t);
    if(programs.empty()) return YES;
    bool ok = ConfirmClose(ToNS(programs));
    if(!TermOf(window) || t->closeConfirmed) return NO;   // 聞いている間にシェルが終わって、窓はもう閉じた
    if(!ok) return NO;
    t->closeConfirmed = true;
    return YES;
}

// Cmd+Q: すべての窓で動いているものを、まとめて 1 回だけ確かめる
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    std::wstring all;
    for(auto& t : gTerms) {
        std::wstring programs = ProgramsToAsk(*t);
        if(programs.empty()) continue;
        if(!all.empty()) all += L", ";
        all += programs;
    }
    if(!all.empty() && !ConfirmClose(ToNS(all))) return NSTerminateCancel;
    for(auto& t : gTerms) t->closeConfirmed = true;
    return NSTerminateNow;
}

- (void)applicationWillTerminate:(NSNotification*)note {
    for(auto& t : gTerms) {
        t->app.StopRecording();
        t->pty.Stop();
    }
}

// 窓が閉じた: シェルを終え、端末を消す(消すのは、AppKit が窓を閉じ終えてから)
- (void)windowWillClose:(NSNotification*)note {
    NSWindow* window = note.object;
    Term* t = TermOf(window);
    if(!t) return;
    t->app.StopRecording();
    t->pty.Stop();
    [t->view shutdown];
    dispatch_async(dispatch_get_main_queue(), ^{
        std::erase_if(gTerms, [window](const std::unique_ptr<Term>& p) { return p->window == window; });
    });
}

- (void)windowDidBecomeKey:(NSNotification*)note {
    if(TermOf(note.object)) gLastTermWindow = note.object;
}

- (void)windowDidChangeScreen:(NSNotification*)note {
    Term* t = TermOf(note.object);
    if(!t) return;
    [t->view viewDidChangeBackingProperties];
    RefreshHdr(*t);
}

// Cmd+N: 新しい窓。Cmd+T(とタブバーの +): 前の窓に、タブを足す
- (void)newWindow:(id)sender { OpenTerm(false, FrontTerm(), false); }
- (void)newTab:(id)sender {
    Term* from = FrontTerm();
    OpenTerm(false, from, from != nullptr);
}
- (void)newWindowForTab:(id)sender { [self newTab:sender]; }

- (void)reloadSettings:(id)sender {
    Term* front = FrontTerm();
    auto tip = [front](NSString* text) { if(front) [front->view showTip:text]; };
    if(!AppSettings::useFile) {
        tip(Tr(@"既定の設定で起動しているので、読み直す設定ファイルはありません",
               @"Started with defaults: there is no settings file to reload"));
        return;
    }
    if(SettingsDialogOpen()) {   // 保存していない変更を、ファイルの値で上書きしないように
        tip(Tr(@"設定画面を閉じてから読み直してください", @"Close the settings window to reload"));
        return;
    }
    AppSettings fresh;
    fresh.Load();
    gSettings = fresh;
    const bool languageChanged = g_language != fresh.language;
    g_language = fresh.language;
    for(auto& t : gTerms) {   // 読み直したら、窓ごとの文字の大きさ・明るさも設定に戻す
        t->fontSize = 0;
        t->toneBrightness = -1;
        ApplySettings(*t);
    }
    if(languageChanged) BuildMenu();
    tip(Tr(@"設定を読み直しました", @"Settings reloaded"));
}
- (void)openSettingsFile:(id)sender {
    if(!AppSettings::useFile) return;
    gSettings.Save();   // まだ無ければ、いまの値で作る
    NSArray* dirs = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    NSString* path = AppSettings::filePath.empty()
        ? [dirs[0] stringByAppendingPathComponent:@"ahrt/settings.ini"] : ToNS(AppSettings::filePath);
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]];
}
- (void)showSettings:(id)sender {
    static AppSettings before;   // 設定画面が変える前の値(文字の大きさ・明るさが変わったかを見る)
    before = gSettings;
    SettingsDialogHooks hooks;
    hooks.changed = [] {
        const bool languageChanged = g_language != gSettings.language;
        g_language = gSettings.language;
        ApplySettingsToAll(before);
        before = gSettings;
        if(languageChanged) BuildMenu();
    };
    hooks.resetTerminal = [] {
        if(Term* t = FrontTerm()) {
            t->app.ResetTerminal();
            [t->view wake];
        }
    };
    hooks.titleFormatChanged = [] {
        for(auto& t : gTerms) {
            t->app.settings.titleFormat = gSettings.titleFormat;
            t->app.settings.titleFormatEmpty = gSettings.titleFormatEmpty;
            UpdateTitle(*t);
        }
    };
    hooks.currentSize = [](int& columns, int& rows) {
        Term* t = FrontTerm();
        if(!t && !gTerms.empty()) t = gTerms.front().get();
        columns = t ? t->app.screen.Columns() : gSettings.columns;
        rows = t ? t->app.screen.Rows() : gSettings.rows;
    };
    OpenSettingsDialog(&gSettings, hooks);
}
@end

static void BuildMenu() {
    NSMenu* bar = [NSMenu new];
    auto submenu = [&](NSString* title) {
        NSMenuItem* item = [bar addItemWithTitle:title action:nil keyEquivalent:@""];
        NSMenu* menu = [[NSMenu alloc] initWithTitle:title];
        item.submenu = menu;
        return menu;
    };
    NSMenu* app = submenu(@"AHRT");
    [app addItemWithTitle:Tr(@"AHRT について", @"About AHRT") action:@selector(orderFrontStandardAboutPanel:)
            keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:Tr(@"設定…", @"Settings…") action:@selector(showSettings:) keyEquivalent:@","];
    [app addItemWithTitle:Tr(@"設定ファイルを開く…", @"Open Settings File…") action:@selector(openSettingsFile:)
            keyEquivalent:@""];
    [app addItemWithTitle:Tr(@"設定を読み直す", @"Reload Settings") action:@selector(reloadSettings:) keyEquivalent:@"r"];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:Tr(@"AHRT を隠す", @"Hide AHRT") action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:Tr(@"AHRT を終了", @"Quit AHRT") action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu* file = submenu(Tr(@"ファイル", @"File"));
    [file addItemWithTitle:Tr(@"新しいウインドウ", @"New Window") action:@selector(newWindow:) keyEquivalent:@"n"];
    [file addItemWithTitle:Tr(@"新しいタブ", @"New Tab") action:@selector(newTab:) keyEquivalent:@"t"];
    [file addItem:NSMenuItem.separatorItem];
    [file addItemWithTitle:Tr(@"閉じる", @"Close") action:@selector(performClose:) keyEquivalent:@"w"];
    NSMenu* edit = submenu(Tr(@"編集", @"Edit"));
    [edit addItemWithTitle:Tr(@"コピー", @"Copy") action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:Tr(@"貼り付け", @"Paste") action:@selector(paste:) keyEquivalent:@"v"];
    NSMenu* view = submenu(Tr(@"表示", @"View"));
    [view addItemWithTitle:Tr(@"文字を大きく", @"Bigger") action:@selector(biggerFont:) keyEquivalent:@"+"];
    [view addItemWithTitle:Tr(@"文字を小さく", @"Smaller") action:@selector(smallerFont:) keyEquivalent:@"-"];
    [view addItem:NSMenuItem.separatorItem];
    NSMenuItem* full = [view addItemWithTitle:Tr(@"フルスクリーン", @"Enter Full Screen")
                                       action:@selector(toggleFullScreen:) keyEquivalent:@"f"];
    full.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    NSMenu* term = submenu(Tr(@"端末", @"Terminal"));
    [term addItemWithTitle:Tr(@"端末のリセット", @"Reset Terminal") action:@selector(resetTerminal:) keyEquivalent:@""];
    [term addItemWithTitle:Tr(@"記録を始める", @"Start Recording") action:@selector(toggleRecording:) keyEquivalent:@""];
    [term addItemWithTitle:Tr(@"ウインドウの画像を保存", @"Save Window Image") action:@selector(captureWindow:) keyEquivalent:@"S"];
    NSMenu* window = submenu(Tr(@"ウインドウ", @"Window"));
    [window addItemWithTitle:Tr(@"しまう", @"Minimize") action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = window;
}

// ---------------------------------------------------------------------------
// 書き出し: 窓を出さずに、時計を 1/fps 秒ずつ進めて 1 フレームずつ描き、PNG にする(win32/main.cpp の RunExport と同じ)
// ---------------------------------------------------------------------------
static void WriteMp4Script(const std::string& dir, int fps) {
    std::string path = dir + "/make-mp4.sh";
    FILE* f = fopen(path.c_str(), "wb");
    if(!f) return;
    fprintf(f,
            "#!/bin/sh\n"
            "# AHRT: frame*.png -> out.mp4 (needs ffmpeg)\n"
            "cd \"$(dirname \"$0\")\" && ffmpeg -y -framerate %d -i frame%%05d.png "
            "-vf \"scale=iw*2:ih*2:flags=neighbor:out_color_matrix=bt709:out_range=tv,format=yuv420p\" "
            "-c:v libx264 -preset slow -crf 14 -tune animation "
            "-color_primaries bt709 -color_trc bt709 -colorspace bt709 -movflags +faststart out.mp4\n",
            fps);
    fclose(f);
    chmod(path.c_str(), 0755);
}

static int RunExport() {
    Term& t = *gTerms.front();
    App& app = t.app;
    const double step = 1.0 / L.exportFps;
    int after = 0;
    for(;;) {
        @autoreleasepool {
            if(L.exportPreroll > 0) {
                --L.exportPreroll;
                app.Frame(true);
                app.AdvanceVirtualClock(step);
                continue;
            }
            char name[32];
            snprintf(name, sizeof(name), "/frame%05d.png", L.exportFrame);
            t.renderer.RequestFramePng(L.exportDir + name);
            app.Frame(true);
            if(!t.renderer.LastFrameSaved()) {
                fprintf(stderr, "ahrt: could not save a frame: %s%s\n", L.exportDir.c_str(), name);
                return 1;
            }
            ++L.exportFrame;
            if(L.exportFrame % L.exportFps == 0) fprintf(stderr, "\rahrt: %d / %d frames", L.exportFrame, L.exportTotal);
            if(L.playLength >= 0 ? L.exportFrame >= L.exportTotal : (app.PlaybackEnded() && ++after > L.exportFps)) {
                WriteMp4Script(L.exportDir, L.exportFps);
                fprintf(stderr, "\rahrt: exported %d frames (%d fps) to %s\n"
                                "      run make-mp4.sh there to make out.mp4 (needs ffmpeg)\n",
                        L.exportFrame, L.exportFps, L.exportDir.c_str());
                return 0;
            }
            app.AdvanceVirtualClock(step);
        }
    }
}

// ---------------------------------------------------------------------------
// 起動
// ---------------------------------------------------------------------------
static double ParseTimeArg(const std::string& s) {
    double total = 0, part = 0;
    bool any = false;
    size_t i = 0;
    for(;;) {
        char* end = nullptr;
        part = std::strtod(s.c_str() + i, &end);
        size_t used = end - (s.c_str() + i);
        if(used == 0 || part < 0) return -1;
        any = true;
        i += used;
        if(i < s.size() && s[i] == ':') {
            total = (total + part) * 60;
            ++i;
            continue;
        }
        break;
    }
    double value = (any && i == s.size()) ? total + part : -1;
    return (value >= 0 && value < 1e9) ? value : -1;
}

static std::string AbsolutePath(const std::string& path) {
    if(!path.empty() && path[0] == '/') return path;
    if(!path.empty() && path[0] == '~') return std::string([NSHomeDirectory() UTF8String]) + path.substr(1);
    char cwd[4096];
    if(!getcwd(cwd, sizeof(cwd))) return path;
    return std::string(cwd) + "/" + path;
}

// LANG が無いときに子へ渡す値(macOS の優先する言語から)。
// 起動したときに一度だけ決める(AHRT の言語の設定で AppleLanguages を変える前の、macOS の設定から)
static std::string DefaultLang() {
    static const std::string lang = [] {
        NSString* first = NSLocale.preferredLanguages.firstObject;
        return std::string(first && [first hasPrefix:@"ja"] ? "ja_JP.UTF-8" : "en_US.UTF-8");
    }();
    return lang;
}

static void Fail(NSString* message) {
    if(!L.exportDir.empty() || !NSApp) {
        fprintf(stderr, "ahrt: %s\n", message.UTF8String);
        return;
    }
    NSAlert* alert = [NSAlert new];
    alert.messageText = @"AHRT";
    alert.informativeText = message;
    [alert runModal];
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        // 引数(win32/main.cpp と同じ):
        //   --defaults / --settings <file> / --record <file> / --play <file> / --export <dir> / --fps <n> /
        //   --ss <時刻> / --t <長さ>。残りは起動するシェル(例: ahrt /bin/bash --login)
        int i = 1;
        for(; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
            if(a == "--version") {   // 版を出して終える(Homebrew の formula の確かめにも使う)
                printf("AHRT %s\n", AHRT_VERSION_STRING);
                return 0;
            }
            if(a == "--defaults") AppSettings::useFile = false;
            else if(a == "--settings") { std::string p = AbsolutePath(next()); AppSettings::filePath = std::wstring(p.begin(), p.end()); }
            else if(a == "--record") L.recordPath = AbsolutePath(next());
            else if(a == "--play") L.playPath = AbsolutePath(next());
            else if(a == "--export") L.exportDir = AbsolutePath(next());
            else if(a == "--capture-dir") L.captureDir = AbsolutePath(next());
            else if(a == "--capture-at") {   // 秒をコンマで区切って(--play と使う。調べる・比べるため)
                std::string list = next();
                for(size_t k = 0; k <= list.size();) {
                    size_t comma = list.find(',', k);
                    if(comma == std::string::npos) comma = list.size();
                    double t = ParseTimeArg(list.substr(k, comma - k));
                    if(t >= 0) L.captureAt.push_back(t);
                    k = comma + 1;
                }
                std::sort(L.captureAt.begin(), L.captureAt.end());
            }
            else if(a == "--fps") L.exportFps = std::clamp(atoi(next().c_str()), 1, 240);
            else if(a == "--ss" || a == "-ss") L.playStart = std::max(0.0, ParseTimeArg(next()));
            else if(a == "--t" || a == "-t") L.playLength = ParseTimeArg(next());
            else if(a.rfind("-psn_", 0) == 0) continue;   // Finder から起動したときの引数
            else break;
        }
        for(std::string rest; i < argc; ++i) {
            if(!L.shellOverride.empty()) L.shellOverride += L' ';
            Utf8Decoder d;
            std::vector<char32_t> cps;
            d.Feed(argv[i], cps);
            L.shellOverride.append(cps.begin(), cps.end());
        }
        gSettings.Load();
        g_language = gSettings.language;
        // AppKit が足すメニュー(タブ・ウインドウの並べ方など)の言葉も、AHRT の言語の設定に合わせる。
        // 自動なら macOS の設定のまま(Info.plist の CFBundleLocalizations から選ばれる)。変えたら、次に起動したときから
        DefaultLang();
        if(g_language != AppSettings::kLanguageAuto) {
            NSString* lang = g_language == AppSettings::kLanguageJapanese ? @"ja" : @"en";
            [NSUserDefaults.standardUserDefaults setVolatileDomain:@{@"AppleLanguages": @[lang]} forName:NSArgumentDomain];
        }

        if(!L.exportDir.empty()) {
            if(L.playPath.empty()) {
                fprintf(stderr, "ahrt: use --export together with --play <recording>\n");
                return 1;
            }
            [NSFileManager.defaultManager createDirectoryAtPath:[NSString stringWithUTF8String:L.exportDir.c_str()]
                                    withIntermediateDirectories:YES attributes:nil error:nil];
        }
        if(!L.playPath.empty()) {
            std::string text, error;
            bool ok = false;
            if(FILE* in = fopen(L.playPath.c_str(), "rb")) {
                char buf[65536];
                for(size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
                fclose(in);
                ok = ParseCast(text, L.playCast, error);
            } else {
                error = "cannot open the file";
            }
            if(!ok) {
                fprintf(stderr, "ahrt: could not play the recording: %s: %s\n", L.playPath.c_str(), error.c_str());
                return 1;
            }
        }

        // 書き出し: 窓を出さずに描く
        if(!L.exportDir.empty()) {
            gTerms.push_back(std::make_unique<Term>());
            Term& t = *gTerms.front();
            App& app = t.app;
            app.settings = gSettings;
            t.scale = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 2.0;
            app.cell = CellFromSettings(app.settings, t.scale);
            app.screen.Resize(app.settings.columns, app.settings.rows);
            if(!t.renderer.Init(nil, app.cell, app.settings.columns * app.cell.width,
                                app.settings.rows * app.cell.height)) {
                fprintf(stderr, "ahrt: could not initialize Metal\n");
                return 1;
            }
            t.renderer.exportMode = true;
            app.display = &t.renderer;
            Term* tp = &t;
            app.fitGrid = [tp](int columns, int rows) {
                tp->renderer.Resize(columns * tp->app.cell.width, rows * tp->app.cell.height);
            };
            app.Start();
            app.UseVirtualClock();
            const Cast& c = L.playCast;
            double frames = L.playLength >= 0 ? std::max(1.0, std::ceil(L.playLength * L.exportFps))
                                              : std::ceil(std::max(0.0, c.Length() - L.playStart) * L.exportFps) + 1 + L.exportFps;
            L.exportTotal = (int)std::min(frames, 2e9);
            app.StartPlayback(std::move(L.playCast));
            double preroll = std::min(L.playStart, 2.0);
            app.SeekPlayback(L.playStart - preroll);
            L.exportPreroll = (int)std::lround(preroll * L.exportFps);
            if(L.playLength >= 0) app.SetPlaybackEnd(L.playStart + L.playLength);
            app.ApplySettings();
            return RunExport();
        }

        // 文字キーの長押しで、アクセント付き文字の候補を出さず、キーをくり返す(端末ではくり返しが要る)
        [NSUserDefaults.standardUserDefaults registerDefaults:@{@"ApplePressAndHoldEnabled": @NO}];
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        AppDelegate* delegate = [AppDelegate new];
        NSApp.delegate = delegate;
        gWindowDelegate = delegate;
        BuildMenu();
        if(!OpenTerm(true, nullptr, false)) return 1;
        [NSApp activateIgnoringOtherApps:YES];
        [NSApp run];
    }
    return 0;
}

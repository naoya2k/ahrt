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

struct MacState {
    App app;
    UnixPty pty;
    MetalRenderer renderer;
    NSWindow* window = nil;
    TerminalView* view = nil;
    std::wstring shellOverride;   // 起動時の引数で指定したシェル(空なら設定のシェル)
    std::string recordPath;       // 起動したときから記録するファイル(--record)
    std::string captureDir;       // 窓の絵の保存先(--capture-dir。空ならピクチャ/AHRT)
    std::vector<double> captureAt;   // 再生のこの位置(秒)で窓の絵を保存し、最後のを保存したら終える(--capture-at)
    size_t captureNext = 0;
    std::string playPath;         // 再生する記録(--play)
    Cast playCast;
    std::string exportDir;        // 書き出し(--export。--play と使う)
    int exportFps = 60;
    int exportFrame = 0, exportTotal = 0, exportPreroll = 0;
    double playStart = 0, playLength = -1;
    double scale = 1;             // 窓のある画面の拡大率(Retina は 2)
    bool selecting = false;
    bool minimapDragging = false;
    int reportedButtons = 0;
    bool closeConfirmed = false;  // 閉じてよいと分かっている(確かめた、シェルが終わった)。終わるときに、もう一度は聞かない
} g;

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
static CellMetrics CellFromSettings(double scale) {
    const AppSettings& s = g.app.settings;
    return MetalRenderer::MeasureCell(s.fontName, s.wideFontName, (int)std::lround(s.fontSize * scale),
                                      (int)std::lround(s.lineGap * scale));
}

static void UpdateTitle();
static void ShowTip(NSString* text);
static void RefreshHdr();
static void BuildMenu();
static void Capture();

// ---------------------------------------------------------------------------
// 端末の窓の中身
// ---------------------------------------------------------------------------
@interface TerminalView : NSView <NSTextInputClient>
- (void)wake;
- (void)applyFont;
- (void)fitGridColumns:(int)columns rows:(int)rows;
@end

@implementation TerminalView {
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

- (instancetype)initWithFrame:(NSRect)frame {
    if((self = [super initWithFrame:frame])) {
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

// 画面の更新ごと: 描くものがあれば 1 フレーム描く。無ければ合図を止めて、CPU を使わずに待つ
- (void)tick:(CADisplayLink*)link {
    if(!g.app.display) return;
    RefreshHdr();   // 画面の明るさを変えると、出せる光の上限も変わる
    // --capture-at: 再生がその位置を過ぎたら、次に描くフレームを保存する
    if(g.captureNext < g.captureAt.size() && g.app.Playing() &&
       (g.app.PlaybackPosition() >= g.captureAt[g.captureNext] || g.app.PlaybackEnded())) {
        ++g.captureNext;
        Capture();
    }
    if(g.app.WantsFrame()) {
        g.app.Frame(true);
        return;
    }
    _link.paused = YES;
    // 同期出力を待っている: l が来ないまま待ち時間が切れたら起きて描く
    int wait = g.app.SyncWaitMs();
    if(wait >= 0) {
        [_syncTimer invalidate];
        _syncTimer = [NSTimer scheduledTimerWithTimeInterval:wait / 1000.0 repeats:NO block:^(NSTimer*) {
            [self wake];
        }];
    }
}

- (double)scale { return self.window ? self.window.backingScaleFactor : g.scale; }

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self resized];
}

- (void)resized {
    if(!g.app.display) return;
    double s = [self scale];
    int w = (int)std::lround(self.bounds.size.width * s), h = (int)std::lround(self.bounds.size.height * s);
    ((CAMetalLayer*)self.layer).contentsScale = s;
    g.renderer.Resize(w, h);
    g.app.ResizeToClient(w, h);
    g.app.NeedsDraw();
    [self wake];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if(!g.app.display || !self.window) return;
    if(std::fabs(self.window.backingScaleFactor - g.scale) > 1e-3) {
        g.scale = self.window.backingScaleFactor;
        [self applyFont];
    }
    [self resized];
}

// 設定のフォント(または画面の拡大率)が変わっていたら描画・表示に渡し、桁数・行数はそのままで窓の大きさを変える
- (void)applyFont {
    int cols = g.app.screen.Columns(), rows = g.app.screen.Rows();
    if(!g.app.SetCell(CellFromSettings(g.scale))) return;
    g.pty.SetCellPixels(g.app.cell.width, g.app.cell.height);
    [self fitGridColumns:cols rows:rows];
    [self resized];
}

// 窓の中を、桁数×行数ぶんの大きさにする(全画面のときはそのまま)
- (void)fitGridColumns:(int)columns rows:(int)rows {
    NSWindow* w = self.window;
    if(!w) return;
    const double s = g.scale;
    const CellMetrics& cell = g.app.cell;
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
                                                     NSTrackingInVisibleRect | NSTrackingCursorUpdate
                                               owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)cursorUpdate:(NSEvent*)event { [NSCursor.IBeamCursor set]; }

- (NSPoint)pixelOf:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    double s = [self scale];
    return NSMakePoint(p.x * s, p.y * s);
}

// 押している Option キーを Meta として使うか(設定の optionMeta。左右は、機種による修飾キーの印で見分ける)
static bool OptionIsMeta(NSEventModifierFlags f) {
    if(!(f & NSEventModifierFlagOption)) return false;
    const bool left = (f & 0x20) != 0, right = (f & 0x40) != 0;   // NX_DEVICELALTKEYMASK / NX_DEVICERALTKEYMASK
    switch(g.app.settings.optionMeta) {
    case OptionMeta::Both: return true;
    case OptionMeta::Left: return left;
    case OptionMeta::Right: return right;
    default: return false;
    }
}

// Meta として使わない Option は、修飾に数えない(記号の入力に使う)
static KeyModifiers ModifiersOf(NSEventModifierFlags f) {
    KeyModifiers mods;
    mods.shift = (f & NSEventModifierFlagShift) != 0;
    mods.control = (f & NSEventModifierFlagControl) != 0;
    mods.alt = OptionIsMeta(f);
    return mods;
}

// 日本語キーボードの ¥ キーで打った ¥ を、設定によりバックスラッシュにする
static char32_t YenKey(char32_t ch, unsigned short keyCode) {
    return ch == 0xA5 && keyCode == kVK_JIS_Yen && g.app.settings.yenAsBackslash ? U'\\' : ch;
}

- (BOOL)minimapAt:(NSPoint)p dragging:(bool)dragging {
    int line;
    if(!g.renderer.MinimapLineAt((int)p.x, (int)p.y, dragging, line)) return NO;
    TerminalScreen& screen = g.app.screen;
    int top = line - screen.Rows() / 2;
    int offset = std::clamp(screen.HistorySize() - top, 1, screen.HistorySize());
    g.app.ScrollViewBy(offset - screen.ViewOffset());
    [self wake];
    return YES;
}

// ボタンの押し下げ・離しを、アプリが求めていれば報告する(win32/main.cpp の ReportMouseButton と同じ)
- (BOOL)report:(int)button down:(bool)down event:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    int col, row;
    g.app.CellAt((int)p.x, (int)p.y, col, row);
    KeyModifiers mods = ModifiersOf(event.modifierFlags);
    int bit = 1 << button;
    if(!down) {
        if(!(g.reportedButtons & bit)) return NO;
        g.reportedButtons &= ~bit;
        mods.shift = false;
        g.app.MouseButton(button, false, col, row, mods, (int)p.x, (int)p.y);
        [self wake];
        return YES;
    }
    if(!g.app.MouseButton(button, true, col, row, mods, (int)p.x, (int)p.y)) return NO;
    g.reportedButtons |= bit;
    [self wake];
    return YES;
}

- (void)mouseDown:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    if([self minimapAt:p dragging:false]) {
        g.minimapDragging = true;
        g.renderer.SetMinimapDragging(true);
        return;
    }
    if([self report:0 down:true event:event]) return;
    int col, row;
    g.app.CellAt((int)p.x, (int)p.y, col, row);
    if(event.clickCount == 2) {
        SelectWordAt(g.app.screen, col, row, g.app.selection);
    } else if(event.clickCount >= 3) {
        g.app.SelectLine(row);
    } else if(g.app.selection.active && (event.modifierFlags & NSEventModifierFlagShift)) {
        g.app.selection.Update(col, row);
        g.app.selection.dragging = true;
    } else {
        g.app.selection.Begin(col, row);
    }
    g.selecting = true;
    g.app.NeedsDraw();
    [self wake];
}

- (void)mouseDragged:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    if(g.minimapDragging) {
        [self minimapAt:p dragging:true];
        return;
    }
    int col, row;
    g.app.CellAt((int)p.x, (int)p.y, col, row);
    if(!g.app.selection.dragging) {
        int held = (g.reportedButtons & 1) ? 0 : (g.reportedButtons & 2) ? 1 : (g.reportedButtons & 4) ? 2 : -1;
        KeyModifiers mods = ModifiersOf(event.modifierFlags);
        if(held >= 0) mods.shift = false;
        if(g.app.MouseMove(col, row, held, mods)) { [self wake]; return; }
    }
    if(g.app.selection.dragging) {
        g.app.selection.Update(col, row);
        g.app.NeedsDraw();
        [self wake];
    }
}

- (void)mouseMoved:(NSEvent*)event {
    NSPoint p = [self pixelOf:event];
    int col, row;
    g.app.CellAt((int)p.x, (int)p.y, col, row);
    if(g.app.MouseMove(col, row, -1, ModifiersOf(event.modifierFlags))) [self wake];
}

- (void)mouseUp:(NSEvent*)event {
    if([self report:0 down:false event:event]) return;
    if(g.minimapDragging) {
        g.minimapDragging = false;
        g.renderer.SetMinimapDragging(false);
        g.app.NeedsDraw();
        [self wake];
        return;
    }
    g.app.selection.dragging = false;
    if(g.selecting && g.app.selection.active) [self copy:nil];   // 選んだ範囲をコピーする(選択は残す)
    g.selecting = false;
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
    if(event.hasPreciseScrollingDeltas) dy /= std::max(1.0, g.app.cell.height / g.scale);
    if(event.momentumPhase != NSEventPhaseNone && event.hasPreciseScrollingDeltas) dy *= 0.5;
    _wheel += dy;
    int notches = (int)_wheel;
    if(notches == 0) return;
    _wheel -= notches;
    NSEventModifierFlags f = event.modifierFlags;
    // Cmd+Shift+ホイール: 画面の明るさ。Cmd+ホイール: 文字の大きさ(この起動の間だけ)
    if(f & NSEventModifierFlagCommand) {
        AppSettings& s = g.app.settings;
        if(f & NSEventModifierFlagShift) {
            s.toneBrightness += notches * AppSettings::kToneStep;
            s.Clamp();
            g.app.ApplySettings();
            ShowTip([NSString stringWithFormat:Tr(@"画面の明るさ %d%%", @"Brightness %d%%"), s.toneBrightness]);
            RefreshSettingsDialog();
        } else {
            s.fontSize += notches > 0 ? 1 : -1;
            s.Clamp();
            [self applyFont];
            ShowTip([NSString stringWithFormat:Tr(@"文字の大きさ %dpx", @"Font size %dpx"), s.fontSize]);
            RefreshSettingsDialog();
        }
        g.app.NeedsDraw();
        [self wake];
        return;
    }
    NSPoint p = [self pixelOf:event];
    int col, row;
    g.app.CellAt((int)p.x, (int)p.y, col, row);
    g.app.Wheel(notches, col, row, (f & NSEventModifierFlagShift) != 0, (f & NSEventModifierFlagControl) != 0);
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
    const int page = std::max(1, g.app.screen.Rows() - 1);
    int lines;
    switch(event.keyCode) {
    case kVK_UpArrow: lines = 1; break;
    case kVK_DownArrow: lines = -1; break;
    case kVK_PageUp: lines = page; break;
    case kVK_PageDown: lines = -page; break;
    case kVK_Home: lines = INT_MAX / 2; break;                       // ScrollView が履歴の長さに切り詰める
    case kVK_End: lines = -g.app.screen.ViewOffset(); break;
    default: return NO;
    }
    g.app.ScrollViewBy(lines);   // 代替画面(vim など)では動かない
    [self wake];
    return YES;
}

- (void)keyDown:(NSEvent*)event {
    [_keysDown addObject:@(event.keyCode)];
    _lastKeyCode = event.keyCode;
    NSEventModifierFlags f = event.modifierFlags;
    // 変換中は、キーをすべて IME へ(Enter や矢印は IME が使う。シェルへ送らない)
    // Ctrl+Shift+F12: 窓の絵を保存する(Windows と同じキー。メニューの Cmd+Shift+S でも)
    if(event.keyCode == kVK_F12 && (f & NSEventModifierFlagControl) && (f & NSEventModifierFlagShift)) {
        Capture();
        return;
    }
    if(_marked.length > 0) {
        [self.inputContext handleEvent:event];
        [self wake];
        return;
    }
    if([self scrollKey:event]) return;
    KeyModifiers mods = ModifiersOf(f);
    Key key = KeyFromKeyCode(event.keyCode);
    if(key != Key::None && g.app.KeyDown(key, mods)) {
        [NSCursor setHiddenUntilMouseMoves:YES];
        [self wake];
        return;
    }
    NSString* plain = event.charactersIgnoringModifiers;   // Shift だけをかけた文字
    char32_t ch = YenKey(FirstCodepoint(plain), event.keyCode);
    if(mods.control && ch) {
        // Ctrl+英字・@[\]^_ など: 制御文字。Ctrl+Option は ESC + 制御文字。それ以外(Ctrl+% など)は KeyWithoutChar
        char32_t control = 0x80;
        if(ch >= U'a' && ch <= U'z') control = ch - 0x60;
        else if(ch >= U'@' && ch <= U'_') control = ch - 0x40;
        else if(ch == U' ' || ch == U'2') control = 0;
        else if(ch == U'6') control = 0x1e;
        else if(ch == U'-' || ch == U'/') control = 0x1f;
        if(control <= 0x1f && !mods.alt) g.app.TypeChar(control == 0 ? U' ' : control, true);
        else g.app.KeyWithoutChar(ch, mods);
        [NSCursor setHiddenUntilMouseMoves:YES];
        [self wake];
        return;
    }
    if(mods.alt && ch) {   // Option を Meta として: ESC を前につけて送る
        g.app.TypeAltChar(ch);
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
    if(_marked.length > 0 || g.app.ime.active) {   // 確定
        [_marked setAttributedString:[NSAttributedString new]];
        g.app.UpdateComposition(&cps, nullptr);
        g.app.EndComposition();
    } else {
        for(char32_t c : cps) g.app.TypeChar(YenKey(c, _lastKeyCode), false);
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
        if(was) g.app.EndComposition();
        [self wake];
        return;
    }
    if(!was) g.app.StartComposition();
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
    g.app.UpdateComposition(nullptr, &next);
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
    g.app.CompositionAnchor(col, row);
    const double s = [self scale];
    const CellMetrics& cell = g.app.cell;
    NSRect r = NSMakeRect(col * cell.width / s, row * cell.height / s, cell.width * 2 / s, cell.height / s);
    r = [self convertRect:r toView:nil];
    return [self.window convertRectToScreen:r];
}

// IME で文字を作るモード(ひらがななど)か。カーソルの色を変える
- (void)inputSourceChanged:(NSNotification*)note {
    NSString* source = self.inputContext.selectedKeyboardInputSource;
    bool on = source && [source containsString:@"inputmethod"] && ![source hasSuffix:@"Roman"] &&
              ![source hasSuffix:@".ABC"];
    g.app.SetImeOn(on);
    [self wake];
}

- (BOOL)becomeFirstResponder {
    [self inputSourceChanged:nil];
    return [super becomeFirstResponder];
}

// ---- 編集のメニュー ------------------------------------------------------------
- (void)copy:(id)sender {
    std::wstring text = g.app.SelectedText();
    if(text.empty()) return;
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:ToNS(text) forType:NSPasteboardTypeString];
}

- (void)paste:(id)sender {
    NSString* text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
    if(!text) return;
    g.app.Paste(FromNS(text));
    [self wake];
}

- (void)resetTerminal:(id)sender {
    if(!ConfirmResetTerminal()) return;
    g.app.ResetTerminal();
    [self wake];
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if(item.action == @selector(copy:)) return g.app.selection.active;
    return YES;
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

static void ShowTip(NSString* text) { [g.view showTip:text]; }

// HDR で出すかを、窓のある画面の EDR の余裕から決め直す。変わったらタイトルを付け直し、描き直す
static void RefreshHdr() {
    NSScreen* screen = g.window.screen ? g.window.screen : NSScreen.mainScreen;
    if(!screen) return;
    if(g.renderer.RefreshHdr(screen.maximumPotentialExtendedDynamicRangeColorComponentValue,
                             screen.maximumExtendedDynamicRangeColorComponentValue)) {
        UpdateTitle();
        g.app.NeedsDraw();
        [g.view wake];
    }
}

// 窓の絵を保存する(次に描くフレーム。終わったら札で知らせる。capture.h)
static void Capture() {
    g.renderer.RequestCapture(DefaultCaptureBase(g.captureDir));
    g.app.NeedsDraw();
    [g.view wake];
}

// ---------------------------------------------------------------------------
// タイトル・記録
// ---------------------------------------------------------------------------
static void UpdateTitle() {
    if(!g.window) return;
    const std::wstring& appTitle = g.app.AppTitle();
    wchar_t size[32];
    swprintf(size, 32, L"%d×%d", g.app.screen.Columns(), g.app.screen.Rows());
    wchar_t hdr[64] = L"";
    if(g.renderer.HdrActive()) swprintf(hdr, 64, L"  ·  HDR ×%.1f", g.renderer.HdrPeak());
    std::wstring title = FormatTitle(appTitle.empty() ? g.app.settings.titleFormatEmpty : g.app.settings.titleFormat,
                                     {{L"title", appTitle}, {L"size", size}, {L"app", L"AHRT"}, {L"hdr", hdr}});
    if(title.find_first_not_of(L" \t") == std::wstring::npos) title = L"AHRT";
    NSString* t = ToNS(title);
    if(g.app.Playing()) {
        NSString* state = g.app.PlaybackEnded() ? Tr(@"■ 再生終了", @"■ Ended")
                        : g.app.PlaybackPaused() ? Tr(@"⏸ 一時停止(Space で再開)", @"⏸ Paused (Space to resume)")
                                                 : Tr(@"▶ 再生中", @"▶ Playing");
        t = [NSString stringWithFormat:@"%@  ·  %@", state, t];
    }
    if(g.app.recorder.Active()) t = [NSString stringWithFormat:@"● %@  ·  %@", Tr(@"記録中", @"REC"), t];
    if(![g.window.title isEqualToString:t]) g.window.title = t;
}

static std::string DefaultRecordingPath() {
    NSString* dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Movies/AHRT"];
    [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    NSDateFormatter* f = [NSDateFormatter new];
    f.dateFormat = @"yyyyMMdd-HHmmss";
    NSString* name = [NSString stringWithFormat:@"ahrt-%@.cast", [f stringFromDate:[NSDate date]]];
    return std::string([[dir stringByAppendingPathComponent:name] UTF8String]);
}

static void StartRecording(std::string path) {
    if(path.empty()) path = DefaultRecordingPath();
    FILE* out = fopen(path.c_str(), "wb");
    if(!out) {
        ShowTip([NSString stringWithFormat:Tr(@"記録を始められませんでした: %s", @"Could not start recording: %s"),
                                           path.c_str()]);
        return;
    }
    g.app.StartRecording(out, (long long)time(nullptr));
    UpdateTitle();
}

// ---------------------------------------------------------------------------
// アプリ(メニュー・窓の出来事)
// ---------------------------------------------------------------------------
@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation AppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app { return YES; }
// 閉じるボタンと Cmd+W(窓)、Cmd+Q(アプリ)。シェルの中で何か動いていれば、確かめてから閉じる
- (BOOL)confirmClose {
    if(g.closeConfirmed) return YES;
    std::wstring programs = g.app.ProgramsEndedByClose();
    if(!programs.empty()) {
        bool ok = ConfirmClose(ToNS(programs));
        // 聞いている間にシェルが終わって、窓はもう閉じた: 答えにかかわらず、アプリも終える
        if(g.closeConfirmed) dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
        else if(!ok) return NO;
    }
    g.closeConfirmed = true;
    return YES;
}
- (BOOL)windowShouldClose:(NSWindow*)window { return [self confirmClose]; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    return [self confirmClose] ? NSTerminateNow : NSTerminateCancel;
}
- (void)applicationWillTerminate:(NSNotification*)note {
    g.app.StopRecording();
    g.pty.Stop();
}
- (void)windowDidChangeScreen:(NSNotification*)note {
    [g.view viewDidChangeBackingProperties];
    RefreshHdr();
}
- (void)captureWindow:(id)sender { Capture(); }

- (void)toggleRecording:(id)sender {
    if(g.app.recorder.Active()) {
        g.app.StopRecording();
        UpdateTitle();
    } else {
        StartRecording("");
    }
}
- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if(item.action == @selector(toggleRecording:))
        item.title = g.app.recorder.Active() ? Tr(@"記録を止める", @"Stop Recording")
                                             : Tr(@"記録を始める", @"Start Recording");
    return YES;
}
- (void)reloadSettings:(id)sender {
    if(!AppSettings::useFile) {
        ShowTip(Tr(@"既定の設定で起動しているので、読み直す設定ファイルはありません",
                   @"Started with defaults: there is no settings file to reload"));
        return;
    }
    if(SettingsDialogOpen()) {   // 保存していない変更を、ファイルの値で上書きしないように
        ShowTip(Tr(@"設定画面を閉じてから読み直してください", @"Close the settings window to reload"));
        return;
    }
    AppSettings fresh;
    fresh.Load();
    g.app.settings = fresh;
    g_language = fresh.language;
    g.app.ApplySettings();
    [g.view applyFont];
    UpdateTitle();
    ShowTip(Tr(@"設定を読み直しました", @"Settings reloaded"));
    [g.view wake];
}
- (void)openSettingsFile:(id)sender {
    if(!AppSettings::useFile) return;
    g.app.settings.Save();   // まだ無ければ、いまの値で作る
    NSArray* dirs = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    NSString* path = AppSettings::filePath.empty()
        ? [dirs[0] stringByAppendingPathComponent:@"ahrt/settings.ini"] : ToNS(AppSettings::filePath);
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]];
}
- (void)biggerFont:(id)sender { [self adjustFontBy:+1]; }
- (void)smallerFont:(id)sender { [self adjustFontBy:-1]; }
- (void)adjustFontBy:(int)delta {
    AppSettings& s = g.app.settings;
    s.fontSize += delta;
    s.Clamp();
    [g.view applyFont];
    ShowTip([NSString stringWithFormat:Tr(@"文字の大きさ %dpx", @"Font size %dpx"), s.fontSize]);
    RefreshSettingsDialog();
}
- (void)showSettings:(id)sender {
    SettingsDialogHooks hooks;
    hooks.changed = [] {
        const bool languageChanged = g_language != g.app.settings.language;
        g_language = g.app.settings.language;
        g.app.ApplySettings();
        [g.view applyFont];
        UpdateTitle();
        if(languageChanged) BuildMenu();
        g.app.NeedsDraw();
        [g.view wake];
    };
    hooks.resetTerminal = [] {
        g.app.ResetTerminal();
        [g.view wake];
    };
    hooks.titleFormatChanged = [] { UpdateTitle(); };
    hooks.currentSize = [](int& columns, int& rows) {
        columns = g.app.screen.Columns();
        rows = g.app.screen.Rows();
    };
    OpenSettingsDialog(&g.app.settings, hooks);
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
    [window addItemWithTitle:Tr(@"閉じる", @"Close") action:@selector(performClose:) keyEquivalent:@"w"];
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
    App& app = g.app;
    const double step = 1.0 / g.exportFps;
    int after = 0;
    for(;;) {
        @autoreleasepool {
            if(g.exportPreroll > 0) {
                --g.exportPreroll;
                app.Frame(true);
                app.AdvanceVirtualClock(step);
                continue;
            }
            char name[32];
            snprintf(name, sizeof(name), "/frame%05d.png", g.exportFrame);
            g.renderer.RequestFramePng(g.exportDir + name);
            app.Frame(true);
            if(!g.renderer.LastFrameSaved()) {
                fprintf(stderr, "ahrt: could not save a frame: %s%s\n", g.exportDir.c_str(), name);
                return 1;
            }
            ++g.exportFrame;
            if(g.exportFrame % g.exportFps == 0) fprintf(stderr, "\rahrt: %d / %d frames", g.exportFrame, g.exportTotal);
            if(g.playLength >= 0 ? g.exportFrame >= g.exportTotal : (app.PlaybackEnded() && ++after > g.exportFps)) {
                WriteMp4Script(g.exportDir, g.exportFps);
                fprintf(stderr, "\rahrt: exported %d frames (%d fps) to %s\n"
                                "      run make-mp4.sh there to make out.mp4 (needs ffmpeg)\n",
                        g.exportFrame, g.exportFps, g.exportDir.c_str());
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

// LANG が無いときに子へ渡す値(macOS の優先する言語から)
static std::string DefaultLang() {
    NSString* first = NSLocale.preferredLanguages.firstObject;
    if(first && [first hasPrefix:@"ja"]) return "ja_JP.UTF-8";
    return "en_US.UTF-8";
}

static void Fail(NSString* message) {
    if(!g.exportDir.empty() || !NSApp) {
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
        App& app = g.app;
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
            else if(a == "--record") g.recordPath = AbsolutePath(next());
            else if(a == "--play") g.playPath = AbsolutePath(next());
            else if(a == "--export") g.exportDir = AbsolutePath(next());
            else if(a == "--capture-dir") g.captureDir = AbsolutePath(next());
            else if(a == "--capture-at") {   // 秒をコンマで区切って(--play と使う。調べる・比べるため)
                std::string list = next();
                for(size_t k = 0; k <= list.size();) {
                    size_t comma = list.find(',', k);
                    if(comma == std::string::npos) comma = list.size();
                    double t = ParseTimeArg(list.substr(k, comma - k));
                    if(t >= 0) g.captureAt.push_back(t);
                    k = comma + 1;
                }
                std::sort(g.captureAt.begin(), g.captureAt.end());
            }
            else if(a == "--fps") g.exportFps = std::clamp(atoi(next().c_str()), 1, 240);
            else if(a == "--ss" || a == "-ss") g.playStart = std::max(0.0, ParseTimeArg(next()));
            else if(a == "--t" || a == "-t") g.playLength = ParseTimeArg(next());
            else if(a.rfind("-psn_", 0) == 0) continue;   // Finder から起動したときの引数
            else break;
        }
        for(std::string rest; i < argc; ++i) {
            if(!g.shellOverride.empty()) g.shellOverride += L' ';
            Utf8Decoder d;
            std::vector<char32_t> cps;
            d.Feed(argv[i], cps);
            g.shellOverride.append(cps.begin(), cps.end());
        }
        app.settings.Load();
        g_language = app.settings.language;

        if(!g.exportDir.empty()) {
            if(g.playPath.empty()) {
                fprintf(stderr, "ahrt: use --export together with --play <recording>\n");
                return 1;
            }
            [NSFileManager.defaultManager createDirectoryAtPath:[NSString stringWithUTF8String:g.exportDir.c_str()]
                                    withIntermediateDirectories:YES attributes:nil error:nil];
        }
        if(!g.playPath.empty()) {
            std::string text, error;
            bool ok = false;
            if(FILE* in = fopen(g.playPath.c_str(), "rb")) {
                char buf[65536];
                for(size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
                fclose(in);
                ok = ParseCast(text, g.playCast, error);
            } else {
                error = "cannot open the file";
            }
            if(!ok) {
                fprintf(stderr, "ahrt: could not play the recording: %s: %s\n", g.playPath.c_str(), error.c_str());
                return 1;
            }
        }

        g.scale = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 2.0;
        app.cell = CellFromSettings(g.scale);
        app.screen.Resize(app.settings.columns, app.settings.rows);

        // 書き出し: 窓を出さずに描く
        if(!g.exportDir.empty()) {
            if(!g.renderer.Init(nil, app.cell, app.settings.columns * app.cell.width,
                                app.settings.rows * app.cell.height)) {
                fprintf(stderr, "ahrt: could not initialize Metal\n");
                return 1;
            }
            g.renderer.exportMode = true;
            app.display = &g.renderer;
            app.fitGrid = [](int columns, int rows) {
                g.renderer.Resize(columns * g.app.cell.width, rows * g.app.cell.height);
            };
            app.Start();
            app.UseVirtualClock();
            const Cast& c = g.playCast;
            double frames = g.playLength >= 0 ? std::max(1.0, std::ceil(g.playLength * g.exportFps))
                                              : std::ceil(std::max(0.0, c.Length() - g.playStart) * g.exportFps) + 1 + g.exportFps;
            g.exportTotal = (int)std::min(frames, 2e9);
            app.StartPlayback(std::move(g.playCast));
            double preroll = std::min(g.playStart, 2.0);
            app.SeekPlayback(g.playStart - preroll);
            g.exportPreroll = (int)std::lround(preroll * g.exportFps);
            if(g.playLength >= 0) app.SetPlaybackEnd(g.playStart + g.playLength);
            app.ApplySettings();
            return RunExport();
        }

        // 文字キーの長押しで、アクセント付き文字の候補を出さず、キーをくり返す(端末ではくり返しが要る)
        [NSUserDefaults.standardUserDefaults registerDefaults:@{@"ApplePressAndHoldEnabled": @NO}];
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        AppDelegate* delegate = [AppDelegate new];
        NSApp.delegate = delegate;
        BuildMenu();

        const double s = g.scale;
        NSRect content = NSMakeRect(0, 0, app.settings.columns * app.cell.width / s, app.settings.rows * app.cell.height / s);
        NSWindow* window = [[NSWindow alloc] initWithContentRect:content
                                                       styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                                 NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                         backing:NSBackingStoreBuffered defer:NO];
        window.title = @"AHRT";
        window.delegate = delegate;
        window.tabbingMode = NSWindowTabbingModeDisallowed;
        window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
        window.backgroundColor = [NSColor colorWithSRGBRed:RedOf(kDefaultBg) / 255.0 green:GreenOf(kDefaultBg) / 255.0
                                                      blue:BlueOf(kDefaultBg) / 255.0 alpha:1];
        g.window = window;
        TerminalView* view = [[TerminalView alloc] initWithFrame:content];
        g.view = view;
        window.contentView = view;
        [window center];
        if(window.backingScaleFactor != s) {   // 主の画面とは拡大率の違う画面に出た
            g.scale = window.backingScaleFactor;
            app.cell = CellFromSettings(g.scale);
        }
        const double ws = g.scale;
        if(!g.renderer.Init((CAMetalLayer*)view.layer, app.cell, (int)std::lround(content.size.width * ws),
                            (int)std::lround(content.size.height * ws))) {
            Fail(Tr(@"Metal を初期化できませんでした。", @"Could not initialize Metal."));
            return 1;
        }
        app.display = &g.renderer;
        app.pty = g.playPath.empty() ? &g.pty : nullptr;
        if(app.pty) app.screen.SetWidthRule(app.pty->Widths());
        app.invalidate = [] { [g.view wake]; };
        app.slowKeyHeld = [](SlowKey key) {
            NSEventModifierFlags f = NSEvent.modifierFlags;
            // 左右の Ctrl(NX_DEVICELCTLKEYMASK / NX_DEVICERCTLKEYMASK)
            if(key == SlowKey::RightCtrl) return (f & 0x2000) != 0;
            if(key == SlowKey::LeftCtrl) return (f & 0x0001) != 0;
            return false;
        };
        app.anyKeyHeld = [] { return (bool)[g.view anyKeyHeld]; };
        app.setClipboard = [](const std::wstring& text) {
            [NSPasteboard.generalPasteboard clearContents];
            [NSPasteboard.generalPasteboard setString:ToNS(text) forType:NSPasteboardTypeString];
            ShowTip([NSString stringWithFormat:Tr(@"アプリがクリップボードにコピーしました(%zu 文字)",
                                                  @"App copied to the clipboard (%zu characters)"), text.size()]);
        };
        app.titleChanged = [] { UpdateTitle(); };
        app.Start();
        [view fitGridColumns:app.settings.columns rows:app.settings.rows];
        if(!g.playPath.empty()) {
            app.fitGrid = [](int columns, int rows) { [g.view fitGridColumns:columns rows:rows]; };
            app.playbackChanged = [] { UpdateTitle(); };
            app.StartPlayback(std::move(g.playCast));
            app.SeekPlayback(g.playStart);
            if(g.playLength >= 0) app.SetPlaybackEnd(g.playStart + g.playLength);
        } else {
            const std::wstring& shell = g.shellOverride.empty() ? app.settings.shell : g.shellOverride;
            const CellMetrics& cell = app.cell;
            bool ok = g.pty.Start(app.screen.Columns(), app.screen.Rows(), app.screen.Columns() * cell.width,
                                  app.screen.Rows() * cell.height, ToUtf8String(shell), DefaultLang(),
                                  [](std::string bytes) {
                                      g.app.OnOutput(bytes);
                                      [g.view wake];
                                  },
                                  [] {
                                      g.closeConfirmed = true;
                                      [g.window close];
                                  });
            if(!ok) {
                Fail([NSString stringWithFormat:Tr(@"シェルを起動できませんでした。\n\n%@\n\nコマンドを確かめてください(設定ファイルの shell、または起動時の引数)。",
                                                   @"Could not start the shell.\n\n%@\n\nCheck the command (shell in the settings file, or the command-line argument)."),
                                                ToNS(shell)]);
                if(g.shellOverride.empty()) {   // 設定のシェルが悪いと二度と起動できなくなるので、次回は既定に戻す
                    app.settings.shell = AppSettings::DefaultShell();
                    app.settings.Save();
                }
                return 1;
            }
        }
        app.ApplySettings();
        if(!g.recordPath.empty()) StartRecording(g.recordPath);
        g.renderer.captured = [](bool ok, const std::string& summary) {
            NSString* text = [NSString stringWithUTF8String:summary.c_str()];
            ShowTip([NSString stringWithFormat:@"%@%@", ok ? Tr(@"保存しました: ", @"Saved: ")
                                                         : Tr(@"保存できませんでした: ", @"Could not save: "), text]);
            if(!g.captureAt.empty()) {   // --capture-at: 標準エラーにも書き、最後のを保存したら終える
                fprintf(stderr, "ahrt: %s %s\n", ok ? "saved" : "could not save", summary.c_str());
                if(g.captureNext >= g.captureAt.size()) [NSApp terminate:nil];
            }
        };
        RefreshHdr();
        g.renderer.ShowHdrBadge();   // 起動したときも、HDR か SDR かを数秒出す
        UpdateTitle();
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:view];
        [NSApp activateIgnoringOtherApps:YES];
        [view wake];
        [NSApp run];
    }
    return 0;
}

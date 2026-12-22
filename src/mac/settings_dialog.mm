// SPDX-License-Identifier: Apache-2.0
// settings_dialog.mm — 設定画面(settings_dialog.h)。AppKit のコントロールをコードで並べる
#import <Cocoa/Cocoa.h>
#include "settings_dialog.h"
#include "lang.h"
#include "../version.h"
#include <vector>

namespace {

NSString* ToNS(const std::wstring& s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding];
}
std::wstring FromNS(NSString* s) {
    std::wstring out;
    if(!s) return out;
    NSData* data = [s dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
    out.assign((const wchar_t*)data.bytes, data.length / sizeof(wchar_t));
    return out;
}

// つまみの行(win32/settings_dialog.cpp の kTrackRows と同じ)
struct TrackRow {
    NSString* label;
    NSString* labelEn;
    int AppSettings::*value;
    int min, max;
    int step;   // 刻み。値はこの倍数にそろえる
    int tick;   // 目盛りの間隔
    NSString* unit;
};
constexpr int kBright = AppSettings::kBrightnessStep, kSpeed = AppSettings::kSpeedStep;
const TrackRow kTrackRows[] = {
    {@"文字の大きさ", @"Font size", &AppSettings::fontSize, AppSettings::kFontSizeMin, AppSettings::kFontSizeMax, 1, 2, @"px"},
    {@"行間", @"Line spacing", &AppSettings::lineGap, AppSettings::kLineGapMin, AppSettings::kLineGapMax, 1, 1, @"px"},
    {@"画面の明るさ", @"Screen brightness", &AppSettings::toneBrightness, AppSettings::kToneMin, AppSettings::kToneMax, AppSettings::kToneStep, 20, @"%"},
    {@"カーソルの明るさ", @"Cursor brightness", &AppSettings::cursorBrightness, AppSettings::kCursorMin, AppSettings::kCursorMax, kBright, kBright, @"%"},
    {@"花火の明るさ", @"Spark brightness", &AppSettings::sparkBrightness, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, 10, 50, @"%"},
    {@"花火の白い玉の明るさ", @"Flash brightness", &AppSettings::sparkFlash, AppSettings::kSparkFlashMin, AppSettings::kSparkFlashMax, kBright, kBright, @"%"},
    {@"フレアの強さ", @"Flare strength", &AppSettings::flareStrength, AppSettings::kFlareMin, AppSettings::kFlareMax, kBright, kBright, @"%"},
    {@"色と明るさの変化", @"Color and light", &AppSettings::appearStrength, AppSettings::kAppearMin, AppSettings::kAppearMax, AppSettings::kAppearStep, AppSettings::kAppearStep, @"%"},
    {@"明るい時に暗く", @"Darken when bright", &AppSettings::exposureStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, @"%"},
    {@"暗い時に明るく", @"Brighten when dark", &AppSettings::brightenStrength, AppSettings::kExposureMin, AppSettings::kExposureMax, kBright, kBright, @"%"},
    {@"アニメーションの速さ", @"Animation speed", &AppSettings::animationSpeed, AppSettings::kSpeedMin, AppSettings::kSpeedMax, kSpeed, kSpeed, @"%"},
    {@"キーを押している間の速さ", @"Speed while key is held", &AppSettings::slowSpeed, AppSettings::kSlowMin, AppSettings::kSlowMax, kSpeed, kSpeed, @"%"},
};
constexpr int kRowCount = (int)(sizeof(kTrackRows) / sizeof(kTrackRows[0]));
constexpr int kSparkRow = 4, kSparkFlashRow = 5, kFlareRow = 6, kAppearRow = 7, kAdaptRow = 8, kAnimationRow = 10,
              kSlowSpeedRow = 11;

int Snap(const TrackRow& r, int v) {
    int snapped = (v + r.step / 2) / r.step * r.step;
    return std::clamp(snapped, r.min, r.max);
}

// チェックボックス(タグで、どの設定かを表す)
enum Check : NSInteger {
    kAnyKeySlow = 1, kEnterSlow, kHScroll, kTypedRainbow, kSparks, kFlare, kAppear, kLinearLight, kModifyOtherKeys,
    kClipboardWrite,
};
bool AppSettings::*CheckField(NSInteger tag) {
    switch(tag) {
    case kAnyKeySlow: return &AppSettings::anyKeySlow;
    case kEnterSlow: return &AppSettings::enterSlow;
    case kHScroll: return &AppSettings::horizontalScroll;
    case kTypedRainbow: return &AppSettings::typedRainbow;
    case kSparks: return &AppSettings::sparksEnabled;
    case kFlare: return &AppSettings::flareEnabled;
    case kAppear: return &AppSettings::appearEnabled;
    case kLinearLight: return &AppSettings::linearLight;
    case kModifyOtherKeys: return &AppSettings::modifyOtherKeys;
    default: return &AppSettings::clipboardWrite;
    }
}

// 入っているフォントのファミリー名: 等幅と、日本語(「あ」と「漢」を持つ)
void ListFonts(std::vector<NSString*>& mono, std::vector<NSString*>& japanese) {
    NSFontManager* fm = NSFontManager.sharedFontManager;
    for(NSString* family in [fm.availableFontFamilies sortedArrayUsingSelector:@selector(caseInsensitiveCompare:)]) {
        if([family hasPrefix:@"."]) continue;
        NSFont* font = [NSFont fontWithName:family size:12];
        if(!font) {
            NSArray* members = [fm availableMembersOfFontFamily:family];
            if(members.count) font = [NSFont fontWithName:members[0][0] size:12];
        }
        if(!font) continue;
        if(font.isFixedPitch || ([fm traitsOfFont:font] & NSFixedPitchFontMask)) mono.push_back(family);
        NSCharacterSet* set = font.coveredCharacterSet;
        if([set characterIsMember:0x3042] && [set characterIsMember:0x6F22]) japanese.push_back(family);
    }
}

}  // namespace

bool ConfirmResetTerminal() {
    NSAlert* alert = [NSAlert new];
    alert.messageText = Tr(@"端末をリセットしますか?", @"Reset the terminal?");
    alert.informativeText = Tr(@"画面とスクロールバッファを消し、色やモードを初期状態に戻します。",
                               @"Clears the screen and scrollback, and resets colors and modes.");
    [alert addButtonWithTitle:Tr(@"リセット", @"Reset")];
    [alert addButtonWithTitle:Tr(@"キャンセル", @"Cancel")];
    return [alert runModal] == NSAlertFirstButtonReturn;
}

@interface SettingsController : NSObject <NSWindowDelegate, NSTextFieldDelegate, NSComboBoxDelegate>
@property(nonatomic, strong) NSWindow* window;
- (instancetype)initWithSettings:(AppSettings*)settings hooks:(SettingsDialogHooks)hooks;
- (void)sync;
@end

@implementation SettingsController {
    AppSettings* _settings;
    SettingsDialogHooks _hooks;
    AppSettings _saved;           // ファイルに保存されている設定(これと違えば「保存」を押せる)
    bool _syncing;
    NSInteger _page;
    NSSlider* _sliders[kRowCount];
    NSTextField* _values[kRowCount];
    NSMutableArray<NSButton*>* _checks;
    NSPopUpButton *_font, *_wideFont, *_bold, *_slowKey, *_language;
    NSComboBox* _shell;
    NSTextField *_titleSet, *_titleUnset, *_columns, *_rows;
    NSStepper *_columnsStep, *_rowsStep;
    NSButton* _save;
    NSTabView* _tabs;
}

- (instancetype)initWithSettings:(AppSettings*)settings hooks:(SettingsDialogHooks)hooks {
    if((self = [super init])) {
        _settings = settings;
        _hooks = hooks;
        if(AppSettings::useFile) {
            _saved.Load();
        } else {
            _saved = *settings;
        }
        [self build];
    }
    return self;
}

// ---- 部品 ------------------------------------------------------------------------
- (NSTextField*)label:(NSString*)text {
    NSTextField* t = [NSTextField labelWithString:text];
    t.lineBreakMode = NSLineBreakByWordWrapping;
    return t;
}
- (NSButton*)check:(NSString*)title tag:(Check)tag {
    NSButton* b = [NSButton checkboxWithTitle:title target:self action:@selector(checkChanged:)];
    b.tag = tag;
    [_checks addObject:b];
    return b;
}
- (NSPopUpButton*)popup:(NSArray<NSString*>*)items action:(SEL)action {
    NSPopUpButton* p = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [p addItemsWithTitles:items];
    p.target = self;
    p.action = action;
    return p;
}
- (NSArray<NSView*>*)trackRow:(int)i {
    const TrackRow& r = kTrackRows[i];
    NSSlider* s = [NSSlider sliderWithValue:r.min minValue:r.min maxValue:r.max target:self
                                     action:@selector(sliderChanged:)];
    s.tag = i;
    s.numberOfTickMarks = (r.max - r.min) / r.tick + 1;
    s.allowsTickMarkValuesOnly = NO;
    s.continuous = YES;
    [s.widthAnchor constraintGreaterThanOrEqualToConstant:260].active = YES;
    _sliders[i] = s;
    NSTextField* v = [NSTextField labelWithString:@""];
    v.alignment = NSTextAlignmentRight;
    v.font = [NSFont monospacedDigitSystemFontOfSize:NSFont.systemFontSize weight:NSFontWeightRegular];
    [v.widthAnchor constraintEqualToConstant:56].active = YES;
    _values[i] = v;
    return @[[self label:UseEnglish() ? r.labelEn : r.label], s, v];
}
// 横いっぱいの 1 つの部品の行
- (void)addWide:(NSView*)view to:(NSGridView*)grid {
    NSGridRow* row = [grid addRowWithViews:@[[NSGridCell emptyContentView], view]];
    [row mergeCellsInRange:NSMakeRange(1, grid.numberOfColumns - 1)];
    [grid cellForView:view].xPlacement = NSGridCellPlacementLeading;
}
- (NSGridView*)grid {
    NSGridView* g = [NSGridView gridViewWithNumberOfColumns:3 rows:0];
    g.rowSpacing = 8;
    g.columnSpacing = 10;
    g.translatesAutoresizingMaskIntoConstraints = NO;
    return g;
}
- (void)addSection:(NSString*)title to:(NSGridView*)grid {
    NSTextField* t = [self label:title];
    t.font = [NSFont boldSystemFontOfSize:NSFont.systemFontSize];
    NSGridRow* row = [grid addRowWithViews:@[t]];
    [row mergeCellsInRange:NSMakeRange(0, grid.numberOfColumns)];
    [grid cellForView:t].xPlacement = NSGridCellPlacementLeading;
    row.topPadding = 8;
}
- (NSView*)page:(NSGridView*)grid {
    NSView* v = [NSView new];
    [v addSubview:grid];
    [NSLayoutConstraint activateConstraints:@[
        [grid.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:16],
        [grid.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-16],
        [grid.topAnchor constraintEqualToAnchor:v.topAnchor constant:12],
        [grid.bottomAnchor constraintLessThanOrEqualToAnchor:v.bottomAnchor constant:-12],
    ]];
    return v;
}

// ---- 画面を作る(言語を変えたら作り直す) --------------------------------------------------
- (void)build {
    _checks = [NSMutableArray new];

    // 1 枚目「端末」
    NSGridView* term = [self grid];
    std::vector<NSString*> mono, japanese;
    ListFonts(mono, japanese);
    NSMutableArray* monoNames = [NSMutableArray new];
    for(NSString* n : mono) [monoNames addObject:n];
    NSMutableArray* japaneseNames = [NSMutableArray new];
    for(NSString* n : japanese) [japaneseNames addObject:n];
    _language = [self popup:@[Tr(@"自動(macOS の言語)", @"Auto (macOS language)"), @"日本語", @"English"]
                     action:@selector(languageChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"言語 (Language)", @"Language (言語)")], _language, [NSGridCell emptyContentView]]];
    _font = [self popup:monoNames action:@selector(fontChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"半角フォント(等幅)", @"Font (monospace)")], _font, [NSGridCell emptyContentView]]];
    _wideFont = [self popup:japaneseNames action:@selector(fontChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"全角フォント(日本語)", @"Wide font (Japanese)")], _wideFont,
                            [NSGridCell emptyContentView]]];
    [term addRowWithViews:[self trackRow:0]];
    [term addRowWithViews:[self trackRow:1]];
    _bold = [self popup:@[Tr(@"光(背景との明るさの差を強める。暗い文字は黒くにじむ)", @"Light (more contrast; dark text bleeds darkness)"),
                          Tr(@"太い字(フォントの太字)", @"Heavy (bold font)"),
                          Tr(@"明るい色(基本の8色だけ)", @"Bright (basic 8 colors only)")]
                 action:@selector(boldChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"太字の表し方", @"Bold text")], _bold, [NSGridCell emptyContentView]]];
    [self addWide:[self check:Tr(@"C-M-% や C-; のように従来の形で表せないキーを、modifyOtherKeys の形で送る(emacs 用)",
                                 @"Send keys with no traditional encoding (C-M-%, C-;) as modifyOtherKeys (for emacs)")
                          tag:kModifyOtherKeys] to:term];
    [self addWide:[self check:Tr(@"アプリがクリップボードに書くのを許す(OSC 52。読み出しは許さない)",
                                 @"Let apps write to the clipboard (OSC 52; reading is never allowed)")
                          tag:kClipboardWrite] to:term];
    _shell = [NSComboBox new];
    _shell.delegate = self;
    _shell.completes = NO;
    NSString* shells = [NSString stringWithContentsOfFile:@"/etc/shells" encoding:NSUTF8StringEncoding error:nil];
    for(NSString* line in [shells componentsSeparatedByString:@"\n"])
        if([line hasPrefix:@"/"]) [_shell addItemWithObjectValue:line];
    for(NSString* extra in @[@"/opt/homebrew/bin/fish", @"/opt/homebrew/bin/bash", @"/opt/homebrew/bin/zsh"])
        if([NSFileManager.defaultManager isExecutableFileAtPath:extra]) [_shell addItemWithObjectValue:extra];
    [term addRowWithViews:@[[self label:Tr(@"起動するシェル", @"Shell")], _shell, [NSGridCell emptyContentView]]];
    [self addWide:[self label:Tr(@"(次に起動したときから。一覧から選ぶか、コマンドを書く)",
                                 @"(from the next launch; pick one or type a command)")] to:term];
    _titleSet = [NSTextField textFieldWithString:@""];
    _titleSet.delegate = self;
    _titleUnset = [NSTextField textFieldWithString:@""];
    _titleUnset.delegate = self;
    [term addRowWithViews:@[[self label:Tr(@"タイトル(設定されたとき)", @"Title (when set)")], _titleSet,
                            [NSGridCell emptyContentView]]];
    [term addRowWithViews:@[[self label:Tr(@"タイトル(設定されていないとき)", @"Title (when not set)")], _titleUnset,
                            [NSGridCell emptyContentView]]];
    [self addWide:[self label:Tr(@"( {title}: アプリが設定した文字列, {size}: 桁数×行数, {app}: AHRT, {hdr}: HDR 状態 )",
                                 @"( {title}: text set by the app, {size}: cols×rows, {app}: AHRT, {hdr}: HDR state )")]
               to:term];
    {
        auto number = [&](NSTextField* __strong& field, NSStepper* __strong& step, int min, int max) {
            field = [NSTextField textFieldWithString:@""];
            field.delegate = self;
            field.alignment = NSTextAlignmentRight;
            NSNumberFormatter* f = [NSNumberFormatter new];
            f.minimum = @(min);
            f.maximum = @(max);
            f.allowsFloats = NO;
            field.formatter = f;
            [field.widthAnchor constraintEqualToConstant:56].active = YES;
            step = [NSStepper new];
            step.minValue = min;
            step.maxValue = max;
            step.target = self;
            step.action = @selector(stepperChanged:);
        };
        number(_columns, _columnsStep, AppSettings::kColumnsMin, AppSettings::kColumnsMax);
        number(_rows, _rowsStep, AppSettings::kRowsMin, AppSettings::kRowsMax);
        NSButton* current = [NSButton buttonWithTitle:Tr(@"いまの大きさ", @"Current size") target:self
                                               action:@selector(currentSize:)];
        NSStackView* size = [NSStackView stackViewWithViews:@[_columns, _columnsStep, [self label:Tr(@"桁 ×", @"cols ×")],
                                                              _rows, _rowsStep, [self label:Tr(@"行", @"rows")], current]];
        size.spacing = 4;
        [term addRowWithViews:@[[self label:Tr(@"起動したときの大きさ", @"Size at startup")], size,
                                [NSGridCell emptyContentView]]];
    }
    NSTextField* version = [self label:@"AHRT " AHRT_VERSION_STRING];
    version.textColor = NSColor.secondaryLabelColor;
    NSGridRow* versionRow = [term addRowWithViews:@[version]];
    [versionRow mergeCellsInRange:NSMakeRange(0, 3)];
    versionRow.topPadding = 12;
    [term cellForView:version].xPlacement = NSGridCellPlacementCenter;
    [term columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;

    // 2 枚目「光とアニメーション」
    NSGridView* light = [self grid];
    [self addSection:Tr(@"光と花火", @"Light and sparks") to:light];
    [light addRowWithViews:[self trackRow:2]];
    [light addRowWithViews:[self trackRow:3]];
    [self addWide:[self check:Tr(@"光をリニア(光の量)で計算する(外すと 0.2.0 までの描き方)",
                                 @"Compute light linearly (untick for the 0.2.0 look)") tag:kLinearLight] to:light];
    [self addWide:[self check:Tr(@"花火", @"Sparks") tag:kSparks] to:light];
    [light addRowWithViews:[self trackRow:kSparkRow]];
    [light addRowWithViews:[self trackRow:kSparkFlashRow]];
    [self addWide:[self check:Tr(@"レンズフレア", @"Lens flare") tag:kFlare] to:light];
    [light addRowWithViews:[self trackRow:kFlareRow]];
    [self addWide:[self check:Tr(@"文字出現効果", @"New text effect") tag:kAppear] to:light];
    [self addWide:[self check:Tr(@"打った文字を虹色にする(外すとキーワードだけ)", @"Rainbow on typed text (untick: keywords only)")
                          tag:kTypedRainbow] to:light];
    [light addRowWithViews:[self trackRow:kAppearRow]];
    [self addWide:[self label:Tr(@"目の慣れ", @"Eye adaptation")] to:light];
    [light addRowWithViews:[self trackRow:kAdaptRow]];
    [light addRowWithViews:[self trackRow:kAdaptRow + 1]];
    [self addSection:Tr(@"アニメーション", @"Animation") to:light];
    [light addRowWithViews:[self trackRow:kAnimationRow]];
    _slowKey = [self popup:@[Tr(@"右 Control", @"Right Control"), Tr(@"左 Control", @"Left Control"),
                             Tr(@"なし(ゆっくりにしない)", @"None (no slow motion)")] action:@selector(slowKeyChanged:)];
    [light addRowWithViews:@[[self label:Tr(@"ゆっくりにするキー", @"Slow-motion key")], _slowKey, [NSGridCell emptyContentView]]];
    [light addRowWithViews:[self trackRow:kSlowSpeedRow]];
    [self addWide:[self check:Tr(@"どのキーでも、押している間はゆっくり(1/2 の速さ)", @"Any key: slow motion while held (1/2 speed)")
                          tag:kAnyKeySlow] to:light];
    [self addWide:[self check:Tr(@"Enter を押した直後の 1/15 秒はゆっくり(1/10 の速さ)", @"Slow motion for 1/15 s after Enter (1/10 speed)")
                          tag:kEnterSlow] to:light];
    [self addWide:[self check:Tr(@"横スクロールもスライド表示する(書き直しから推定。Csvi など)",
                                 @"Slide horizontal scrolling too (guessed from redraws, e.g. Csvi)") tag:kHScroll] to:light];
    [light columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;

    _tabs = [NSTabView new];
    _tabs.translatesAutoresizingMaskIntoConstraints = NO;
    NSTabViewItem* a = [[NSTabViewItem alloc] initWithIdentifier:@"terminal"];
    a.label = Tr(@"端末", @"Terminal");
    a.view = [self page:term];
    NSTabViewItem* b = [[NSTabViewItem alloc] initWithIdentifier:@"light"];
    b.label = Tr(@"光とアニメーション", @"Light and animation");
    b.view = [self page:light];
    [_tabs addTabViewItem:a];
    [_tabs addTabViewItem:b];
    [_tabs selectTabViewItemAtIndex:_page];

    NSButton* reset = [NSButton buttonWithTitle:Tr(@"端末のリセット…", @"Reset terminal…") target:self action:@selector(resetTerminal:)];
    NSButton* defaults = [NSButton buttonWithTitle:Tr(@"既定に戻す", @"Defaults") target:self action:@selector(defaults:)];
    _save = [NSButton buttonWithTitle:Tr(@"保存", @"Save") target:self action:@selector(save:)];
    NSButton* close = [NSButton buttonWithTitle:Tr(@"閉じる", @"Close") target:self action:@selector(close:)];
    close.keyEquivalent = @"\r";
    NSView* spacer = [NSView new];
    [spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView* buttons = [NSStackView stackViewWithViews:@[reset, spacer, defaults, _save, close]];
    buttons.translatesAutoresizingMaskIntoConstraints = NO;

    NSView* content = [NSView new];
    [content addSubview:_tabs];
    [content addSubview:buttons];
    [NSLayoutConstraint activateConstraints:@[
        [_tabs.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:12],
        [_tabs.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-12],
        [_tabs.topAnchor constraintEqualToAnchor:content.topAnchor constant:12],
        [buttons.topAnchor constraintEqualToAnchor:_tabs.bottomAnchor constant:12],
        [buttons.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:18],
        [buttons.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-18],
        [buttons.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-16],
    ]];
    if(!self.window) {
        self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 700)
                                                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                    backing:NSBackingStoreBuffered defer:NO];
        self.window.releasedWhenClosed = NO;
        self.window.delegate = self;
        [self.window center];
    }
    self.window.contentView = content;
    [self sync];
}

// ---- 画面の値を、いまの設定に合わせる ----------------------------------------------------------
- (void)selectFont:(NSPopUpButton*)popup name:(const std::wstring&)name {
    NSString* n = ToNS(name);
    if(![popup itemWithTitle:n]) [popup addItemWithTitle:n];   // 一覧に無い(入っていない)名前も、そのまま出す
    [popup selectItemWithTitle:n];
}

- (void)sync {
    _syncing = true;
    AppSettings& s = *_settings;
    [self selectFont:_font name:s.fontName];
    [self selectFont:_wideFont name:s.wideFontName];
    for(int i = 0; i < kRowCount; ++i) {
        int& value = s.*kTrackRows[i].value;
        value = Snap(kTrackRows[i], value);
        _sliders[i].intValue = value;
        _values[i].stringValue = [NSString stringWithFormat:@"%d%@", value, kTrackRows[i].unit];
    }
    for(NSButton* b in _checks) b.state = (s.*CheckField(b.tag)) ? NSControlStateValueOn : NSControlStateValueOff;
    [_slowKey selectItemAtIndex:(NSInteger)s.slowKey];
    [_bold selectItemAtIndex:(NSInteger)s.boldStyle];
    [_language selectItemAtIndex:s.language];
    _shell.stringValue = ToNS(s.shell);
    _titleSet.stringValue = ToNS(s.titleFormat);
    _titleUnset.stringValue = ToNS(s.titleFormatEmpty);
    _columns.intValue = s.columns;
    _rows.intValue = s.rows;
    _columnsStep.intValue = s.columns;
    _rowsStep.intValue = s.rows;
    // 効果を切っているときは、その強さのつまみを使えなくする
    _sliders[kSparkRow].enabled = _sliders[kSparkFlashRow].enabled = s.sparksEnabled;
    _sliders[kFlareRow].enabled = s.flareEnabled;
    _sliders[kAppearRow].enabled = s.appearEnabled;
    _sliders[kSlowSpeedRow].enabled = s.slowKey != SlowKey::None;
    for(NSButton* b in _checks)
        if(b.tag == kTypedRainbow) b.enabled = s.appearEnabled;
    _syncing = false;
    [self updateSaveState];
}

- (void)updateSaveState {
    const bool unsaved = !(*_settings == _saved);
    _save.enabled = AppSettings::useFile && unsaved;
    if(!AppSettings::useFile)
        self.window.title = Tr(@"設定(既定の設定で起動中。変更は保存されず、この起動の間だけ有効)",
                               @"Settings (started with defaults: changes last until you quit)");
    else
        self.window.title = unsaved ? Tr(@"設定(未保存の変更があります。この起動の間だけ有効)",
                                         @"Settings (unsaved changes: they last until you quit)")
                                    : Tr(@"設定", @"Settings");
}

// 値が変わった: すぐに反映する
- (void)changed {
    _settings->Clamp();
    if(_hooks.changed) _hooks.changed();
    [self sync];
}

// ---- 出来事 ------------------------------------------------------------------------
- (void)sliderChanged:(NSSlider*)slider {
    const TrackRow& r = kTrackRows[slider.tag];
    int v = Snap(r, (int)std::lround(slider.doubleValue));
    slider.intValue = v;
    if(_settings->*r.value == v) return;
    _settings->*r.value = v;
    [self changed];
}
- (void)checkChanged:(NSButton*)b {
    _settings->*CheckField(b.tag) = b.state == NSControlStateValueOn;
    [self changed];
}
- (void)fontChanged:(NSPopUpButton*)p {
    std::wstring name = FromNS(p.titleOfSelectedItem);
    if(p == _font) _settings->fontName = name;
    else _settings->wideFontName = name;
    [self changed];
}
- (void)boldChanged:(NSPopUpButton*)p {
    _settings->boldStyle = (BoldStyle)p.indexOfSelectedItem;
    [self changed];
}
- (void)slowKeyChanged:(NSPopUpButton*)p {
    _settings->slowKey = (SlowKey)p.indexOfSelectedItem;
    [self changed];
}
- (void)languageChanged:(NSPopUpButton*)p {
    if(p.indexOfSelectedItem == _settings->language) return;
    _settings->language = (int)p.indexOfSelectedItem;
    g_language = _settings->language;
    if(_hooks.changed) _hooks.changed();
    _page = [_tabs indexOfTabViewItem:_tabs.selectedTabViewItem];
    dispatch_async(dispatch_get_main_queue(), ^{ [self build]; });   // その言葉で作り直す
}
- (void)stepperChanged:(NSStepper*)step {
    if(step == _columnsStep) _settings->columns = step.intValue;
    else _settings->rows = step.intValue;
    [self changed];
}
- (void)currentSize:(id)sender {
    if(_hooks.currentSize) _hooks.currentSize(_settings->columns, _settings->rows);
    [self changed];
}
- (void)controlTextDidChange:(NSNotification*)note {
    if(_syncing) return;
    id field = note.object;
    if(field == _titleSet || field == _titleUnset) {
        (field == _titleSet ? _settings->titleFormat : _settings->titleFormatEmpty) = FromNS([field stringValue]);
        if(_hooks.titleFormatChanged) _hooks.titleFormatChanged();
        [self updateSaveState];
    } else if(field == _shell) {
        _settings->shell = FromNS(_shell.stringValue);
        [self updateSaveState];
    } else if(field == _columns || field == _rows) {
        int v = [field intValue];
        if(v <= 0) return;
        (field == _columns ? _settings->columns : _settings->rows) = v;
        _settings->Clamp();
        _columnsStep.intValue = _settings->columns;
        _rowsStep.intValue = _settings->rows;
        [self updateSaveState];
    }
}
- (void)comboBoxSelectionDidChange:(NSNotification*)note {
    if(_syncing) return;
    NSString* value = [_shell itemObjectValueAtIndex:_shell.indexOfSelectedItem];
    _settings->shell = FromNS(value);
    [self updateSaveState];
}
- (void)controlTextDidEndEditing:(NSNotification*)note {
    if(_settings->shell.find_first_not_of(L" \t") == std::wstring::npos) {   // 空にしたら既定のシェルへ
        _settings->Clamp();
        [self sync];
    }
}
- (void)save:(id)sender {
    _settings->Save();
    _saved = *_settings;
    [self updateSaveState];
}
- (void)defaults:(id)sender {
    int language = _settings->language;
    std::wstring keywords = _settings->keywords;   // 手で書いた値で、画面に出していないので残す
    TuningValues tuning = _settings->tuning;        // [tuning] も画面に出していないので残す
    *_settings = AppSettings{};
    _settings->language = language;
    _settings->keywords = keywords;
    _settings->tuning = tuning;
    if(_hooks.titleFormatChanged) _hooks.titleFormatChanged();
    [self changed];
}
- (void)resetTerminal:(id)sender {
    if(ConfirmResetTerminal() && _hooks.resetTerminal) _hooks.resetTerminal();
}
- (void)close:(id)sender {
    [self.window performClose:nil];
}
@end

static SettingsController* g_controller = nil;

void OpenSettingsDialog(AppSettings* settings, SettingsDialogHooks hooks) {
    if(!g_controller) g_controller = [[SettingsController alloc] initWithSettings:settings hooks:hooks];
    [g_controller sync];
    [g_controller.window makeKeyAndOrderFront:nil];
}

void RefreshSettingsDialog() {
    if(g_controller && g_controller.window.visible) [g_controller sync];
}

bool SettingsDialogOpen() { return g_controller && g_controller.window.visible; }

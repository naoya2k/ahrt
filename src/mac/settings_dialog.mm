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
    kClipboardWrite, kYenAsBackslash, kLigatures, kConfirmClose, kBellShock,
};
bool AppSettings::*CheckField(NSInteger tag) {
    switch(tag) {
    case kAnyKeySlow: return &AppSettings::anyKeySlow;
    case kEnterSlow: return &AppSettings::enterSlow;
    case kHScroll: return &AppSettings::horizontalScroll;
    case kTypedRainbow: return &AppSettings::typedRainbow;
    case kSparks: return &AppSettings::sparksEnabled;
    case kFlare: return &AppSettings::flareEnabled;
    case kBellShock: return &AppSettings::bellShock;
    case kAppear: return &AppSettings::appearEnabled;
    case kLinearLight: return &AppSettings::linearLight;
    case kModifyOtherKeys: return &AppSettings::modifyOtherKeys;
    case kYenAsBackslash: return &AppSettings::yenAsBackslash;
    case kLigatures: return &AppSettings::ligatures;
    case kConfirmClose: return &AppSettings::confirmClose;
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

// 端末の上に出す確認。ダイアログは半透明なので、ライトの見た目のままだと、後ろの暗い端末が透けて
// 濁った灰色に暗い文字になり読みにくい。暗い端末に合わせて、ダークの見た目で出す
static NSAlert* TerminalAlert() {
    NSAlert* alert = [NSAlert new];
    alert.window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    return alert;
}

bool ConfirmResetTerminal() {
    NSAlert* alert = TerminalAlert();
    alert.messageText = Tr(@"端末をリセットしますか?", @"Reset the terminal?");
    alert.informativeText = Tr(@"画面とスクロールバッファを消し、色やモードを初期状態に戻します。",
                               @"Clears the screen and scrollback, and resets colors and modes.");
    [alert addButtonWithTitle:Tr(@"リセット", @"Reset")];
    [alert addButtonWithTitle:Tr(@"キャンセル", @"Cancel")];
    return [alert runModal] == NSAlertFirstButtonReturn;
}

bool ConfirmClose(NSString* programs) {
    NSAlert* alert = TerminalAlert();
    alert.messageText = Tr(@"AHRT を閉じますか?", @"Close AHRT?");
    alert.informativeText = [NSString stringWithFormat:Tr(@"実行中のプログラムがあります。閉じると終了します。\n\n%@",
                                                          @"These programs are still running and will be ended:\n\n%@"),
                                                       programs];
    [alert addButtonWithTitle:Tr(@"閉じる", @"Close")];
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
    NSPopUpButton *_font, *_wideFont, *_bold, *_slowKey, *_language, *_optionMeta;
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
// 説明の小さな灰色の字(折り返す)。部品の列にそろえて置く
- (void)addNote:(NSString*)text to:(NSGridView*)grid {
    NSTextField* t = [self label:text];
    t.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    t.textColor = NSColor.secondaryLabelColor;
    t.preferredMaxLayoutWidth = 420;
    [self addWide:t to:grid];
    [grid rowAtIndex:grid.numberOfRows - 1].topPadding = -4;
}
// 見出しを兼ねたチェックボックス(効果の入・切)。下の行がその効果の強さ
- (void)addSectionCheck:(NSString*)title tag:(Check)tag to:(NSGridView*)grid {
    NSButton* b = [self check:title tag:tag];
    b.font = [NSFont boldSystemFontOfSize:NSFont.systemFontSize];
    NSGridRow* row = [grid addRowWithViews:@[b]];
    [row mergeCellsInRange:NSMakeRange(0, grid.numberOfColumns)];
    [grid cellForView:b].xPlacement = NSGridCellPlacementLeading;
    row.topPadding = grid.numberOfRows > 1 ? 14 : 0;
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
    row.topPadding = grid.numberOfRows > 1 ? 14 : 0;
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

static constexpr CGFloat kLabelColumn = 190;   // 見出しの列の幅

// ---- 画面を作る(言語を変えたら作り直す) --------------------------------------------------
- (void)build {
    _checks = [NSMutableArray new];

    // 1 枚目「端末」: 表示(言語・フォント・文字の大きさ・太字)、動作(シェル・クリップボード・キー)、ウインドウ(大きさ・タイトル)
    NSGridView* term = [self grid];
    std::vector<NSString*> mono, japanese;
    ListFonts(mono, japanese);
    NSMutableArray* monoNames = [NSMutableArray new];
    for(NSString* n : mono) [monoNames addObject:n];
    NSMutableArray* japaneseNames = [NSMutableArray new];
    for(NSString* n : japanese) [japaneseNames addObject:n];
    NSView* none = [NSGridCell emptyContentView];
    [self addSection:Tr(@"表示", @"Display") to:term];
    _language = [self popup:@[Tr(@"自動(macOS の言語)", @"Auto (macOS language)"), @"日本語", @"English"]
                     action:@selector(languageChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"言語 (Language)", @"Language (言語)")], _language, none]];
    _font = [self popup:monoNames action:@selector(fontChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"半角フォント(等幅)", @"Font (monospace)")], _font, none]];
    _wideFont = [self popup:japaneseNames action:@selector(fontChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"全角フォント(日本語)", @"Wide font (Japanese)")], _wideFont, none]];
    [term addRowWithViews:[self trackRow:0]];
    [term addRowWithViews:[self trackRow:1]];
    _bold = [self popup:@[Tr(@"光(背景との明るさの差を強める)", @"Light (more contrast)"),
                          Tr(@"太い字(フォントの太字)", @"Heavy (bold font)"),
                          Tr(@"明るい色(基本の8色だけ)", @"Bright (basic 8 colors only)")]
                 action:@selector(boldChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"太字の表し方", @"Bold text")], _bold, none]];
    [self addWide:[self check:Tr(@"合字(リガチャ)を使う", @"Use ligatures") tag:kLigatures] to:term];
    [self addNote:Tr(@"Fira Code などの -> や != を、つながった形で描く。合字の無いフォントでは何も変わらない",
                     @"Draw -> and != as joined shapes in fonts like Fira Code. No change for fonts without ligatures")
               to:term];
    [self addSection:Tr(@"動作", @"Behavior") to:term];
    _shell = [NSComboBox new];
    _shell.delegate = self;
    _shell.completes = NO;
    NSString* shells = [NSString stringWithContentsOfFile:@"/etc/shells" encoding:NSUTF8StringEncoding error:nil];
    for(NSString* line in [shells componentsSeparatedByString:@"\n"])
        if([line hasPrefix:@"/"]) [_shell addItemWithObjectValue:line];
    for(NSString* extra in @[@"/opt/homebrew/bin/fish", @"/opt/homebrew/bin/bash", @"/opt/homebrew/bin/zsh"])
        if([NSFileManager.defaultManager isExecutableFileAtPath:extra]) [_shell addItemWithObjectValue:extra];
    [term addRowWithViews:@[[self label:Tr(@"起動するシェル", @"Shell")], _shell, none]];
    [self addNote:Tr(@"次に起動したときから。一覧から選ぶか、コマンドを書く", @"From the next launch. Pick one or type a command")
               to:term];
    [self addWide:[self check:Tr(@"閉じるとき、実行中のプログラムがあれば確かめる", @"Ask before closing while programs are running")
                          tag:kConfirmClose] to:term];
    [self addWide:[self check:Tr(@"アプリがクリップボードに書くのを許す", @"Let apps write to the clipboard")
                          tag:kClipboardWrite] to:term];
    [self addNote:Tr(@"OSC 52。emacs・vim・tmux のコピー。読み出しは許さない",
                     @"OSC 52: copy from emacs, vim, tmux. Reading is never allowed") to:term];
    _optionMeta = [self popup:@[Tr(@"左右とも Meta", @"Both are Meta"), Tr(@"左だけ Meta", @"Left is Meta"),
                                Tr(@"右だけ Meta", @"Right is Meta"), Tr(@"Meta にしない(記号を打つ)", @"Neither (type symbols)")]
                       action:@selector(optionMetaChanged:)];
    [term addRowWithViews:@[[self label:Tr(@"Option キー", @"Option key")], _optionMeta, none]];
    [self addNote:Tr(@"Meta の Option は ESC を前につけて送る(emacs の M-x など)。Meta にしない Option は、macOS のとおり記号を打つ(Option+¥ でバックスラッシュなど)",
                     @"A Meta Option sends ESC first (M-x in emacs). Other Option keys type symbols as in macOS (Option+¥ for a backslash, etc.)")
               to:term];
    [self addWide:[self check:Tr(@"¥ キーでバックスラッシュを送る", @"Send a backslash for the ¥ key") tag:kYenAsBackslash]
               to:term];
    [self addNote:Tr(@"日本語キーボードの ¥ キー。シェルやプログラムではバックスラッシュが要る",
                     @"The ¥ key on Japanese keyboards. Shells and code need a backslash") to:term];
    [self addWide:[self check:Tr(@"modifyOtherKeys の形で送る", @"Send modifyOtherKeys") tag:kModifyOtherKeys] to:term];
    [self addNote:Tr(@"C-M-% や C-; のように、従来の形で表せないキーのため(emacs 用。bash では、そのまま文字が入ってしまう)",
                     @"For keys with no traditional encoding, such as C-M-% and C-; (for emacs; bash would get stray text)")
               to:term];
    [self addSection:Tr(@"ウインドウ", @"Window") to:term];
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
        [term addRowWithViews:@[[self label:Tr(@"起動したときの大きさ", @"Size at startup")], size, none]];
    }
    _titleSet = [NSTextField textFieldWithString:@""];
    _titleSet.delegate = self;
    _titleUnset = [NSTextField textFieldWithString:@""];
    _titleUnset.delegate = self;
    [term addRowWithViews:@[[self label:Tr(@"タイトル", @"Title")], _titleSet, none]];
    [term addRowWithViews:@[[self label:Tr(@"アプリが付けていないとき", @"When the app sets none")], _titleUnset, none]];
    [self addNote:Tr(@"{title}: アプリが付けたタイトル  {size}: 桁数×行数  {app}: AHRT  {hdr}: HDR の状態",
                     @"{title}: title set by the app  {size}: cols×rows  {app}: AHRT  {hdr}: HDR state") to:term];
    NSTextField* version = [self label:@"AHRT " AHRT_VERSION_STRING];
    version.textColor = NSColor.tertiaryLabelColor;
    NSGridRow* versionRow = [term addRowWithViews:@[version]];
    [versionRow mergeCellsInRange:NSMakeRange(0, 3)];
    versionRow.topPadding = 16;
    [term cellForView:version].xPlacement = NSGridCellPlacementCenter;
    [term columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    [term columnAtIndex:0].width = kLabelColumn;   // どのタブでも、つまみの位置をそろえる

    // 2 枚目「光とアニメーション」: 明るさ、目の慣れ、アニメーション
    NSGridView* light = [self grid];
    [self addSection:Tr(@"明るさ", @"Brightness") to:light];
    [light addRowWithViews:[self trackRow:2]];
    [light addRowWithViews:[self trackRow:3]];
    [self addWide:[self check:Tr(@"光をリニア(光の量)で計算する", @"Compute light linearly") tag:kLinearLight] to:light];
    [self addNote:Tr(@"外すと、0.2.0 までの描き方(ガンマのかかった値のまま計算する)",
                     @"Untick for the 0.2.0 look (computes on gamma-encoded values)") to:light];
    [self addSection:Tr(@"目の慣れ", @"Eye adaptation") to:light];
    [light addRowWithViews:[self trackRow:kAdaptRow]];
    [light addRowWithViews:[self trackRow:kAdaptRow + 1]];
    [self addSection:Tr(@"アニメーション", @"Animation") to:light];
    [light addRowWithViews:[self trackRow:kAnimationRow]];
    _slowKey = [self popup:@[Tr(@"右 Control", @"Right Control"), Tr(@"左 Control", @"Left Control"),
                             Tr(@"なし(ゆっくりにしない)", @"None (no slow motion)")] action:@selector(slowKeyChanged:)];
    [light addRowWithViews:@[[self label:Tr(@"ゆっくりにするキー", @"Slow-motion key")], _slowKey, none]];
    [light addRowWithViews:[self trackRow:kSlowSpeedRow]];
    [self addWide:[self check:Tr(@"どのキーでも、押している間はゆっくり(1/2 の速さ)", @"Any key: slow motion while held (1/2 speed)")
                          tag:kAnyKeySlow] to:light];
    [self addWide:[self check:Tr(@"Enter を押した直後の 1/15 秒はゆっくり(1/10 の速さ)", @"Slow motion for 1/15 s after Enter (1/10 speed)")
                          tag:kEnterSlow] to:light];
    [self addWide:[self check:Tr(@"横スクロールもスライド表示する", @"Slide horizontal scrolling too") tag:kHScroll] to:light];
    [self addNote:Tr(@"書き直しから推定する(Csvi の列の移動など)", @"Guessed from redraws (e.g. column moves in Csvi)") to:light];
    [light columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    [light columnAtIndex:0].width = kLabelColumn;   // どのタブでも、つまみの位置をそろえる

    // 3 枚目「効果」: 花火、レンズフレア、文字出現効果。見出しのチェックボックスで入・切、下の行で強さ
    NSGridView* effects = [self grid];
    [self addSectionCheck:Tr(@"花火", @"Sparks") tag:kSparks to:effects];
    [effects addRowWithViews:[self trackRow:kSparkRow]];
    [effects addRowWithViews:[self trackRow:kSparkFlashRow]];
    [self addSectionCheck:Tr(@"レンズフレア", @"Lens flare") tag:kFlare to:effects];
    [effects addRowWithViews:[self trackRow:kFlareRow]];
    [self addSectionCheck:Tr(@"文字出現効果", @"New text effect") tag:kAppear to:effects];
    [effects addRowWithViews:[self trackRow:kAppearRow]];
    [self addWide:[self check:Tr(@"打った文字を虹色にする", @"Rainbow on typed text") tag:kTypedRainbow] to:effects];
    [self addNote:Tr(@"外すと、虹色になるのはキーワードを打ち終えたときだけ", @"Untick: only finished keywords turn rainbow")
               to:effects];
    [self addSectionCheck:Tr(@"ベルの爆風で画面をゆがめる", @"Bell blast warps the screen") tag:kBellShock to:effects];
    [effects columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    [effects columnAtIndex:0].width = kLabelColumn;   // どのタブでも、つまみの位置をそろえる

    _tabs = [NSTabView new];
    _tabs.translatesAutoresizingMaskIntoConstraints = NO;
    NSArray* pages = @[@[@"terminal", Tr(@"端末", @"Terminal"), [self page:term]],
                       @[@"light", Tr(@"光とアニメーション", @"Light and animation"), [self page:light]],
                       @[@"effects", Tr(@"効果", @"Effects"), [self page:effects]]];
    for(NSArray* page in pages) {
        NSTabViewItem* item = [[NSTabViewItem alloc] initWithIdentifier:page[0]];
        item.label = page[1];
        item.view = page[2];
        [_tabs addTabViewItem:item];
    }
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
    // タブの中身は、いちばん大きいタブに合わせた大きさにする(項目を足しても、下のボタンと重ならないように)
    NSSize most = NSZeroSize;
    for(NSGridView* grid in @[term, light, effects]) {
        NSSize size = grid.fittingSize;
        most.width = std::max(most.width, size.width);
        most.height = std::max(most.height, size.height);
    }
    const CGFloat chrome = 64;   // タブの見出しと、中身のまわりの余白
    [_tabs.widthAnchor constraintGreaterThanOrEqualToConstant:most.width + 32 + 16].active = YES;
    [_tabs.heightAnchor constraintGreaterThanOrEqualToConstant:most.height + chrome].active = YES;
    self.window.contentView = content;
    [content layoutSubtreeIfNeeded];
    NSRect frame = self.window.frame;
    NSRect fitted = [self.window frameRectForContentRect:NSMakeRect(0, 0, content.fittingSize.width,
                                                                    content.fittingSize.height)];
    fitted.origin = NSMakePoint(frame.origin.x, NSMaxY(frame) - fitted.size.height);   // 左上をそのままに
    [self.window setFrame:fitted display:YES];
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
    [_optionMeta selectItemAtIndex:(NSInteger)s.optionMeta];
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
- (void)optionMetaChanged:(NSPopUpButton*)p {
    _settings->optionMeta = (OptionMeta)p.indexOfSelectedItem;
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

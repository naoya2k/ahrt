// SPDX-License-Identifier: Apache-2.0
// settings.h — 利用者が設定画面で変える値(保存は OS の層。Windows では %APPDATA%\ahrt\settings.ini)
#pragma once
#include "common.h"
#include "tuning.h"

// アニメーションをゆっくりにするキー(押している間だけ遅くなる)
enum class SlowKey { RightCtrl = 0, LeftCtrl = 1, None = 2 };

// Option キーのどちらを Meta にするか(macOS)
enum class OptionMeta { Both = 0, Left = 1, Right = 2, None = 3 };

// 値はすべて整数の百分率(設定画面のつまみの位置そのまま)
struct AppSettings {
    int toneBrightness = 100;     // 画面の明るさ(後処理のトーンカーブの前にかける倍率。20〜300%。Ctrl+Shift+ホイールでも変わる)
    int sparkBrightness = 100;    // 花火の火花全体の明るさ(0〜400%)
    int sparkFlash = 100;         // 花火が出た瞬間の白い玉の明るさ(0〜400%。最初の版の 1/16)
    int appearStrength = 100;     // 文字が出たときの色の変化と光の強さ(0〜100%。0 で色は変わらない)
    // 効果ごとの入・切(設定画面のチェックボックス)。切っても強さの値は残るので、入れ直せば元の強さに戻る
    bool sparksEnabled = true;    // 花火(カーソルの軌跡の火花は含まない)
    bool flareEnabled = true;     // レンズフレア
    bool bellShock = true;        // ベルの爆風で画面をゆがめる
    bool appearEnabled = true;    // 文字が出たときの拡大・色・光(花火と移動は含まない)
    // 打った文字を虹色に光らせる(AnimationConfig::typedRainbow)。外すと、虹色になるのはキーワードを打ち終えたときだけ
    bool typedRainbow = true;
    // 追加のキーワード(空白かコンマで区切る。keywords.h の ParseKeywords)。打ち終えた瞬間に虹色に光る。
    // 手で書く値なので、設定画面には出さず、保存もしない(ファイルに書いてあるものはそのまま残る)
    std::wstring keywords;
    int flareStrength = 100;      // レンズフレアの強さ(0〜400%。100% が最初の版の強さ)
    int cursorBrightness = 100;   // カーソルの明るさ(50〜400%。100% を超えるとブルームで光る)
    int exposureStrength = 100;   // 目の慣れ(明るい効果が出ている間、全体を暗くする強さ。0〜400%、0 で無効)
    int brightenStrength = 100;   // 全体が暗いときに明るくする強さ(0〜400%、0 で無効)
    int animationSpeed = 100;     // アニメーションの速さ(20〜300%)
    int slowSpeed = 20;           // ゆっくりにするキーを押している間の速さ(10〜100%)
    SlowKey slowKey = SlowKey::RightCtrl;
    bool anyKeySlow = false;      // どのキーでも、押している間は kAnyKeySpeed の速さにする
    bool enterSlow = false;       // Enter を押した直後の kEnterSlowSeconds 秒は kEnterSlowSpeed の速さにする
    // 書き直しから横スクロールを推定して滑らせる(Csvi の列の移動など。AnimationConfig::inferHScroll)
    bool horizontalScroll = true;
    // Ctrl+記号・Ctrl+数字・Ctrl+Alt+記号のように、従来の送り方では表せないキーを、xterm の modifyOtherKeys の形
    // (ESC [ 27 ; 修飾 ; 文字コード ~)で送る。emacs の C-M-% や C-; などのため。アプリが頼んだか(CSI > 4 ; 1 m)は
    // ConPTY が握りつぶして分からないので、設定で決める。bash などでは、この形がそのまま文字として入ってしまう
    bool modifyOtherKeys = false;
    // 合字(リガチャ)を使う: Cascadia Code や Fira Code の「->」「!=」などを、フォントの合字の形で描く。
    // 形が変わったとき(「-」の後に「>」を打った)は、合字がふくらんで虹色に光る。合字の無いフォントでは何も変わらない
    bool ligatures = true;
    // アプリがクリップボードに書くのを許す(OSC 52。emacs・vim・tmux などのコピー、ssh の先からも)。
    // 読み出し(アプリがクリップボードの中身を取る)は、この設定にかかわらず許さない
    bool clipboardWrite = true;
    // 閉じるとき、シェルの中でプログラムが動いていれば、閉じてよいかを聞く
    bool confirmClose = true;
    // macOS の層だけが使う(Windows では Alt がいつも Meta で、保存もしない):
    // Option キーを Meta(ESC を前につけて送る。emacs の M-x など)にするか。どちらの Option でもしないなら、
    // Option は macOS のとおり記号の入力(Option+¥ でバックスラッシュ、Option+e でアクセントなど)に使う
    OptionMeta optionMeta = OptionMeta::Both;
    // 日本語キーボードの ¥ キーで打った ¥(U+00A5)を、バックスラッシュとして送る(シェルではバックスラッシュが要る)
    bool yenAsBackslash = true;
    // ウィンドウのタイトルの形。{title} = アプリが付けたタイトル(OSC 0 / 2)、{size} = 桁数×行数、{app} = AHRT、
    // {hdr} = HDR で出しているときだけ「  ·  HDR 1000 nit」。アプリがタイトルを付けているときは titleFormat、
    // まだ付けていない(空の)ときは titleFormatEmpty を使う。組み立てた結果が空なら AHRT
    std::wstring titleFormat = L"{title}{hdr}";
    std::wstring titleFormatEmpty = L"{app}{hdr}";
    // 光をリニア(光の量)で計算する: 文字のアンチエイリアス、重ね合わせ、加算、ブルームを物理的に正しく混ぜる。
    // 外すと、ガンマのかかった値のまま計算する(0.2.0 までの描き方。見比べ用)
    bool linearLight = true;
    // 太字(SGR 1)の表し方(common.h の BoldStyle)。光(既定)は、背景より暗い文字が闇としてにじむ。
    // Bold を切らずに送り続けるアプリ(コンソールの窓の emacs-w32 など)では、明るい色が崩れにくい
    BoldStyle boldStyle = BoldStyle::Light;
    // 起動するシェル(コマンドライン。PATH から探す)。変えたら次に起動したときから使う
    std::wstring shell = DefaultShell();
    // フォント。変えるとその場で描き直し、桁数・行数はそのままでウィンドウの大きさを変える
    std::wstring fontName = DefaultFont();                  // 半角(等幅)
    std::wstring wideFontName = DefaultWideFont();          // 全角(日本語)
    int fontSize = CellMetrics{}.fontHeight;                // 文字の高さ(px。アセント + ディセント)
    int lineGap = CellMetrics{}.height - CellMetrics{}.fontHeight;   // 行間(px)。セルの高さ = 文字の高さ + 行間
    // 起動したときのウィンドウの大きさ(桁数・行数)
    int columns = kColumns;
    int rows = kRows;
    // 画面に出す言葉(設定画面・メニュー・札・知らせ)。kLanguageAuto なら OS の表示言語に合わせる
    int language = kLanguageAuto;
    // 細かい調整の値(settings.ini の [tuning]・[tuning.linear]・[tuning.srgb]。設定画面には出さない。tuning.h)
    TuningValues tuning;
    static constexpr int kLanguageAuto = 0, kLanguageJapanese = 1, kLanguageEnglish = 2;

    bool operator==(const AppSettings&) const = default;

    // 既定のシェル(OS の層が決める。Windows: Cygwin の bash があれば bash、無ければ PowerShell)
    static const wchar_t* DefaultShell();
    // 既定のフォント(OS の層が決める。Windows: Consolas と MS Gothic。macOS: Menlo と Hiragino Sans)
    static const wchar_t* DefaultFont();
    static const wchar_t* DefaultWideFont();

    static constexpr float kAnyKeySpeed = 0.5f;
    static constexpr float kEnterSlowSpeed = 0.1f;
    static constexpr float kEnterSlowSeconds = 1.0f / 15.0f;

    static constexpr int kToneMin = 20, kToneMax = 300, kToneStep = 10;
    static constexpr int kSparkFlashMin = 0, kSparkFlashMax = 400;
    static constexpr int kAppearMin = 0, kAppearMax = 100, kAppearStep = 10;
    static constexpr int kFlareMin = 0, kFlareMax = 400;
    static constexpr int kCursorMin = 50, kCursorMax = 400;
    static constexpr int kExposureMin = 0, kExposureMax = 400;
    static constexpr int kSpeedMin = 20, kSpeedMax = 300;
    static constexpr int kSlowMin = 10, kSlowMax = 100;
    static constexpr int kFontSizeMin = 10, kFontSizeMax = 48;
    static constexpr int kLineGapMin = 0, kLineGapMax = 16;
    static constexpr int kColumnsMin = 20, kColumnsMax = 500;   // 最小はウィンドウのリサイズと同じ
    static constexpr int kRowsMin = 5, kRowsMax = 200;
    // つまみの刻み: 明るさは 25%、速さは 10%(100% に戻しやすいように、値は刻みの倍数にそろえる)
    static constexpr int kBrightnessStep = 25, kSpeedStep = 10;

    void Clamp() {
        toneBrightness = std::clamp(toneBrightness, kToneMin, kToneMax);
        sparkBrightness = std::clamp(sparkBrightness, kSparkFlashMin, kSparkFlashMax);
        sparkFlash = std::clamp(sparkFlash, kSparkFlashMin, kSparkFlashMax);
        appearStrength = std::clamp(appearStrength, kAppearMin, kAppearMax);
        flareStrength = std::clamp(flareStrength, kFlareMin, kFlareMax);
        cursorBrightness = std::clamp(cursorBrightness, kCursorMin, kCursorMax);
        exposureStrength = std::clamp(exposureStrength, kExposureMin, kExposureMax);
        brightenStrength = std::clamp(brightenStrength, kExposureMin, kExposureMax);
        animationSpeed = std::clamp(animationSpeed, kSpeedMin, kSpeedMax);
        slowSpeed = std::clamp(slowSpeed, kSlowMin, kSlowMax);
        if((int)slowKey < 0 || (int)slowKey > 2) slowKey = SlowKey::RightCtrl;
        if((int)boldStyle < 0 || (int)boldStyle > 2) boldStyle = BoldStyle::Light;
        if(shell.find_first_not_of(L" \t") == std::wstring::npos) shell = DefaultShell();
        fontSize = std::clamp(fontSize, kFontSizeMin, kFontSizeMax);
        lineGap = std::clamp(lineGap, kLineGapMin, kLineGapMax);
        if(fontName.empty()) fontName = DefaultFont();
        if(wideFontName.empty()) wideFontName = DefaultWideFont();
        columns = std::clamp(columns, kColumnsMin, kColumnsMax);
        rows = std::clamp(rows, kRowsMin, kRowsMax);
        if(language < kLanguageAuto || language > kLanguageEnglish) language = kLanguageAuto;
        if((int)optionMeta < 0 || (int)optionMeta > 3) optionMeta = OptionMeta::Both;
    }

    // 保存と読み込み。保存先と形式は OS の層が決める(Windows: %APPDATA%\ahrt\settings.ini。win32/settings_store.cpp)
    void Load();
    void Save() const;
    // false なら、ファイルを読みも書きもしない(起動時の --defaults。既定の設定で動かして見比べる・撮るため)
    static inline bool useFile = true;
    // 空でなければ、%APPDATA%\ahrt\settings.ini の代わりに読み書きする設定ファイル(起動時の --settings。絶対パス)
    static inline std::wstring filePath;
};

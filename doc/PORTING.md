# ほかの OS へ移すときのメモ(まず macOS)

macOS 版を作り始める人(と、その手伝いをする AI)への引き継ぎです。0.11.0 の時点で書いています。
全体の設計は [README.ja.md](../README.ja.md) の「設計」から先、効果の数値は [TUNING.md](TUNING.md) を読んでください。

確かめたことと、まだ確かめていないことを分けて書きます。

- **確かめた:** 中核(`src/`)は、Linux(g++ 13)でそのままコンパイルでき、テストは 2 つを除いて通ります。
- **確かめていない:** macOS と clang では、まだ一度もビルドしていません。macOS の API についての記述は、方針の案です。

## 進め方

- リポジトリは分けず、ブランチ(`mac` など)で進めます。中核を共有するためです。
- macOS の層は `src/mac/` に、`src/win32/` と並べて置きます。
- 中核に手を入れるときは、Windows のビルドとテストも通るようにします。中核の直しは、小さく分けて先に `main` へ入れると、後の統合が楽です。
- 中核に `#ifdef __APPLE__` を増やすより、`Pty`・`Display`・`App` の関数の口を足すほうを選びます。

## 層の分け方

```text
OS の層 ──(キー・マウス・IME・シェルの出力)──▶ App ──▶ Pty(シェルへ送る)
                                               └─▶ Display(描く)
```

| 役割 | 中核の口 | Windows の実装 | macOS の案 |
|---|---|---|---|
| シェルとの接続 | `pty.h` の `Pty` | `win32/conpty.h` | `forkpty` |
| 描画と光 | `display.h` の `Display` | `win32/renderer.*`(Direct2D / DirectWrite / Direct3D 11) | CoreText + Metal |
| 窓・キー・マウス・クリップボード | `app.h` の `App` の関数と `std::function` | `win32/main.cpp` | AppKit |
| IME | `App::StartComposition` / `UpdateComposition` / `EndComposition` | IMM32 | `NSTextInputClient` |
| 設定の保存 | `AppSettings::Load` / `Save` / `DefaultShell` | `win32/settings_store.cpp` | 同じ形の ini を自分で読み書きする |
| 設定画面 | なし(OS の層だけで完結) | `win32/settings_dialog.cpp` | AppKit。最初は無くてよい |
| HDR の画面の保存 | なし | `win32/capture.*` | 後回し |

`App` につなぐものの一覧は、`win32/main.cpp` で `app.display = ...` としている所の前後にあります。

## 進める順番

1. **中核のテストを通す。** 下の「最初に当たる所」の 2 つを直します。
2. **`--play` で記録を再生する。** シェルなしで `Display` だけを作れます。まず、文字・背景・カーソルを光なしで描きます。
3. **シェルをつなぐ。** `forkpty`、キー入力、リサイズ。「ConPTY が肩代わりしていたこと」を必ず読んでください。
4. **光を付ける。** ブルーム、トーンマッピング、花火、レンズフレア、目の慣れ、ベルの光漏れの順に。
5. **IME、クリップボード、設定。**
6. **HDR(EDR)。** 最後で構いません。SDR だけでも、見た目の大部分はできます。

## 最初に当たる所

### テストの動かし方

`Makefile` は Cygwin と MinGW 用ですが、テストだけなら、変数を渡せば Linux でそのまま動きました。

```sh
make -j8 test CXX=clang++ LDFLAGS=
```

(Linux では `CXX=g++` で確かめました。clang では未確認です。)リポジトリの一番上で実行してください。テストは `bin/` にファイルを書き、`doc/TUNING.md` を読みます。

### `wchar_t` の大きさ

Windows の `wchar_t` は 16 ビット(UTF-16)、macOS と Linux は 32 ビットです。中核は `std::wstring` を UTF-16 とみなしている所があり、Linux では次の 2 つのテストが落ちます。

- 「IME の変換中の文字列」: L"..." の絵文字が 1 単位なので、サロゲートペアを前提にした添字が合わない(テストの側の前提)。
- 「選択: サロゲートペアは1文字としてコピーされる」: `SelectionText` が、32 ビットの `wchar_t` にもサロゲートを 2 つ書く(中核の側の問題)。

原因は `unicode.h` の `ToUtf16` です。`wchar_t` へ書いているのは、選択(`selection.h`)、タイトル(`title_format.h`)、OSC 52(`app.cpp`)の 3 か所です。`sizeof(wchar_t) == 4` のときは 1 単位で書くようにするか、この 3 か所の文字列を UTF-8 か `std::u32string` に替えるかのどちらかです。前者のほうが、Windows への影響がありません。

読む側の `Utf16ToCodepoints` と `PasteText` は、サロゲートの対も、32 ビットの 1 単位も受け付けます。

### 既定のフォント

`common.h` の `CellMetrics` と設定の既定値は、Windows のフォント名(Consolas、MS Gothic、Segoe UI Emoji など)です。macOS の層で差し替えます。

## ConPTY が肩代わりしていたこと

**いちばん見落としやすい所です。** Windows では、アプリの出力は ConPTY が読み解いて、限られた種類の命令に書き直して届きます。macOS ではアプリの出力がそのまま届くので、これまで困らなかった不足が表に出ます。

### 端末が答えないといけない問い合わせ

ConPTY が代わりに答えるので、AHRT には**返事を送る仕組みがありません**(`VtParser` には、シェルへ書く口が無い)。少なくとも次の 2 つが要ります。答えないと、vim や emacs などが返事を待って遅れたり、機能を使わなかったりします。

- カーソルの位置(`CSI 6 n` → `CSI 行 ; 桁 R`)と状態(`CSI 5 n`)
- 端末の種類(`CSI c`、`CSI > c`)

Windows で ConPTY と二重に答えないよう、返事をするかは `Pty` の側で決められるようにするのがよさそうです。記録の再生中は、答えてはいけません。

### 解釈していない命令

`vt_parser.h` と `screen.h` を読んで確かめた範囲で、次のものは捨てています。Windows でも、よその端末で録った記録(asciinema など)を再生するときには同じ不足が出るので、足すなら中核に入れて両方で使えるようにします。

| 命令 | 内容 |
|---|---|
| **タブ(`\t`)** | 読み捨てている(`TerminalScreen::Put`)。ConPTY が空白やカーソルの移動に直して送るため。`ls` や Makefile の表示がすぐ崩れるので、最初に足す |
| `CSI b`(REP) | 直前の文字のくり返し。terminfo の `rep` を見て使うアプリがある |
| `CSI Z`、`CSI g`、`ESC H` | 逆向きのタブ、タブ位置の設定と解除 |
| `CSI E` / `CSI F` | 次・前の行の頭へ |
| `CSI ? 6 h`、`CSI ? 7 l` | 原点モード、自動折り返しを切る |
| `CSI ! p` | ソフトリセット |
| `ESC # 8` | 画面を E で埋める |
| `ESC =` / `ESC >` | テンキーのモード |

スクロール範囲、行と文字の挿入・削除、代替画面、罫線の文字集合(`ESC ( 0`)、同期出力は対応しています。`TERM` は `xterm-256color` を名乗っているので、足りないものは vttest などで洗い出してください。

### 文字の幅

`Pty::Widths()` の既定は `WidthRule::Unicode` です。`forkpty` ではこのままにします。ConPTY 用の規則(`WidthRule::ConPty`)は使いません。

### ConPTY 向けの工夫

- **書き直しからのスクロールの推定:** 消さずに残します。macOS では `CSI S` や改行のスクロールがそのまま届くので出番は減りますが、画面を書き直してスクロールするアプリでは要ります。
- **同期出力の後の 20ms の待ち(`App::kSyncTail`):** ConPTY の描画の周期に合わせたものです。macOS では要らないはずなので、測って決めてください。
- **`Pty::ResetModes`:** ConPTY だけの問題です。何もしなくて構いません。

### `Pty` の実装で決めること

- 出力は別のスレッドで読み、**`App::OnOutput` はメインスレッドで呼びます**。中核は、複数のスレッドから呼ばれることを考えていません。UTF-8 の途中で切れたまま渡して構いません(中核がつなぎます)。
- 子には `TERM=xterm-256color`、`TERM_PROGRAM=ahrt`、`TERM_PROGRAM_VERSION`(`version.h`)を渡します。
- Finder から起動すると、`PATH` や `LANG` がほとんど入っていません。シェルはログインシェルとして起動し、`LANG` が無ければ UTF-8 のものを入れます。
- リサイズは `TIOCSWINSZ`。シェルが終わったら窓を閉じます。

## フレームの進め方

- `App::WantsFrame()` が true の間だけ、画面の更新に合わせて `App::Frame(true)` を 1 回呼びます。false なら何も描かず、CPU を使わないで待ちます。macOS では `CADisplayLink` か `CVDisplayLink` です。
- `WantsFrame()` が false でも、`SyncWaitMs()` が 0 以上なら、その時間がたったら `Frame` を呼びます。
- 溜めるフレームは 1 枚にします。溜めると、入力から表示までが遅れます。
- 合図を無限には待たないでください。Windows では、合図が二度と来なくなって画面が固まる不具合がありました(250ms で諦めて描くようにして解決)。
- アニメーションの時間は 1/240 秒の tick です。画面の更新が 120Hz でも、速さは変わりません。

## 描画

描くものは `VisualTerminal::CollectGlyphs` が並べます。`Display` は、アニメーションの計算をしません。`Renderer::DrawScene` と `Renderer::PostProcess`(`win32/renderer.cpp`)が手本です。

- **HDR の絵に描く:** 途中の絵は浮動小数(FP16。Metal なら `rgba16Float`)で、1.0 を超える明るさがそのまま光になります。文字の明るさは `GlyphLook::intensity` の倍率です。
- **後処理のシェーダー:** HLSL は `renderer.cpp` の `kShaderSource` に全部入っています。短いので、MSL へ手で書き直せます。

  | 順 | シェーダー | 内容 |
  |---|---|---|
  | 1 | `LeakPS` | ベルの光漏れを足す |
  | 2 | `PrefilterPS`、`DownsamplePS` | 明るい所を取り出し、縮小を重ねる |
  | 3 | `MaxDownPS`、`FlarePS` | レンズフレア |
  | 4 | `MeasurePS` | 目の慣れのための明るさの測り |
  | 5 | `UpsamplePS` | 拡大しながら足し戻す(ブルーム) |
  | 6 | `CompositePS` | 合成とトーンマッピング |

  `CopyPS` は太字の光を足すのに使います。
- **色の並び:** `Color` は `0x00BBGGRR` です(Win32 の `COLORREF` と同じ)。赤と青を取り違えやすいので、`RedOf` / `GreenOf` / `BlueOf` で取り出してください。
- **リニア:** 光はリニア(光の量)で足します(`DisplayLook::linearLight`)。色空間の変換を、シェーダーと Metal の両方でかけないように注意します。
- **座標:** 中核の座標は、左上が原点で、y は下向きの**ピクセル**です(ポイントではない)。Retina では、`CellMetrics` に拡大率を掛けた px を入れます。設定の文字の大きさは 100% のときの px です。
- **文字の拡大:** フォントを作り直さず、変換で拡大します。支点は、インクの中心です(`Display::InkCenter`)。
- **EDR:** Windows では、出力の 1.0 が 80 nit です(scRGB)。macOS の EDR では 1.0 が SDR の白なので、`hdrWhite_` と `hdrPeak_` の考え方を置き換えます。

## 入力

- **修飾キー:** Ctrl は Ctrl のままにします。`KeyModifiers::alt`(Meta)には Option を当てます。ただ、Option は記号の入力にも使うので、いずれ設定で選べるようにします。emacs では Meta が要ります。
- **Cmd:** コピー・貼り付け・設定などは Cmd に割り当てます。シェルへは送りません。
- **文字:** 印字できる文字は `App::TypeChar`、特殊キーは `App::KeyDown`、Meta つきは `App::TypeAltChar` です。
- **IME:** 変換中の文字列は、OS の窓ではなく AHRT がカーソルの位置に描きます。`setMarkedText` を `UpdateComposition` の `composing` に、`insertText` を `committedText` に読み替えます。候補の窓の位置は `CompositionAnchor` です。`NSTextInputClient` の範囲は UTF-16 で数えるので、文字の番号に直してください。
- **変換中のキー:** Enter や矢印は IME が使います。シェルへも送ってしまわないように。

## 確かめ方

- `make test`: 中核の論理。中核が `windows.h` を読んでいないことも確かめます(`check-core`)。AppKit なども中核に入れないでください。
- **記録と再生:** `--play 記録.cast` で、同じ出力を何度でも流せます。asciinema の記録も再生できます。
- **コマの書き出し:** `--play` と `--export` で PNG を 1 コマずつ書き出せます(`RunExport`。`win32/main.cpp`)。`Display::SetVirtualTime` を実装しておくと、何度やっても同じ絵になるので、Windows 版と並べて比べられます。
- **見た目:** 動きの良し悪しは、自動では確かめられません。実際に動かして見ます。

記録には、画面に出たものが全部入ります。公開する前に、見せたくないものが無いか確かめてください。

## 守ること

- **真実と表示を分ける。** 効果は表示だけを変え、`TerminalScreen` には触れません。
- 新しいソースの先頭には `// SPDX-License-Identifier: Apache-2.0` を付けます。
- コミットの作者には、GitHub の noreply のアドレスを使います。clone した直後は、その Mac の設定が使われるので、最初のコミットの前に `git config user.email` を確かめてください。
- コミットメッセージには、AI の署名(`Co-Authored-By` など)を付けません。
- コミットと push は、頼まれたときだけ行います。
- 新しい工夫をしたら、[INVENTIONS.md](INVENTIONS.md) に載せる候補として挙げます。すでに載っている節は書き換えず、「追記」として足します。

## macOS 版の進み具合(`mac` ブランチ)

- **ビルド:** macOS で `make` すると `bin/AHRT.app` ができます(Makefile が `uname` で見分けます。Windows のビルドは変わりません)。`make test` も clang で通ります。
- **層:** `src/mac/` に `main.mm`(AppKit・CADisplayLink・キー・マウス・IME・メニュー)、`renderer.*`(CoreText + Metal。後処理は HLSL を MSL に書き直したもの)、`unix_pty.h`(forkpty)、`settings_store.mm`(`~/Library/Application Support/ahrt/settings.ini`)、`settings_dialog.*`(設定画面)、`capture.*`(窓の絵の保存)、`lang.h`。
- **済み:** 手順 1〜6。IME(`NSTextInputClient`)・クリップボード・設定画面(Cmd+,)・HDR(EDR)・窓の絵の保存(Cmd+Shift+S か Ctrl+Shift+F12。`~/Pictures/AHRT`)。`--play` / `--export` / `--record` / `--capture-dir` も使えます(`--export` は窓を出さずに PNG を書きます。SDR だけ)。
- **HDR(EDR):** 窓のある画面の `maximumPotentialExtendedDynamicRangeColorComponentValue` が 1 を超えれば、描き先を FP16 の extended linear sRGB にして EDR を頼みます。EDR では 1.0 が SDR の白なので、`hdrWhite` は `hdr.whiteScale` そのまま、`hdrPeak` はいまの余裕(`maximumExtended…`。明るさで変わるので毎フレーム読む)です。`hdr.maxNits` は、SDR の白を 100 nit と見なして倍率に直します(macOS は SDR の白の nit を教えないため)。タイトルの `{hdr}` と札は nit ではなく「×倍率」で出します。
- **HDR の確かめ方:** `--play 記録.cast --capture-at 秒,秒,…` で、再生がその位置を過ぎたフレームを保存し、最後のを保存したら終えます。HDR なら `.exr`(HDR のまま)、`-white.png`、`-peak.png`、`-nits.png`(白より明るい所が黄→赤→紫)、`.txt`(最大の明るさなど)を書きます。
- **既定のフォント:** `AppSettings::DefaultFont` / `DefaultWideFont` を、シェルと同じく OS の層が決めます(macOS は Menlo と Hiragino Sans)。
- **端末の版(DA2):** xterm の 277 と名乗ります。emacs は、版が 242 以上でないと背景の色を問い合わせず、`TERM` が xterm の端末を明るい背景とみなして暗い色を選ぶためです(OSC 11 に答えると、暗い背景に合う色になる)。版を見て、emacs は modifyOtherKeys と OSC 52 のコピーも使い始めます。
- **長押し:** 文字キーの長押しでアクセント付き文字の候補を出さず、キーをくり返します(`ApplePressAndHoldEnabled` を AHRT の中だけ NO に)。
- **中核に足したもの:** `wchar_t` が 32 ビットのときの `ToUtf16`、`Pty::AnswersQueries` と `VtParser::reply`(CSI 5 n / 6 n / ? 6 n / c / > c / > q、OSC 10 / 11 / 12 の ?)、タブ(HT・HTS・TBC・CHT・CBT)、REP、CNL / CPL、DECOM、DECAWM、DECSTR、DECALN。テストつき。
- **キー:** Option は Meta(`TypeAltChar`)。Cmd はメニュー(コピー・貼り付け・文字の大きさ・設定ファイル・設定の読み直し)。Cmd+ホイールで文字の大きさ、Cmd+Shift+ホイールで画面の明るさ。
- **まだ:** フレームのグラフ、Option を記号の入力に使う設定、テンキーのモード(`ESC =` / `ESC >`)。IME と実際のキー入力は、窓を開いて手で確かめる必要があります。

## まだ入っていないもの

合字(リガチャ)は、作業中のブランチにあり、公開していません。`Display` と描画に手が入るので、macOS の描画を作るときは、2 文字以上を 1 つの形として描けるようにしておくと、後で合わせやすくなります。

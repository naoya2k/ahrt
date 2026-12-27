# ほかの OS へ移すときのメモ(macOS)

macOS 版の作りと、まだ残っていることのメモです。macOS 版の層は `src/mac/` にあり、`main` に入っています。
全体の設計は [DESIGN.md](DESIGN.md)、効果の数値は [TUNING.md](TUNING.md) を読んでください。
ビルドの仕方は README の「ビルド」にあります。

## 進め方

- Windows 版と macOS 版は、同じ `main` で進めます。コアロジックを共有するためです。
- コアロジックに手を入れたら、Windows と macOS の両方でビルドとテストを通します。コアロジックの直しと、OS の層の変更は、コミットを分けます。
- コアロジックに `#ifdef __APPLE__` を増やすより、`Pty`・`Display`・`App` の関数の口を足すほうを選びます。

## 層の分け方

```text
OS の層 ──(キー・マウス・IME・シェルの出力)──▶ App ──▶ Pty(シェルへ送る)
                                               └─▶ Display(描く)
```

| 役割 | コアロジック側のインターフェース | Windows | macOS |
|---|---|---|---|
| シェルとの接続 | `pty.h` の `Pty` | `win32/conpty.h`(ConPTY) | `mac/unix_pty.h`(forkpty) |
| 描画と光 | `display.h` の `Display` | `win32/renderer.*`(Direct2D / DirectWrite / Direct3D 11) | `mac/renderer.*`(CoreText + Metal) |
| ウインドウ・キー・マウス・クリップボード | `app.h` の `App` の関数と `std::function` | `win32/main.cpp` | `mac/main.mm`(AppKit) |
| IME | `App::StartComposition` / `UpdateComposition` / `EndComposition` | IMM32 | `NSTextInputClient` |
| 設定の保存 | `AppSettings::Load` / `Save` / `DefaultShell` / `DefaultFont` / `DefaultWideFont` | `win32/settings_store.cpp` | `mac/settings_store.mm`(同じ形の ini) |
| 設定画面 | なし(OS の層だけで完結) | `win32/settings_dialog.cpp` | `mac/settings_dialog.mm` |
| ウインドウの画像の保存 | なし | `win32/capture.*` | `mac/capture.*` |

`App` につなぐものは、`win32/main.cpp` と `mac/main.mm` で `app.display = ...` としている所の前後にあります。
後処理のシェーダーは、`win32/renderer.cpp` の HLSL を、`mac/renderer.mm` で MSL に書き直したものです。式と順番は同じなので、片方を変えたら、もう片方も合わせてください。

## macOS 版で決めたこと

- **問い合わせへの返事:** ConPTY は端末への問い合わせに自分で答えますが、forkpty では端末が答えます。返事を送るかは `Pty::AnswersQueries` で決め(ConPTY では送らない。記録の再生中も送らない)、`VtParser::reply` が CSI 5 n / 6 n / ? 6 n / c / > c / > q と OSC 10 / 11 / 12 の ? に答えます。
- **端末の版(DA2):** xterm の 277 と名乗ります。emacs は、版が 242 以上でないと背景の色を問い合わせず、`TERM` が xterm の端末を明るい背景とみなして暗い色を選ぶためです(OSC 11 に答えると、暗い背景に合う色になる)。版を見て、emacs は modifyOtherKeys と OSC 52 のコピーも使い始めます。
- **文字の幅:** forkpty では `WidthRule::Unicode` のままです。ConPTY 用の規則は使いません。
- **子の環境:** `TERM=xterm-256color`、`COLORTERM=truecolor`、`TERM_PROGRAM=ahrt`、`TERM_PROGRAM_VERSION` を渡します。Finder から起動すると `PATH` や `LANG` がほとんど入っていないので、シェルの名前だけならログインシェルとして起動し、`LANG` が無ければ UTF-8 のものを入れます。
- **出力のスレッド:** 出力は別のスレッドで読み、`App::OnOutput` はメインスレッドで呼びます。
- **フレーム:** `CADisplayLink` で、`App::WantsFrame()` が true の間だけ描きます。描くものが無ければ合図を止め、同期出力を待っている間は `SyncWaitMs()` の時間で起きます。
- **座標:** コアロジックの座標は px です。Retina では、`CellMetrics` に画面の拡大率を掛けた px を入れます。
- **HDR(EDR):** ウインドウのある画面の `maximumPotentialExtendedDynamicRangeColorComponentValue` が 1 を超えれば、描き先を FP16 の extended linear sRGB にして EDR を頼みます。EDR では 1.0 が SDR の白なので、`hdrWhite` は `hdr.whiteScale` そのまま、`hdrPeak` はいまの余裕(`maximumExtended…`。画面の明るさで変わるので毎フレーム読む)です。`hdr.maxNits` は、SDR の白を 100 nit と見なして倍率に直します(macOS は SDR の白の nit を教えないため)。タイトルの `{hdr}` と札は、nit ではなく「×倍率」で出します。
- **ウインドウの画像の保存:** HDR では `.jxr` の代わりに `.exr` を書きます(プレビューで HDR のまま開ける)。Ultra HDR JPEG はまだ書きません。
- **既定のフォント:** `AppSettings::DefaultFont` / `DefaultWideFont` を OS の層が決めます(macOS は Menlo と Hiragino Sans)。関数の中の static から返します(別のファイルの変数の初期化から呼ばれても、順番に左右されないように)。
- **キー:** Option は、設定の `optionMeta` で Meta(`TypeAltChar`)にします(左右とも・左だけ・右だけ・しない。左右は修飾キーの機種ごとの印で見分ける)。Meta にしない Option は修飾に数えず、macOS のとおり記号の入力に使います。日本語キーボードの ¥ キーで打った ¥ は、`yenAsBackslash` でバックスラッシュにします。この 2 つは `AppSettings` にありますが、使って保存するのは macOS の層だけです。Cmd はメニューに使い、シェルへは送りません。文字キーの長押しでアクセント付き文字の候補を出さず、キーをくり返します(`ApplePressAndHoldEnabled` を AHRT の中だけ NO に)。
- **合字(リガチャ):** `Display::ShapeRun` は、文字の並びを CoreText の `CTLine` で並べ(calt・liga は既定でかかる)、文字ごとの字形がその文字だけのときと違えばその番号を返します。半角フォントで並べた所だけを使い、前の文字の字形にまとめられた文字は「何も描かない」(`kHiddenForm`)にします。合字の形は字形の番号から `CTFontDrawGlyphs` で絵にし、効果の拡大は `GlyphDraw::pivot`(合字の全体の真ん中)を支点にします。Windows の DirectWrite と同じ考え方です。
- **設定画面:** タブは 3 枚(端末、光とアニメーション、効果)です。Windows はまだ 2 枚です。
- **ウインドウとタブ:** Windows は新しいウインドウを別のプロセスで開きますが、macOS は同じプロセスの中に開きます(Dock のアイコンが 1 つ、Cmd+Q で全部、macOS のタブが使える)。`mac/main.mm` の `Term` が 1 枚ぶん(`App`・`UnixPty`・`MetalRenderer`・窓)で、`gTerms` が全部を持ちます。コアロジックは `App` を何個作ってもよいので、変えていません。新しいシェルは、元の窓のシェルの今いるフォルダ(`proc_pidinfo`)で始めます。
- **設定と窓ごとの値:** 保存する設定は `gSettings` が 1 つ持ち、各窓の `App::settings` はその写しです。Cmd± と Cmd(+Shift)+ホイールの文字の大きさ・明るさは、その窓だけの上書き(`Term::fontSize`・`toneBrightness`)で、保存しません。設定画面で文字の大きさ・明るさを変えるか、設定を読み直すと、上書きを捨てます。Windows 版の Ctrl(+Shift)+ホイールは、今は設定の値を変えます。

## 版を上げるとき(Homebrew)

macOS 版は、tap のリポジトリ `naoya2k/homebrew-ahrt` の `Formula/ahrt.rb` で配ります(0.12.0 から)。formula は `make install PREFIX=…` でアプリと起動用のスクリプトを置きます(`make install` は macOS のときだけある)。版を上げたら:

1. `src/version.h` と `MANUAL.md`・`MANUAL.ja.md` の `TERM_PROGRAM_VERSION` の例を直してコミットし、`v<版>` のタグを打って push する。
2. `curl -L https://github.com/naoya2k/ahrt/archive/refs/tags/v<版>.tar.gz | shasum -a 256` でハッシュを取る。
3. tap の `Formula/ahrt.rb` の `url` のタグと `sha256` を書き換えて push する。`tools/homebrew/ahrt.rb` にも同じものを写す。

formula の `sha256` は、そのタグの tar.gz のものなので、タグを打った後のコミットで書きます(タグの中の formula には書けない)。

## まだ残っていること

- **フレームのグラフ**(Windows の Ctrl+Shift+F11)。
- **テンキーのモード**(`ESC =` / `ESC >`)。読み捨てています。
- **同期出力の後の 20ms の待ち(`App::kSyncTail`)。** ConPTY の描画の周期に合わせたもので、macOS では要らないはずです。測って決めます。
- **足りない命令の洗い出し。** vttest などで確かめます。
- **HDR の Ultra HDR JPEG と、書き出し(`--export`)の HDR。** `--export` はウインドウを出さずに描くので、いまは SDR だけです。

## 確かめ方

- `make test`: コアロジックのテスト。コアロジックが `windows.h` を読んでいないことも確かめます(`check-core`)。AppKit などもコアロジックに入れないでください。
- **記録と再生:** `--play 記録.cast` で、同じ出力を何度でも流せます。asciinema の記録も再生できます。
- **コマの書き出し:** `--play` と `--export` で PNG を 1 コマずつ書き出せます。仮想の時計で進めるので、何度やっても同じ絵になり、Windows 版と並べて比べられます。1 フレームで進むアニメーションの時間は 50ms までなので、`--fps` を小さくしすぎると、効果の途中の絵になります(30 以上にしてください)。
- **HDR:** `--play 記録.cast --capture-at 秒,秒,…` で、再生がその位置を過ぎたフレームを保存し、最後のを保存したら終えます。HDR なら `.exr`、`-white.png`、`-peak.png`、`-nits.png`(白より明るい所が黄→赤→紫)、`.txt`(最大の明るさなど)を書きます。
- **見た目:** 動きの良し悪しは、自動では確かめられません。実際に動かして見ます。

記録には、画面に出たものが全部入ります。公開する前に、見せたくないものが無いか確かめてください。

## 守ること

- **真実と表示を分ける。** 効果は表示だけを変え、`TerminalScreen` には触れません。
- 新しいソースの先頭には `// SPDX-License-Identifier: Apache-2.0` を付けます。

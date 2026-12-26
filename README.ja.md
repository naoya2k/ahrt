# AHRT(アート)

[English](README.md) | 日本語

**AHRT** は、文字がアニメーションし、光る、Windows と macOS 用の端末エミュレータです(**A**nimated **H**DR **T**erminal)。打った文字も、プログラムの出力も、スクロールも編集も、すべてが動きます。HDR でレンダリングし、ブルーム、レンズフレア、花火が出ます。

**HDR ディスプレイがなくても使えます。** 光の計算は AHRT の中で HDR で行い、ふつうのディスプレイに合わせて出力します。HDR ディスプレイなら、さらに明るく光ります。

<p align="center">
  <img src="doc/images/hero4.webp" alt="AHRT: 1文字打つごとに花火が出て、ls の出力が光って現れ、vim のページ送りが滑らかに流れる" width="512">
</p>

派手に動きますが、中身はふつうの端末です。bash、PowerShell、cmd、WSL(macOS ではログインシェル)が動き、emacs や less などの全画面アプリもそのまま使えます。アニメーションは見た目だけのもので、画面に出る内容やコピーした結果は、ふつうの端末と変わりません。

## 何が違うのか

端末には、文字の並んだ升目が上書きされていくことしか分かりません。中で動くアプリも、アニメーションのことは何も考えずに作られています。しかも Windows の ConPTY は、すべてを画面の差分に直して送ってきます。文字の挿入は「行の残りの書き直し」に、スクロールは「あちこちのセルの上書き」になって届きます。

AHRT は、その差分から**実際に何が起きたのか**を推定して動かします。

- **文字を1つずつ見分ける。** 書かれた文字の1つ1つに ID を振るので、新しい文字と、移動しただけの文字を見分けられます。
- **編集すると、文字がスライドする。** 行の途中で挿入・削除すると、行の残りは打ち直されたように光るのではなく、スライドアニメーションで動きます。
- **書き直しからスクロールを見つける。** エディタが画面を書き直してページを送っても、何行ずれたかを推定してスライドさせます。モードラインは動きません。
- **入力と出力を見分ける。** 1文字の入力、短い出力、大量の出力に、それぞれ違う効果をつけます。
- **カーソルがちらつかない。** ConPTY が画面を書き直す途中の、一瞬の移動は無視し、矢印キーの押しっぱなしには滑らかに付いていきます。

## 見た目

### 入力

1文字打つたびに、文字が2倍の大きさで飛び出し、虹色に光って、小さな花火を散らします。火花は HDR の加算合成で描くので、重なった所ほど明るく光ってにじみます。

<p align="center"><img src="doc/images/typing.png" alt="打った文字から花火が散り、ブルームで光る" width="640"></p>

1回の打鍵をコマ送りで見ると、白い閃光、火花が広がって消えていく様子、虹色から元の白へ戻る様子が分かります(下の数字はキーを押してからの時間)。

<p align="center"><img src="doc/images/keystroke-strip.png" alt="1回の打鍵の0〜398msのコマ: 白い閃光、紫の火花が広がる、文字が虹色を経て白に戻る" width="100%"></p>

静かにしたいときは、虹色、花火、レンズフレアを[それぞれ切れます](doc/MANUAL.ja.md#設定画面)。打ち終えると光るキーワードを足すこともできます。

### 出力

1行の出力は、左から右へ波のように、火花を散らしながら現れます。大量の出力は一度白く光って落ち着くだけなので、`ls` や `cat` がうるさくなりません。

### 合字(リガチャ)

<p align="center"><img src="doc/images/ligature-animation.webp" alt="-> や != を打つと、2文字が少し離れて止まり、火花と虹色の光とともに一気にくっついて合字になる。間に空白を入れると、左右に離れる" width="396"></p>

Cascadia Code や Fira Code のような合字のあるフォントでは、`->` `=>` `!=` `===` `<=` などを、つながった形で描きます。打っている途中で合字ができると、合体アニメーションが表示されます。

### 編集とスクロール

行の途中に文字を入れると、行の残りが打ち直されたように光るのではなく、右へスライドして押しのけられます。スクロールでも、行が範囲の外へ流れ去り、外からスライドして入ってきます。

<p align="center"><img src="doc/images/edit.gif" alt="行の途中に文字を挿入すると、右側の文字列がスライドしてずれる" width="640"></p>

### ベル

ベルは、カーソルの位置の強い光が起こすレンズフレアと、フィルムカメラのような暖色の光漏れで知らせます。
続いて爆風が届き、画面が手前へ膨らんでゆがみ、二重にぶれながら元に戻ります(設定でオフにできます)。

<p align="center"><img src="doc/images/bell-anime2.webp" alt="ベル: 強い光とレンズフレアの後、爆風で画面がゆがみ、元に戻る" width="600"></p>

### 光る絵文字

絵文字はカラーで描きます。そのうち、それ自体が光るもの(🌞 💡 🔥 ⭐ ✨ ⚡ など)は、出た瞬間に HDR で明るく光り、ブルームとレンズフレアを起こします。炎はゆらめき、星はきらめき、稲妻は一瞬だけ強く光ります。✅ ❌ は、テストの結果に気づけるよう一瞬だけ光ります。光は2秒ほどで落ち着いて元の色に戻るので、絵文字の多いプロンプトでも読みにくくなりません。絵文字から出る花火は、その絵文字の色です(🍓 なら赤と緑、🌊 なら青と白)。

<p align="center"><img src="doc/images/emoji-strip.png" alt="絵文字の行の0〜2.3秒: 光る絵文字が光って落ち着き、✅ ❌ が一瞬光り、絵文字の色の火花が散る" width="528"></p>

### HDR ディスプレイでの表示

ここまでの画像は、すべてふつうの SDR で撮ったものです。HDR ディスプレイがなくても、このように光ります。

Windows の HDR をオンにしたディスプレイでは、AHRT は HDR で出力します。ふつうの文字は Windows の「SDR コンテンツの明るさ」のままで、太字・花火・ベルだけが**画面の白より実際に明るく**光ります。ディスプレイの最大輝度まで使い、白飛びせずに色が残ります。

<table align="center">
<tr>
<td align="center"><img src="doc/images/hdr-sdr.png" alt="HDR のデモ画面を SDR で表示したもの: 太字はブルームで光るが、芯は白で頭打ち" width="280"></td>
<td align="center"><img src="doc/images/hdr-ultrahdr.jpg" alt="同じ画面を HDR で表示し、Ultra HDR JPEG で保存したもの: HDR の画面では太字が白より明るい" width="280"></td>
<td align="center"><img src="doc/images/hdr-nits.png" alt="HDR 出力の輝度マップ: ふつうの文字は灰色(SDR の白以下)、太字は橙〜紫(白より明るい)" width="280"></td>
</tr>
<tr>
<td align="center">SDR</td>
<td align="center">HDR(Ultra HDR JPEG)</td>
<td align="center">HDR 出力の輝度マップ</td>
</tr>
</table>

真ん中の画像は Ultra HDR JPEG です。HDR ディスプレイで Chrome か Edge を使って見ると、太字がページの白より明るく光ります。右の図では、橙・赤・紫の所が SDR の白より明るい部分です。

### 明るくても、読みやすい

ふつうの文字は光らせません。白を超えて光るのは、現れた瞬間の文字、花火、ベルのような一瞬の出来事だけです。光が多いときは、目が慣れるように画面全体が少しだけ暗くなります。光はリニアで計算し、**太字は線を太くせず、光で表します**。**Ctrl+Shift+ホイール**で、光そのものの明るさを変えられます(暗いディスプレイやプロジェクターへ移したときに)。

### 日本語入力

IME の変換中の文字列は、端末の中のカーソルの位置に描きます。後ろの文字はスライドしてよけ、読みの下線には光が走り、変換中の文節は明滅します。

<p align="center"><img src="doc/images/ime.gif" alt="IME の変換中の文字列を端末の中に描く" width="640"></p>

### 端末としても、しっかり

- 256色と TrueColor、太字、斜体、色のつく5種類の下線、カラーの絵文字、全角文字
- マウスの通知、ブラケットペースト、同期出力、代替画面、修飾つきの特殊キー
- 10,000 行のスクロールバッファと、光るミニマップ
- mintty と同じコピーと貼り付け。OSC 52 で、ssh の先の emacs、vim、tmux からのコピーも届く
- プログラムの実行中に閉じようとすると、確かめる
- 操作を asciicast(`.cast`)で記録して再生し、動画用のコマに書き出せる
- 右 Ctrl を押している間は、スローモーション

結合文字(濁点の合成など)には、まだ対応していません。くわしくは[使い方](doc/MANUAL.ja.md)にあります。

## インストール

### Windows

1. [Releases](https://github.com/naoya2k/ahrt/releases) から `ahrt-<版>-win-x64.zip` をダウンロードし、好きな場所に展開します。インストールは要りません。設定は `%APPDATA%\ahrt\settings.ini` に保存します。
2. `ahrt.exe` を起動します。exe にコード署名をしていないので、Windows SmartScreen が「Windows によって PC が保護されました」と出すことがあります。そのときは「詳細情報」→「実行」を押します。
3. Cygwin が入っていれば Cygwin の bash(`C:\cygwin64\bin\bash.exe --login -i`)、無ければ PowerShell で起動します。PowerShell でも動きますが、アニメーションが映えるのは emacs、less、top、rogue などのゲームといった Unix 系の端末アプリなので、Cygwin か WSL があるとより楽しめます。別のシェル(`pwsh.exe`、`cmd.exe`、`wsl.exe` など)にするには、設定画面(Alt+Space →「設定」)の「起動するシェル」で選んで保存するか、引数で指定します(例: `ahrt.exe wsl.exe ~`)。

必要環境は Windows 10 1809 以降(64ビット)と、Direct3D 11 が動く GPU です。HDR ディスプレイは必須ではありません。

### macOS

macOS 14 以降と、Metal が動く Mac が必要です。ビルド済みのアプリは配っていません。Homebrew が、その Mac でビルドします(署名や公証は要りません)。

```bash
brew tap naoya2k/ahrt
brew trust naoya2k/ahrt     # Homebrew は、信頼すると言った tap しか読み込まない
brew install ahrt
```

入れたら、端末で `ahrt` と打つか、Homebrew の案内のとおり /Applications にリンクを置いて起動します(`ln -sf "$(brew --prefix)/opt/ahrt/AHRT.app" /Applications/AHRT.app`)。新しい版にするには `brew upgrade ahrt` です。

## ビルド

Windows では、Cygwin の `make` と MinGW-w64(`x86_64-w64-mingw32-g++`、C++20)が必要です。

```bash
make          # bin/ahrt.exe をビルドする
make run      # ビルドして起動する
make test     # コアロジックのテスト(bin/screen_test.exe)をビルドして実行する
make replay   # 記録の再生ツール(bin/replay.exe)をビルドする
make dist     # 配布用に、exe とライセンス・著作権表示を bin/dist/ にまとめる
make clean    # 作ったもの(bin/)を消す
```

macOS では、Xcode Command Line Tools(`xcode-select --install`。`clang++` と `make`)が必要です。同じ Makefile が macOS を見分けます。

```bash
make                    # bin/AHRT.app をビルドする
make test               # コアロジックのテストをビルドして実行する
open bin/AHRT.app       # 起動する
make install PREFIX="$HOME/Applications/ahrt"   # AHRT.app と、起動用の ahrt(bin/ に)を置く
```

## ドキュメント

- [使い方](doc/MANUAL.ja.md): 設定、キー、起動時の引数、記録と動画用の書き出し、HDR の絵の保存、macOS での違い、端末機能の一覧
- [設計メモ](doc/DESIGN.md): 仕組み、スクロールの推定の規則、ファイル構成、ConPTY の癖、不具合の調べ方
- [効果の数値](doc/TUNING.md): `[tuning]` で変えられる値の一覧
- [発明メモ](doc/INVENTIONS.md): 中で使っている工夫の記録
- [macOS 版の作り](doc/PORTING.md)

## 開発について

AHRT は、実験ではなく、私が毎日の仕事で使うために作っている端末です。コードの多くは AI ツールを使って書き、一部は自分で書き換えています。何を作るか、どう動き、どう見えるべきかは私が決めています。毎日使いながら、違和感のある所を見つけては記録し、しっくりくるまで調整しています。

コードは、脆弱性の確認も含めて一部は見直していますが、全部ではありません。問題を見つけたら、Issue で知らせてください。

## ライセンス

[Apache License 2.0](LICENSE) です。著作権表示は [`NOTICE`](NOTICE) にあります。ソースの各ファイルの先頭には `SPDX-License-Identifier: Apache-2.0` を入れています。exe に入る MinGW-w64 などのランタイムの著作権表示は [`third_party/`](third_party/README.md) にあります。

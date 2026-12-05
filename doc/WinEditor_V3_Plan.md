# WinEditor プロジェクト状況メモ

## 目的

既存エディタと同じ編集機能を追うのではなく、

- 文字入力アニメーション
- 削除アニメーション
- シンタックスハイライト連動アニメーション
- トークン意味変化アニメーション

を研究するための軽量Windowsエディタを作る。

---

## 現在の方針

内部構造は以下。

TextBuffer
↓
Layout
↓
VisualDocument
↓
Renderer

TextBufferは真実のみ保持する。

Visual層は表示上の状態を保持する。

アニメーション状態はTextBufferへ入れない。

---

## TextBuffer

文字ごとにGlyphIdを持つ。

```cpp
using GlyphId = uint64_t;

struct Cell {
    GlyphId id;
    char32_t ch;
};
```

改行は

```cpp
std::vector<std::vector<Cell>>
```

で保持。

---

## VisualGlyph

```cpp
struct VisualGlyph {
    GlyphId id;
    char32_t ch;

    float x;
    float y;

    float targetX;
    float targetY;

    bool dead;

    AnimationTrack anim;
};
```

GlyphIdでTextBufferと関連付ける。

(row,col)では管理しない。

---

## AnimationTrack

```cpp
struct GlowTrack {
    float ageMs;
    bool active;
};

struct ScaleTrack {
    float current;
    float target;
};

struct FadeTrack {
    float alpha;
};
```

目的は以下。

- Glow = 発光
- Scale = 拡大縮小
- Fade = 削除演出

今後は必要に応じて追加。

---

## GlyphId方式の狙い

例えば

abc

の先頭へ

X

を挿入した場合。

a,b,c の GlyphId は変わらない。

位置だけ変わる。

すると

```cpp
glyph.x += (glyph.targetX - glyph.x) * 0.4f;
```

で自然なスライドが可能。

---

## 現在好みのパラメータ

```cpp
cellW = 8;
cellH = 22;
```

フォント:

```cpp
Consolas 18
```

原点:

```cpp
(0,0)
```

追従速度:

```cpp
0.4f
```

---

## Glowの方針

過去案:

```cpp
glow *= 0.82f;
```

却下。

理由:

色変化が非線形になるため。

採用方針:

```cpp
ageMs += dt;
```

描画時:

```cpp
Rainbow(ageMs * k)
```

発光寿命:

約280ms

---

## FontCache

毎フレーム

```cpp
CreateFontW()
```

しない。

```cpp
class FontCache
```

でサイズ毎に保持。

```cpp
HFONT Get(int size)
```

で取得。

---

## BackBuffer

チラツキ対策として必須。

```text
描画
↓
メモリDC
↓
BitBlt
↓
画面
```

を採用。

InvalidateRect は

```cpp
FALSE
```

を使う。

---

## 現在確認済み機能

- Win32ウィンドウ
- UTF-32系内部表現
- 文字入力
- Backspace
- Enter
- 左右移動
- 上下移動
- GlyphId
- 挿入アニメ
- 削除アニメ
- FontCache試作

---

## 次にやるべきこと

優先度A

- FontCache + BackBuffer + ageMs版を統合
- V3をビルド成功させる

優先度B

- VisualDocumentクラス導入
- VisualDocument::Tick()
- VisualDocument::Relayout()
- VisualDocument::Draw()

優先度C

- 削除時に右側文字がスライド
- 行挿入アニメ
- 行結合アニメ

優先度D

- Tokenizer
- Keyword認識
- static完成時発光

優先度E

- コメント開始/終了アニメ
- 意味変化アニメーション

---

## 将来構想

```text
TextBuffer
↓
Tokenizer
↓
VisualDocument
↓
Renderer
```

最終的には

- 予約語発光
- コメント変化演出
- エラー出現演出
- 検索ヒット演出

などを実装する。

// SPDX-License-Identifier: Apache-2.0
// pty.h — シェルとつなぐ疑似端末の、コアロジック(App)から見た顔。
// 起動と、シェルの出力の受け取りは OS の層が行う(Windows では ConPTY。win32/conpty.h)。
// 出力は App::OnOutput へ渡す
#pragma once
#include "unicode.h"
#include <string>
#include <vector>

class Pty {
public:
    virtual ~Pty() = default;
    // キー入力などをシェルへ送る
    virtual void Write(const std::string& bytes) = 0;
    // 端末の大きさを伝える(シェルは描き直して送ってくる)
    virtual void Resize(int columns, int rows) = 0;
    // 疑似端末そのものが覚えているモードを戻す(端末のリセットのとき)。
    // Windows: ConPTY の中のアプリが出した win32-input-mode(CSI ? 9001 h)を切る
    virtual void ResetModes() {}
    // 出力の文字の幅の数え方(端末の画面も同じ数え方にしないと、列がずれる)。
    // 既定は Unicode の規則(forkpty など)。Windows の ConPTY は ConPty の規則
    virtual WidthRule Widths() const { return WidthRule::Unicode; }
    // 端末への問い合わせ(カーソルの位置 CSI 6 n、端末の種類 CSI c など)に、端末が自分で答えるか。
    // Windows の ConPTY は自分で答えるので false(二重に答えないように)。forkpty では true
    virtual bool AnswersQueries() const { return false; }
    // シェルのほかに、この疑似端末につながって動いているプログラムの名前(UTF-8)。裏で動かしたものも入る。
    // 端末から切り離したもの(setsid、ssh-agent など。閉じても残る)は入らない。閉じる前の確認に使う
    virtual std::vector<std::string> RunningPrograms() { return {}; }
};

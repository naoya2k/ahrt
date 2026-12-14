// SPDX-License-Identifier: Apache-2.0
// pty.h — シェルとつなぐ疑似端末の、中核(App)から見た顔。
// 起動と、シェルの出力の受け取りは OS の層が行う(Windows では ConPTY。win32/conpty.h)。
// 出力は App::OnOutput へ渡す
#pragma once
#include <string>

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
};

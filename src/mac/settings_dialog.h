// SPDX-License-Identifier: Apache-2.0
// settings_dialog.h — 設定画面(macOS。開いたまま端末を使って、効果を確かめられる)。
// 中身と並びは Windows の win32/settings_dialog.* と同じ: タブ「端末」と「光とアニメーション」、保存・既定に戻す・閉じる
#pragma once
#include "../settings.h"
#include <functional>

struct SettingsDialogHooks {
    std::function<void()> changed;              // 値が変わった(すぐに反映する)
    std::function<void()> resetTerminal;        // 「端末のリセット」が押され、確かめられた
    std::function<void()> titleFormatChanged;   // タイトルの形を書き換えた(1 文字ごと)
    std::function<void(int& columns, int& rows)> currentSize;   // いまの端末の桁数・行数
};

// 「端末をリセットしますか?」と確かめる(設定画面のボタンと、メニューから)。OK なら true
bool ConfirmResetTerminal();
// 実行中のプログラム(名前を並べた文字列)があるのに閉じてよいか聞く
bool ConfirmClose(NSString* programs);

// 設定画面を開く(もう開いていれば前に出す)。settings は開いている間ずっと書き換えられる。
// 変えた値はすぐに反映するが、ファイルに保存するのは「保存」を押したときだけ
void OpenSettingsDialog(AppSettings* settings, SettingsDialogHooks hooks);
// 設定画面の外(Cmd+ホイールなど)で設定を変えたとき: 開いていれば、つまみと「未保存」の表示を合わせる
void RefreshSettingsDialog();
bool SettingsDialogOpen();

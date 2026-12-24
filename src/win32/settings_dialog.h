// SPDX-License-Identifier: Apache-2.0
// settings_dialog.h — 設定画面(モードレスのダイアログ。開いたまま端末を使って、効果を確かめられる)
#pragma once
#include "win32.h"   // windows.h の前に _WIN32_WINNT を決める
#include "../settings.h"

// Cygwin の bash(既定のシェルと、設定画面のシェルの候補に使う。settings_store.cpp)
extern const wchar_t* const kCygwinBash;
#include <functional>

struct SettingsDialogHooks {
    std::function<void()> changed;         // 値が変わった(すぐに反映する)
    // 選べるフォントの一覧: 半角(等幅)と、全角(日本語が入っている)。開いたときに1回呼ぶ
    std::function<void(std::vector<std::wstring>& mono, std::vector<std::wstring>& japanese)> listFonts;
    std::function<void()> resetTerminal;   // 「端末のリセット」が押され、確認された
    std::function<void()> titleFormatChanged;   // タイトルの形を書き換えた(1文字ごと。タイトルだけ付け直す)
    std::function<void(int& columns, int& rows)> currentSize;   // いまの端末の桁数・行数
};

// 「端末をリセットしますか?」と確かめる(設定画面のボタンと、システムメニューから)。OK なら true
bool ConfirmResetTerminal(HWND owner);
// 実行中のプログラム(名前を並べた文字列)があるのに閉じてよいか聞く
bool ConfirmClose(HWND owner, const std::wstring& programs);

// 設定画面を開く(もう開いていれば前に出す)。settings は開いている間ずっと書き換えられる。
// 変えた値はすぐに反映するが、ファイルに保存するのは「保存」を押したときだけ
void OpenSettingsDialog(HWND owner, AppSettings* settings, SettingsDialogHooks hooks);

// 設定画面の外(Ctrl+ホイールなど)で設定を変えたとき: 開いていれば、つまみと「未保存」の表示を合わせる
void RefreshSettingsDialog();
// 設定画面が開いているか
bool SettingsDialogOpen();

// メッセージループから呼ぶ: 設定画面のキー操作(Tab、Esc など)なら処理して true
bool SettingsDialogMessage(MSG* message);

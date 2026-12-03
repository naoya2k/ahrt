// settings_dialog.h — 設定画面(モードレスのダイアログ。開いたまま端末を使って、効果を確かめられる)
#pragma once
#include "settings.h"   // common.h(windows.h の前に _WIN32_WINNT を決める)を先に
#include <functional>

struct SettingsDialogHooks {
    std::function<void()> changed;         // 値が変わった(すぐに反映する)
    std::function<void()> resetTerminal;   // 「端末のリセット」が押され、確認された
};

// 設定画面を開く(もう開いていれば前に出す)。settings は開いている間ずっと書き換えられる。
// 閉じるときに設定を保存する
void OpenSettingsDialog(HWND owner, AppSettings* settings, SettingsDialogHooks hooks);

// メッセージループから呼ぶ: 設定画面のキー操作(Tab、Esc など)なら処理して true
bool SettingsDialogMessage(MSG* message);

// SPDX-License-Identifier: Apache-2.0
// lang.h — 画面に出す言葉(設定画面・システムメニュー・札・知らせ)を、日本語か英語かで選ぶ。
// 端末に流れる文字や、アプリが出す文字には関わらない
#pragma once
#include "win32.h"
#include "../settings.h"

// いまの言語の設定(AppSettings::language)。起動時と、設定を変えたときに main.cpp が入れる
inline int g_language = AppSettings::kLanguageAuto;

// 英語で出すか。自動なら、Windows の表示言語が日本語のときだけ日本語にする
inline bool UseEnglish() {
    if(g_language == AppSettings::kLanguageJapanese) return false;
    if(g_language == AppSettings::kLanguageEnglish) return true;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_JAPANESE;
}

// 日本語と英語の組から、いまの言語のほうを選ぶ
inline const wchar_t* Tr(const wchar_t* ja, const wchar_t* en) { return UseEnglish() ? en : ja; }

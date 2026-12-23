// SPDX-License-Identifier: Apache-2.0
// lang.h — 画面に出す言葉(メニュー・札・知らせ)を、日本語か英語かで選ぶ(macOS)
#pragma once
#import <Foundation/Foundation.h>
#include "../settings.h"

// いまの言語の設定(AppSettings::language)。起動時と、設定を読み直したときに main.mm が入れる
inline int g_language = AppSettings::kLanguageAuto;

// 英語で出すか。自動なら、macOS の優先する言語の先頭が日本語のときだけ日本語にする
inline bool UseEnglish() {
    if(g_language == AppSettings::kLanguageJapanese) return false;
    if(g_language == AppSettings::kLanguageEnglish) return true;
    NSString* first = NSLocale.preferredLanguages.firstObject;
    return !(first && [first hasPrefix:@"ja"]);
}

inline NSString* Tr(NSString* ja, NSString* en) { return UseEnglish() ? en : ja; }

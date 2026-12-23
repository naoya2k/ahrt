// SPDX-License-Identifier: Apache-2.0
// keywords.h — よく使われるプログラミング言語の予約語(キーワード)の一覧
//
// シンタックスハイライトで色が付け直されたとき、その単語がキーワードなら虹色に光らせる(animation.cpp)。
// 端末はアプリが何の言語を表示しているかを知らないので、言語を区別せずに1つの一覧にまとめる。
// 大文字・小文字は区別する(C の `if` と、SQL のように大文字で書く言語の `SELECT` は別々に載せる)。
#pragma once
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace keywords_detail {
// 並べ替え済みでなくてよい(最初の呼び出しで並べ替える)
inline constexpr std::string_view kList[] = {
    // C / C++
    "alignas", "alignof", "auto", "bool", "break", "case", "catch", "char", "char8_t", "char16_t",
    "char32_t", "class", "co_await", "co_return", "co_yield", "concept", "const", "consteval",
    "constexpr", "constinit", "const_cast", "continue", "decltype", "default", "delete", "do",
    "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float",
    "for", "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new",
    "noexcept", "nullptr", "operator", "private", "protected", "public", "register",
    "reinterpret_cast", "requires", "restrict", "return", "short", "signed", "sizeof", "static",
    "static_assert", "static_cast", "struct", "switch", "template", "this", "thread_local", "throw",
    "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void",
    "volatile", "wchar_t", "while", "override", "final", "NULL",
    "include", "define", "ifdef", "ifndef", "endif", "elif", "undef", "pragma",
    // Python
    "and", "as", "assert", "async", "await", "def", "del", "except", "finally", "from", "global",
    "import", "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "with", "yield",
    "None", "True", "False", "self", "match",
    // JavaScript / TypeScript
    "function", "let", "var", "of", "instanceof", "typeof", "undefined", "null", "extends",
    "implements", "interface", "super", "debugger", "type", "readonly", "declare", "keyof",
    "abstract", "any", "unknown", "never", "string", "number", "boolean", "symbol", "bigint",
    // Rust
    "fn", "impl", "mod", "mut", "pub", "crate", "trait", "where", "loop", "ref", "move", "dyn",
    "unsafe", "Self", "use", "match", "Some", "Ok", "Err",
    // Go
    "chan", "defer", "fallthrough", "func", "go", "map", "package", "range", "select",
    // Java / C#
    "byte", "synchronized", "throws", "transient", "native", "strictfp", "package",
    "foreach", "lock", "object", "out", "params", "sealed", "base", "event", "internal",
    // シェル
    "then", "fi", "esac", "done", "until", "elif", "local",
    // Ruby / Lua / Perl
    "begin", "end", "elsif", "unless", "module", "require", "nil", "my", "sub", "local",
    "repeat", "then",
    // Lisp
    "defun", "defvar", "defmacro", "defcustom", "setq", "progn", "cond", "when", "lambda", "let*",
    "dolist", "dotimes", "interactive",
    // SQL
    "SELECT", "FROM", "WHERE", "INSERT", "UPDATE", "DELETE", "CREATE", "TABLE", "JOIN", "ORDER",
    "GROUP", "BY", "AND", "OR", "NOT", "NULL", "INTO", "VALUES", "SET",
};
}

// word がキーワードか(大文字・小文字を区別する)
inline bool IsKeyword(std::string_view word) {
    static const auto sorted = [] {
        std::array<std::string_view, std::size(keywords_detail::kList)> a{};
        std::copy(std::begin(keywords_detail::kList), std::end(keywords_detail::kList), a.begin());
        std::sort(a.begin(), a.end());
        return a;
    }();
    return std::binary_search(sorted.begin(), sorted.end(), word);
}

// 利用者が足したキーワード(settings.ini の keywords)を、空白かコンマで区切って読む。
// 使えるのは空白とコンマ以外の ASCII の文字(`apt-get` や `TODO:` のような記号入りもよい)。
// それ以外の文字(日本語など)が入った語と、1文字だけの語は飛ばす
inline std::vector<std::string> ParseKeywords(std::wstring_view text) {
    std::vector<std::string> words;
    std::string word;
    bool usable = true;
    auto flush = [&] {
        if(usable && word.size() >= 2 && std::find(words.begin(), words.end(), word) == words.end()) words.push_back(word);
        word.clear();
        usable = true;
    };
    for(wchar_t c : text) {
        if(c == L' ' || c == L'\t' || c == L',') flush();
        else if(c > L' ' && c < 0x7F) word += (char)c;
        else usable = false;
    }
    flush();
    return words;
}

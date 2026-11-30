#!/usr/bin/env bash
# 画面の論理テスト(ウィンドウ無し)。te/ 直下から ./tests/run_tests.sh で実行する
set -eu
cd "$(dirname "$0")"
x86_64-w64-mingw32-g++ -std=c++20 -O1 -Wall -Wextra screen_test.cpp ../animation.cpp -lgdi32 -o screen_test.exe
./screen_test.exe

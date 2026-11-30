#!/usr/bin/env bash
set -eu
x86_64-w64-mingw32-g++ -static -std=c++20 -O2 -Wall -Wextra -municode -mwindows \
    main.cpp animation.cpp -limm32 -o vtterm.exe

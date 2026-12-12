#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# hdr-demo.sh — HDR の見え方を確かめる・見せるための画面を出す
#
# ふつうの文字、白い太字、色のついた太字を並べて出す。HDR では太字が画面の白より本当に明るく光り、
# 色のついた太字は色を保ったまま明るくなる(SDR ではブルームで白っぽく光る)。
# AHRT の Ctrl+Shift+F12 で撮ると、-nits.png で白より明るい所が分かる。
#
#   bash tools/hdr-demo.sh

e=$'\e'
n="${e}[0m"; b="${e}[1m"
red="${e}[31m"; grn="${e}[32m"; yel="${e}[33m"; blu="${e}[34m"; mag="${e}[35m"; cyn="${e}[36m"
bred="${e}[91m"; bgrn="${e}[92m"; byel="${e}[93m"; bblu="${e}[94m"; bmag="${e}[95m"; bcyn="${e}[96m"

clear
printf '%s\n' "${b}AHRT  ·  HDR demo${n}"
printf '%s\n' "ordinary text stays at SDR white; ${b}bold text glows brighter than white${n}."
echo
printf '%s\n' "${cyn}~/work/term)${n} make test"
printf '%s\n' "  compiling src/screen.cpp ... ok"
printf '%s\n' "  compiling src/win32/renderer.cpp ... ok"
printf '%s\n' "  ${b}${grn}PASS${n}  128 tests        ${b}${yel}WARN${n}  2 deprecated"
printf '%s\n' "  ${b}${red}FAIL${n}  hdr_badge: expected ${b}418 nit${n}, got 240 nit"
echo
printf '%s\n' "${cyn}~/work/term)${n} git diff --stat"
printf '%s\n' "  src/win32/renderer.cpp | 42 ${b}${grn}++++++++++++${n}${b}${red}----${n}"
printf '%s\n' "  src/win32/capture.cpp  | 96 ${b}${grn}++++++++++++++++++++${n}"
echo
printf '%s\n' "${b}        normal    bold      bright    bright bold${n}"
row() {   # row 名前 色 明るい色
    printf '%s\n' "  $(printf '%-6s' "$1")${2}Sample${n}    ${b}${2}Sample${n}    ${3}Sample${n}    ${b}${3}Sample${n}"
}
row red "$red" "$bred"
row yellow "$yel" "$byel"
row green "$grn" "$bgrn"
row cyan "$cyn" "$bcyn"
row blue "$blu" "$bblu"
row purple "$mag" "$bmag"
printf '%s\n' "  white Sample    ${b}Sample${n}    ${e}[97mSample${n}    ${b}${e}[97mSample${n}"
echo

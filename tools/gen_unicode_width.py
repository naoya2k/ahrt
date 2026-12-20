# SPDX-License-Identifier: Apache-2.0
# gen_unicode_width.py — 文字の幅の表(src/unicode_width.h)を、Python の unicodedata から作る。
#   使い方:  python3 tools/gen_unicode_width.py > src/unicode_width.h
# 表は手で直さない。Unicode の新しい版に合わせるときは、新しい Python で作り直す。
#
#   kWideRanges  East Asian Width が W(全角)か F(全角英数など)の文字。2 桁
#   kZeroRanges  幅 0 の文字(Unicode の規則でだけ使う): 結合文字(Mn / Me)、書式の文字(Cf。ただし
#                ソフトハイフンと、数字の前に置いて見える Arabic などの記号は除く)、ハングルの字母の
#                中声と終声(1160..11FF、D7B0..D7FF。前の初声と1つの字になる)
import sys
import unicodedata as u

VISIBLE_CF = {0x00AD, 0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605, 0x06DD, 0x070F,
              0x0890, 0x0891, 0x08E2, 0x110BD, 0x110CD}


def ranges(cps):
    out = []
    for cp in cps:
        if out and out[-1][1] == cp - 1:
            out[-1][1] = cp
        else:
            out.append([cp, cp])
    return out


def main():
    wide, zero = [], []
    for cp in range(0x300, 0x110000):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        ch = chr(cp)
        cat = u.category(ch)
        if cat in ("Mn", "Me") or (cat == "Cf" and cp not in VISIBLE_CF) or \
           0x1160 <= cp <= 0x11FF or 0xD7B0 <= cp <= 0xD7FF:
            zero.append(cp)
        if u.east_asian_width(ch) in ("W", "F"):
            wide.append(cp)
    w = sys.stdout.write
    w("// SPDX-License-Identifier: Apache-2.0\n")
    w("// unicode_width.h — 文字の幅の表。tools/gen_unicode_width.py が作る(手で直さない)\n")
    w(f"// Unicode {u.unidata_version}(Python の unicodedata)\n")
    w("#pragma once\n\n")
    for name, cps in (("kWideRanges", wide), ("kZeroRanges", zero)):
        rs = ranges(cps)
        w(f"inline constexpr char32_t {name}[][2] = {{\n")
        for i in range(0, len(rs), 4):
            w("    " + " ".join(f"{{0x{a:X}, 0x{b:X}}}," for a, b in rs[i:i + 4]) + "\n")
        w("};\n\n")


main()

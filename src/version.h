// SPDX-License-Identifier: Apache-2.0
// version.h — AHRT のバージョン(ここだけを書き換える)。ahrt.rc のバージョン情報と、プログラムの両方から使う
#pragma once

#define AHRT_VERSION_MAJOR 0
#define AHRT_VERSION_MINOR 12
#define AHRT_VERSION_PATCH 0

#define AHRT_STRINGIFY2(x) #x
#define AHRT_STRINGIFY(x) AHRT_STRINGIFY2(x)
#define AHRT_VERSION_STRING \
    AHRT_STRINGIFY(AHRT_VERSION_MAJOR) "." AHRT_STRINGIFY(AHRT_VERSION_MINOR) "." AHRT_STRINGIFY(AHRT_VERSION_PATCH)

# Makefile — Cygwin の make と MinGW-w64 でビルドする
#
#   make          bin/ahrt.exe をビルドする(Direct2D / DirectWrite を使う)
#   make run      ビルドして起動する
#   make test     コアロジックのテスト(bin/screen_test.exe)をビルドして実行し、コアロジックが windows.h を読んでいないか確かめる
#   make replay   記録の再生ツール(bin/replay.exe)をビルドする
#   make hdrprobe 画面の明るさを nit で測るツール(bin/hdrprobe.exe。HDR の確かめ用)をビルドする
#   make jxr2uhdr HDR の .jxr を Ultra HDR JPEG に直すツール(bin/jxr2uhdr.exe。配布にも入れる)をビルドする
#   make dist     配布用に、exe とライセンス・著作権表示を bin/dist/ にまとめる
#   make zip      bin/dist/ を、Release に添付する zip(bin/ahrt-<版>-win-x64.zip)にする
#   make clean    作ったもの(bin/)を消す
#
# macOS では、make で bin/AHRT.app を作る。make install PREFIX=<dir> で <dir>/AHRT.app と <dir>/bin/ahrt
# (アプリを起動するスクリプト)を置く(Homebrew の formula が使う。Windows には install は無い)
#
# ソースは src/(OS に依らないコアロジック)と src/win32/(Windows の層)、テストは tests/、作ったものはすべて bin/ に置く。
# .cpp は1つずつ .o にしてからリンクする(bin/obj/)。変わったファイルと、それが読むヘッダが変わったファイルだけを
# コンパイルし直す(どのヘッダを読むかは、コンパイルのときに -MMD で .d に書き出したものを使う)。
# make -j8 のようにすると並べてコンパイルする。

# macOS では clang++ で、Metal / AppKit の層(src/mac/)と bin/AHRT.app を作る
UNAME    := $(shell uname -s)
CXX      := x86_64-w64-mingw32-g++
WINDRES  := x86_64-w64-mingw32-windres
CXXFLAGS := -std=c++20 -Wall -Wextra
# -static: MinGW の DLL(libstdc++-6.dll など)が無くても動くようにする
LDFLAGS  := -static
ifeq ($(UNAME),Darwin)
CXX      := clang++
LDFLAGS  :=
endif

SRC      := src
WIN      := $(SRC)/win32
BIN      := bin
OBJ      := $(BIN)/obj

APP      := $(BIN)/ahrt.exe
TEST     := $(BIN)/screen_test.exe
REPLAY   := $(BIN)/replay.exe
HDRPROBE := $(BIN)/hdrprobe.exe
JXR2UHDR := $(BIN)/jxr2uhdr.exe
RES      := $(BIN)/ahrt.res.o
ifeq ($(UNAME),Darwin)
BUNDLE   := $(BIN)/AHRT.app
APP      := $(BUNDLE)/Contents/MacOS/ahrt
endif

.PHONY: all run test check-core replay hdrprobe jxr2uhdr dist zip clean

all: $(APP)

# コアロジック(OS に依らない。src/)と、Windows の層(src/win32/)
CORE_SRC := $(addprefix $(SRC)/,app.cpp animation.cpp recorder.cpp cast.cpp)
WIN_SRC  := $(addprefix $(WIN)/,main.cpp renderer.cpp settings_dialog.cpp settings_store.cpp capture.cpp)
APP_SRC  := $(CORE_SRC) $(WIN_SRC)
ifeq ($(UNAME),Darwin)
MAC      := $(SRC)/mac
MAC_SRC  := $(addprefix $(MAC)/,main.mm renderer.mm settings_store.mm capture.mm settings_dialog.mm)
APP_SRC  := $(CORE_SRC) $(MAC_SRC)
endif

# アプリは -O2、テストと再生ツールは -O1 なので、.o の置き場所を分ける
#   src/app.cpp → bin/obj/app/src/app.o(アプリ用)、bin/obj/test/src/app.o(テスト用)
APP_OBJ    := $(addprefix $(OBJ)/app/,$(addsuffix .o,$(basename $(APP_SRC))))
TEST_OBJ   := $(OBJ)/test/tests/screen_test.o $(CORE_SRC:%.cpp=$(OBJ)/test/%.o)
REPLAY_OBJ := $(OBJ)/test/tests/replay.o
HDRPROBE_OBJ := $(OBJ)/test/tests/hdrprobe.o
JXR2UHDR_OBJ := $(OBJ)/app/tools/jxr2uhdr.o $(OBJ)/app/$(WIN)/capture.o

$(BIN):
	mkdir -p $@

# -MMD -MP: 読んだヘッダの一覧を .o の隣の .d に書く(ヘッダを消しても make が止まらないよう -MP)
$(OBJ)/app/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -O2 -MMD -MP -c $< -o $@

$(OBJ)/app/%.o: %.mm
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -fobjc-arc -O2 -MMD -MP -c $< -o $@

$(OBJ)/test/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -O1 -MMD -MP -c $< -o $@

-include $(APP_OBJ:.o=.d) $(TEST_OBJ:.o=.d) $(REPLAY_OBJ:.o=.d) $(HDRPROBE_OBJ:.o=.d) $(OBJ)/app/tools/jxr2uhdr.d

ifeq ($(UNAME),Darwin)
$(APP): $(APP_OBJ) $(MAC)/Info.plist $(MAC)/ahrt.icns | $(BIN)
	@mkdir -p $(@D)
	$(CXX) $(APP_OBJ) -framework Cocoa -framework Metal -framework QuartzCore -framework CoreText \
	    -framework Carbon -framework ImageIO -framework UniformTypeIdentifiers -o $@
	sed 's/@VERSION@/$(VERSION)/' $(MAC)/Info.plist > $(BUNDLE)/Contents/Info.plist
	mkdir -p $(BUNDLE)/Contents/Resources
	cp $(MAC)/ahrt.icns $(BUNDLE)/Contents/Resources/ahrt.icns
	touch $(BUNDLE)
else
$(APP): $(APP_OBJ) $(RES) | $(BIN)
	$(CXX) $(LDFLAGS) -municode -mwindows $(APP_OBJ) $(RES) \
	    -limm32 -ld2d1 -ldwrite -ld3d11 -ldxgi -ld3dcompiler_47 -lcomctl32 -lole32 -loleaut32 -lwindowscodecs -lshell32 -luuid -o $@
endif

# アイコンとマニフェスト(設定画面のコントロールを今の見た目にする)とバージョン情報(version.h)
$(RES): $(WIN)/ahrt.rc $(WIN)/ahrt.manifest $(WIN)/ahrt.ico $(SRC)/version.h | $(BIN)
	$(WINDRES) --include-dir $(WIN) --include-dir $(SRC) $(WIN)/ahrt.rc -O coff -o $@

run: $(APP)
	./$(APP)

# テストはコアロジックだけでビルドする(Windows の層は入れない)
$(TEST): $(TEST_OBJ) | $(BIN)
	$(CXX) $(LDFLAGS) $(TEST_OBJ) -o $@

test: $(TEST) check-core
	./$(TEST)

# コアロジックが windows.h を読んでいないことを確かめる(読んでいたら失敗する)
check-core:
	@for f in $(CORE_SRC) tests/screen_test.cpp; do \
	    if $(CXX) $(CXXFLAGS) -E $$f | grep -qE '^# [0-9]+ ".*[/\\]windows\.h"'; then \
	        echo "$$f: コアロジックが windows.h を読んでいる"; exit 1; fi; \
	done; echo "check-core: コアロジックは windows.h を読んでいない"

$(REPLAY): $(REPLAY_OBJ) | $(BIN)
	$(CXX) $(LDFLAGS) $(REPLAY_OBJ) -o $@

replay: $(REPLAY)

$(HDRPROBE): $(HDRPROBE_OBJ) | $(BIN)
	$(CXX) $(LDFLAGS) -municode $(HDRPROBE_OBJ) -ld3d11 -ldxgi -lole32 -lwindowscodecs -o $@

hdrprobe: $(HDRPROBE)

$(JXR2UHDR): $(JXR2UHDR_OBJ) | $(BIN)
	$(CXX) $(LDFLAGS) -municode $(JXR2UHDR_OBJ) -ld3d11 -lole32 -loleaut32 -lwindowscodecs -lshell32 -luuid -o $@

jxr2uhdr: $(JXR2UHDR)

# 配布用: exe と、ライセンス・著作権表示(静的に入れたランタイムのものを含む)をまとめる
DIST     := $(BIN)/dist
dist: $(APP) $(JXR2UHDR)
	rm -rf $(DIST)
	mkdir -p $(DIST)/third_party
	cp $(APP) $(JXR2UHDR) LICENSE NOTICE $(DIST)/
	cp third_party/README.md third_party/COPYING.* $(DIST)/third_party/

# GitHub の Release に添付する zip: bin/ahrt-<版>-win-x64.zip(中は ahrt-<版>/ のフォルダ1つ)。Cygwin の zip を使う
VERSION  := $(shell sed -nE 's/^\#define AHRT_VERSION_(MAJOR|MINOR|PATCH) *//p' $(SRC)/version.h | paste -sd. -)
ZIPDIR   := ahrt-$(VERSION)
ZIP      := $(BIN)/$(ZIPDIR)-win-x64.zip
zip: dist
	rm -rf $(BIN)/$(ZIPDIR) $(ZIP)
	cp -r $(DIST) $(BIN)/$(ZIPDIR)
	cd $(BIN) && zip -qrX $(notdir $(ZIP)) $(ZIPDIR)
	rm -rf $(BIN)/$(ZIPDIR)
	@echo "$(ZIP)"

clean:
	rm -rf $(BIN)

# macOS だけ: アプリと、端末から起動するためのスクリプトを PREFIX に置く(既定は /usr/local)
ifeq ($(UNAME),Darwin)
PREFIX   ?= /usr/local
.PHONY: install
install: $(APP)
	mkdir -p "$(PREFIX)/bin"
	rm -rf "$(PREFIX)/AHRT.app"
	cp -R $(BUNDLE) "$(PREFIX)/AHRT.app"
	printf '#!/bin/sh\nexec "%s/AHRT.app/Contents/MacOS/ahrt" "$$@"\n' "$(PREFIX)" > "$(PREFIX)/bin/ahrt"
	chmod 755 "$(PREFIX)/bin/ahrt"
endif

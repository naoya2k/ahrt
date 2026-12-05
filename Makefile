# Makefile — Cygwin の make と MinGW-w64 でビルドする
#
#   make          bin/ahrt.exe をビルドする(Direct2D / DirectWrite を使う)
#   make run      ビルドして起動する
#   make test     画面の論理テスト(bin/screen_test.exe)をビルドして実行し、中核が windows.h を読んでいないか確かめる
#   make replay   記録の再生ツール(bin/replay.exe)をビルドする
#   make dist     配布用に、exe とライセンス・著作権表示を bin/dist/ にまとめる
#   make clean    作ったもの(bin/)を消す
#
# ソースは src/(OS に依らない中核)と src/win32/(Windows の層)、テストは tests/、作ったものはすべて bin/ に置く。
# ヘッダはどれかが変われば全部作り直す(ヘッダだけで完結しているファイルが多いため)。

CXX      := x86_64-w64-mingw32-g++
WINDRES  := x86_64-w64-mingw32-windres
CXXFLAGS := -std=c++20 -Wall -Wextra
# -static: MinGW の DLL(libstdc++-6.dll など)が無くても動くようにする
LDFLAGS  := -static

SRC      := src
WIN      := $(SRC)/win32
BIN      := bin
HEADERS  := $(wildcard $(SRC)/*.h $(WIN)/*.h)

APP      := $(BIN)/ahrt.exe
TEST     := $(BIN)/screen_test.exe
REPLAY   := $(BIN)/replay.exe
RES      := $(BIN)/ahrt.res.o

.PHONY: all run test check-core replay dist clean

all: $(APP)

# 中核(OS に依らない。src/)と、Windows の層(src/win32/)
CORE_SRC := $(addprefix $(SRC)/,app.cpp animation.cpp)
WIN_SRC  := $(addprefix $(WIN)/,main.cpp renderer.cpp settings_dialog.cpp settings_store.cpp)
APP_SRC  := $(CORE_SRC) $(WIN_SRC)

$(BIN):
	mkdir -p $@

$(APP): $(APP_SRC) $(RES) $(HEADERS) | $(BIN)
	$(CXX) $(CXXFLAGS) -O2 $(LDFLAGS) -municode -mwindows $(APP_SRC) $(RES) \
	    -limm32 -ld2d1 -ldwrite -ld3d11 -ldxgi -ld3dcompiler_47 -lcomctl32 -o $@

# アイコンとマニフェスト(設定画面のコントロールを今の見た目にする)とバージョン情報(version.h)
$(RES): $(WIN)/ahrt.rc $(WIN)/ahrt.manifest $(WIN)/ahrt.ico $(SRC)/version.h | $(BIN)
	$(WINDRES) --include-dir $(WIN) --include-dir $(SRC) $(WIN)/ahrt.rc -O coff -o $@

run: $(APP)
	./$(APP)

# テストは中核だけでビルドする(Windows の層は入れない)
$(TEST): tests/screen_test.cpp $(CORE_SRC) $(HEADERS) | $(BIN)
	$(CXX) $(CXXFLAGS) -O1 $(LDFLAGS) tests/screen_test.cpp $(CORE_SRC) -o $@

test: $(TEST) check-core
	./$(TEST)

# 中核が windows.h を読んでいないことを確かめる(読んでいたら失敗する)
check-core:
	@for f in $(CORE_SRC) tests/screen_test.cpp; do \
	    if $(CXX) $(CXXFLAGS) -E $$f | grep -qE '^# [0-9]+ ".*[/\\]windows\.h"'; then \
	        echo "$$f: 中核が windows.h を読んでいる"; exit 1; fi; \
	done; echo "check-core: 中核は windows.h を読んでいない"

$(REPLAY): tests/replay.cpp $(HEADERS) | $(BIN)
	$(CXX) $(CXXFLAGS) -O1 $(LDFLAGS) tests/replay.cpp -o $@

replay: $(REPLAY)

# 配布用: exe と、ライセンス・著作権表示(静的に入れたランタイムのものを含む)をまとめる
DIST     := $(BIN)/dist
dist: $(APP)
	rm -rf $(DIST)
	mkdir -p $(DIST)/third_party
	cp $(APP) LICENSE NOTICE $(DIST)/
	cp third_party/README.md third_party/COPYING.* $(DIST)/third_party/

clean:
	rm -rf $(BIN)

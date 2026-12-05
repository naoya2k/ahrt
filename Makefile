# Makefile — Cygwin の make と MinGW-w64 でビルドする
#
#   make          bin/ahrt.exe をビルドする(Direct2D / DirectWrite を使う)
#   make run      ビルドして起動する
#   make test     画面の論理テスト(bin/screen_test.exe)をビルドして実行する
#   make replay   記録の再生ツール(bin/replay.exe)をビルドする
#   make dist     配布用に、exe とライセンス・著作権表示を bin/dist/ にまとめる
#   make clean    作ったもの(bin/)を消す
#
# ソースは src/、テストは tests/、作ったものはすべて bin/ に置く。
# ヘッダはどれかが変われば全部作り直す(ヘッダだけで完結しているファイルが多いため)。

CXX      := x86_64-w64-mingw32-g++
WINDRES  := x86_64-w64-mingw32-windres
CXXFLAGS := -std=c++20 -Wall -Wextra
# -static: MinGW の DLL(libstdc++-6.dll など)が無くても動くようにする
LDFLAGS  := -static

SRC      := src
BIN      := bin
HEADERS  := $(wildcard $(SRC)/*.h)

APP      := $(BIN)/ahrt.exe
TEST     := $(BIN)/screen_test.exe
REPLAY   := $(BIN)/replay.exe
RES      := $(BIN)/ahrt.res.o

.PHONY: all run test replay dist clean

all: $(APP)

APP_SRC  := $(addprefix $(SRC)/,main.cpp animation.cpp renderer.cpp settings_dialog.cpp)

$(BIN):
	mkdir -p $@

$(APP): $(APP_SRC) $(RES) $(HEADERS) | $(BIN)
	$(CXX) $(CXXFLAGS) -O2 $(LDFLAGS) -municode -mwindows $(APP_SRC) $(RES) \
	    -limm32 -ld2d1 -ldwrite -ld3d11 -ldxgi -ld3dcompiler_47 -lcomctl32 -o $@

# アイコンとマニフェスト(設定画面のコントロールを今の見た目にする)とバージョン情報(version.h)
$(RES): $(SRC)/ahrt.rc $(SRC)/ahrt.manifest $(SRC)/ahrt.ico $(SRC)/version.h | $(BIN)
	$(WINDRES) --include-dir $(SRC) $(SRC)/ahrt.rc -O coff -o $@

run: $(APP)
	./$(APP)

$(TEST): tests/screen_test.cpp $(SRC)/animation.cpp $(HEADERS) | $(BIN)
	$(CXX) $(CXXFLAGS) -O1 $(LDFLAGS) tests/screen_test.cpp $(SRC)/animation.cpp -lgdi32 -o $@

test: $(TEST)
	./$(TEST)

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

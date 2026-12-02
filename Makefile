# Makefile — Cygwin の make と MinGW-w64 でビルドする
#
#   make          vtterm.exe をビルドする(Direct2D / DirectWrite を使う)
#   make run      ビルドして起動する
#   make test     画面の論理テストをビルドして実行する
#   make replay   記録の再生ツール(tests/replay.exe)をビルドする
#   make clean    作ったものを消す
#
# ヘッダはどれかが変われば全部作り直す(ヘッダだけで完結しているファイルが多いため)。

CXX      := x86_64-w64-mingw32-g++
CXXFLAGS := -std=c++20 -Wall -Wextra
# -static: MinGW の DLL(libstdc++-6.dll など)が無くても動くようにする
LDFLAGS  := -static

HEADERS  := $(wildcard *.h)

APP      := vtterm.exe
TEST     := tests/screen_test.exe
REPLAY   := tests/replay.exe

.PHONY: all run test replay clean

all: $(APP)

$(APP): main.cpp animation.cpp renderer.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) -O2 $(LDFLAGS) -municode -mwindows main.cpp animation.cpp renderer.cpp \
	    -limm32 -ld2d1 -ldwrite -ld3d11 -ldxgi -ld3dcompiler_47 -o $@

run: $(APP)
	./$(APP)

$(TEST): tests/screen_test.cpp animation.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) -O1 $(LDFLAGS) tests/screen_test.cpp animation.cpp -lgdi32 -o $@

test: $(TEST)
	./$(TEST)

$(REPLAY): tests/replay.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) -O1 $(LDFLAGS) tests/replay.cpp -o $@

replay: $(REPLAY)

clean:
	rm -f $(APP) $(TEST) $(REPLAY)

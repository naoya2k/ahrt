// SPDX-License-Identifier: Apache-2.0
// vt_parser.h — エスケープシーケンスを解釈して TerminalScreen を操作する
#pragma once
#include "screen.h"

class VtParser {
public:
    explicit VtParser(TerminalScreen& screen) : screen_(screen) {}

    void Feed(const std::vector<char32_t>& text) {
        for(char32_t ch : text) {
            FeedChar(ch);
            // カーソルが動いたら数える(フレームとフレームの間に、動いて元の位置へ戻ったことも分かるように)
            if(screen_.CursorX() != lastX_ || screen_.CursorY() != lastY_) {
                lastX_ = screen_.CursorX();
                lastY_ = screen_.CursorY();
                screen_.NoteCursorMoved();
            }
        }
    }

private:
    enum class State { Ground, Escape, Csi, Osc, OscEscape };

    void FeedChar(char32_t ch) {
        if(state_ == State::Ground) {
            if(ch == 0x1b) state_ = State::Escape;
            else screen_.Put(ch);
            return;
        }

        if(state_ == State::Escape) {
            if(ch == L'[') {
                params_.clear();
                sub_.clear();
                nextSub_ = false;
                number_ = -1;
                privateSeq_ = false;
                privatePrefix_ = 0;
                state_ = State::Csi;
            } else if(ch == L']') {
                state_ = State::Osc;
            } else if(ch == L'M') {
                screen_.ReverseIndex();
                state_ = State::Ground;
            } else if(ch == L'7') {
                screen_.SaveCursor();       // DECSC
                state_ = State::Ground;
            } else if(ch == L'8') {
                screen_.RestoreCursor();    // DECRC
                state_ = State::Ground;
            } else if(ch == L'c') {
                screen_.Reset();            // RIS
                state_ = State::Ground;
            } else {
                state_ = State::Ground;
            }
            return;
        }

        if(state_ == State::Osc) {
            if(ch == 0x07)
                state_ = State::Ground;
            else if(ch == 0x1b)
                state_ = State::OscEscape;
            return;
        }

        if(state_ == State::OscEscape) {
            state_ = ch == L'\\' ? State::Ground : State::Osc;
            return;
        }

        if(ch >= L'0' && ch <= L'9') {
            if(number_ < 0) number_ = 0;
            number_ = number_ * 10 + (ch - L'0');
            return;
        }
        if(ch == L';') {
            PushNumber();
            return;
        }
        if(ch == L':') {   // 下位の値(4:3、38:2::r:g:b)。次の値は、いまの値の組に入る
            PushNumber();
            nextSub_ = true;
            return;
        }
        if(ch == L'?' || ch == L'>' || ch == L'!' || ch == L'<' || ch == L'=') {
            privateSeq_ = true;
            if(privatePrefix_ == 0) privatePrefix_ = ch;
            return;
        }
        if(ch >= 0x20 && ch <= 0x2f) { privateSeq_ = true; return; }  // intermediate bytes

        PushNumber();
        if(!privateSeq_) ApplyCsi(ch);
        else if(privatePrefix_ == U'?') ApplyPrivateMode(ch);
        state_ = State::Ground;
    }

    void PushNumber() {
        params_.push_back(number_ < 0 ? 0 : number_);
        sub_.push_back(nextSub_ ? 1 : 0);
        nextSub_ = false;
        number_ = -1;
    }

    int Param(size_t index, int defaultValue) const {
        if(index >= params_.size() || params_[index] == 0) return defaultValue;
        return params_[index];
    }

    // CSI ? Pm h / l (DECSET / DECRST)。画面の反転(5。ベルとして扱う)、カーソルの表示(25)、代替画面(47/1047/1049)、
    // カーソルの保存(1048)、ブラケットペースト(2004)、同期出力(2026)、カーソルキーのモード(1)、
    // マウスの報告(9 / 1000 / 1002 / 1003、SGR 形式 1006)、代替画面でのホイール(1007)を解釈する
    void ApplyPrivateMode(char32_t command) {
        if(command != U'h' && command != U'l') return;
        bool on = command == U'h';
        for(int mode : params_) {
            if(mode == 1) screen_.SetAppCursorKeys(on);
            else if(mode == 9 || mode == 1000 || mode == 1002 || mode == 1003) screen_.SetMouseTracking(mode, on);
            else if(mode == 1006) screen_.SetMouseSgr(on);
            else if(mode == 1007) screen_.SetAlternateScroll(on);
            else if(mode == 25) screen_.SetCursorVisible(on);
            else if(mode == 5) screen_.SetScreenReverse(on);   // 画面を光らせる要求(ベルとして扱う)
            else if(mode == 47 || mode == 1047 || mode == 1049) screen_.SetAlternateScreen(mode, on);
            else if(mode == 1048) { if(on) screen_.SaveCursor(); else screen_.RestoreCursor(); }
            else if(mode == 2004) screen_.SetBracketedPaste(on);
            else if(mode == 2026) screen_.SetSyncOutput(on);
        }
    }

    void ApplyCsi(char32_t command) {
        if(command == L'A') screen_.CursorUp(Param(0, 1));
        else if(command == L'B') screen_.CursorDown(Param(0, 1));
        else if(command == L'C') screen_.CursorRight(Param(0, 1));
        else if(command == L'D') screen_.CursorLeft(Param(0, 1));
        else if(command == L'H' || command == L'f') screen_.SetCursor(Param(0, 1), Param(1, 1));
        else if(command == L'J') screen_.EraseDisplay(params_.empty() ? 0 : params_[0]);
        else if(command == L'K') screen_.EraseLine(params_.empty() ? 0 : params_[0]);
        else if(command == L'X') screen_.EraseCharacters(Param(0, 1));
        else if(command == L'L') screen_.InsertLines(Param(0, 1));
        else if(command == L'M') screen_.DeleteLines(Param(0, 1));
        else if(command == L'r') screen_.SetScrollRegion(Param(0, 1), Param(1, screen_.Rows()));
        else if(command == L's' && params_.size() <= 1 && Param(0, 0) == 0) screen_.SaveCursor();  // SCOSC
        else if(command == L'u') screen_.RestoreCursor();                                           // SCORC
        else if(command == L'm') screen_.SetGraphics(params_, sub_);
        else if(command == L'@') screen_.InsertChars(Param(0, 1));
        else if(command == L'P') screen_.DeleteChars(Param(0, 1));
        else if(command == L'S') screen_.ScrollUp(Param(0, 1));
        else if(command == L'T') screen_.ScrollDown(Param(0, 1));
        else if(command == L'G') screen_.SetColumn(Param(0, 1));
        else if(command == L'd') screen_.SetRow(Param(0, 1));
    }

    TerminalScreen& screen_;
    State state_ = State::Ground;
    int lastX_ = 0, lastY_ = 0;   // 前の文字を処理した後のカーソルの位置
    std::vector<int> params_;
    std::vector<uint8_t> sub_;     // params_ のそれぞれが、コロンで区切られた下位の値か
    bool nextSub_ = false;
    int number_ = -1;
    bool privateSeq_ = false;
    char32_t privatePrefix_ = 0;   // ? > < = ! のうち最初に現れたもの
};

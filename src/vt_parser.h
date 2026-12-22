// SPDX-License-Identifier: Apache-2.0
// vt_parser.h — エスケープシーケンスを解釈して TerminalScreen を操作する
#pragma once
#include "screen.h"
#include "version.h"
#include <functional>
#include <optional>
#include <string>

// base64 を読む(OSC 52 の中身)。空白・改行は読み飛ばす。base64 でない文字があれば nullopt
inline std::optional<std::string> DecodeBase64(const std::u32string& text) {
    auto value = [](char32_t c) -> int {
        if(c >= U'A' && c <= U'Z') return (int)(c - U'A');
        if(c >= U'a' && c <= U'z') return (int)(c - U'a') + 26;
        if(c >= U'0' && c <= U'9') return (int)(c - U'0') + 52;
        if(c == U'+') return 62;
        if(c == U'/') return 63;
        return -1;
    };
    std::string out;
    out.reserve(text.size() * 3 / 4);
    unsigned bits = 0;
    int count = 0;
    bool padding = false;
    for(char32_t c : text) {
        if(c == U' ' || c == U'\t' || c == U'\r' || c == U'\n') continue;
        if(c == U'=') { padding = true; continue; }
        int v = value(c);
        if(v < 0 || padding) return std::nullopt;   // base64 でない文字、または = の後に続く文字
        bits = (bits << 6) | (unsigned)v;
        count += 6;
        if(count >= 8) {
            count -= 8;
            out.push_back((char)((bits >> count) & 0xff));
        }
    }
    return out;
}

class VtParser {
public:
    explicit VtParser(TerminalScreen& screen) : screen_(screen) {}

    // OSC 52(アプリがクリップボードに書く: ESC ] 52 ; 宛先 ; base64 BEL/ST)を受けたとき、書く中身(UTF-8 のバイト列)を渡す。
    // 宛先(c・p・s など)は区別しない。読み出しの要求(base64 の代わりに ?)と、base64 でない中身は無視する
    // (読み出しは ConPTY が端末へ渡さない。渡ってきても、ほかの端末と同じく答えない)
    std::function<void(const std::string& utf8)> clipboardWrite;
    // OSC 0 / 2(アプリがウィンドウのタイトルを付ける)を受けたとき、そのタイトルを渡す。RIS(ESC c)では空を渡す。
    // OSC 1(アイコン名)は読み捨てる。タイトルを読み出す要求(CSI 21 t)には答えない
    std::function<void(const std::u32string& title)> titleChanged;
    // 端末への問い合わせ(カーソルの位置 CSI 6 n、状態 CSI 5 n、端末の種類 CSI c / CSI > c、版 CSI > q)の返事を渡す。
    // シェルへ送るかは、受け取る側(App)が決める(ConPTY は自分で答えるので送らない。記録の再生中も送らない)
    std::function<void(const std::string& bytes)> reply;
    // OSC の中身の上限(文字)。超えたら捨てる(base64 で約 1.5MB = 中身で約 1MB)
    static constexpr size_t kOscMax = 1536 * 1024;
    static constexpr int kParamMax = 65535;       // CSI の値の上限(xterm と同じ)
    static constexpr size_t kParamCount = 32;     // CSI の値の数の上限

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
    enum class State { Ground, Escape, EscapeIntermediate, Csi, Osc, OscEscape, String, StringEscape };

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
                osc_.clear();
                oscOverflow_ = false;
                state_ = State::Osc;
            } else if(ch == L'P' || ch == L'_' || ch == L'^' || ch == L'X') {
                // DCS / APC / PM / SOS: 終わりの ST(ESC \)までが 1 つの命令。中身(sixel、kitty の画像、
                // tmux の素通し、問い合わせの返事など)は使わないので読み捨てる(画面に文字として出さない)
                state_ = State::String;
            } else if(ch == L'D') {
                screen_.Put(0x0A);          // IND: 列はそのまま1行下へ
                state_ = State::Ground;
            } else if(ch == L'E') {
                screen_.Put(0x0D);          // NEL: 次の行の頭へ
                screen_.Put(0x0A);
                state_ = State::Ground;
            } else if(ch == L'M') {
                screen_.ReverseIndex();
                state_ = State::Ground;
            } else if(ch == L'7') {
                screen_.SaveCursor();       // DECSC
                state_ = State::Ground;
            } else if(ch == L'8') {
                screen_.RestoreCursor();    // DECRC
                state_ = State::Ground;
            } else if(ch == L'H') {
                screen_.SetTabStop();       // HTS
                state_ = State::Ground;
            } else if(ch == L'c') {
                screen_.Reset();            // RIS
                if(titleChanged) titleChanged(U"");
                state_ = State::Ground;
            } else if(ch >= 0x20 && ch <= 0x2f) {
                // 中間の文字(ESC ( B の「(」など)。最後の文字(0x30〜0x7E)までを 1 つの命令として読む。
                // ここで終えると、最後の文字(B)が画面に出てしまう(tput sgr0 は ESC ( B ESC [ m を出す)
                escIntermediate_ = ch;
                state_ = State::EscapeIntermediate;
            } else if(ch == 0x1b) {
                // ESC の後にまた ESC: 新しい命令の始まりとして読み直す
            } else {
                state_ = State::Ground;
            }
            return;
        }

        if(state_ == State::EscapeIntermediate) {
            if(ch >= 0x20 && ch <= 0x2f) return;   // 中間の文字が続く(ESC $ ( B など。使わない)
            if(ch >= 0x30 && ch <= 0x7e) {
                if(escIntermediate_ == U'(') screen_.DesignateCharset(0, ch);        // G0 の文字集合
                else if(escIntermediate_ == U')') screen_.DesignateCharset(1, ch);   // G1 の文字集合
                else if(escIntermediate_ == U'#' && ch == U'8') screen_.FillAlignment();   // DECALN
                // ESC % G(UTF-8)などは読み捨てる
                state_ = State::Ground;
                return;
            }
            state_ = ch == 0x1b ? State::Escape : State::Ground;   // 途中で切れた: 捨てる
            if(state_ == State::Ground) screen_.Put(ch);            // 制御文字(改行など)は効かせる
            return;
        }

        if(state_ == State::String || state_ == State::StringEscape) {
            // ESC \ で終わる。ESC の後が \ でなければ、新しい命令の始まりとして読み直す(終わりが抜けた
            // 文字列で、後ろの出力をずっと飲み込まないように)。CAN / SUB は文字列を打ち切る
            if(state_ == State::StringEscape) {
                state_ = State::Ground;
                if(ch != L'\\') {
                    state_ = State::Escape;
                    FeedChar(ch);
                }
            } else if(ch == 0x1b) {
                state_ = State::StringEscape;
            } else if(ch == 0x18 || ch == 0x1a) {
                state_ = State::Ground;
            }
            return;
        }

        if(state_ == State::Osc) {
            if(ch == 0x07) {
                state_ = State::Ground;
                FinishOsc("\x07");
            } else if(ch == 0x1b) {
                state_ = State::OscEscape;
            } else if(osc_.size() < kOscMax) {
                osc_.push_back(ch);
            } else {
                oscOverflow_ = true;
            }
            return;
        }

        if(state_ == State::OscEscape) {
            if(ch == L'\\') {
                state_ = State::Ground;
                FinishOsc("\x1b\\");
            } else {
                state_ = State::Osc;
            }
            return;
        }

        if(ch >= L'0' && ch <= L'9') {
            if(number_ < 0) number_ = 0;
            // 値は kParamMax で止める(桁の多い数で int があふれ、カーソルの位置などが負になって
            // 画面の外へ書かないように。ConPTY を通る出力には来ないが、記録の再生では生の出力が来る)
            number_ = std::min(number_ * 10 + (int)(ch - L'0'), kParamMax);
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
        else if(privatePrefix_ == U'?' && ch == U'n') ReportPrivate();
        else if(privatePrefix_ == U'?') ApplyPrivateMode(ch);
        // DA2: VT220 の形。版は xterm の 277 と名乗る。emacs は 242 以上で背景の色を問い合わせ(OSC 11)、
        // 暗い背景に合う色を選ぶ(答えないと、TERM が xterm の端末は明るい背景とみなされ、暗い色になる)。
        // 216 以上で modifyOtherKeys の受け取り、203 以上で OSC 52 でのコピーも使い始める
        else if(privatePrefix_ == U'>' && ch == U'c') Reply("\x1b[>1;277;0c");
        else if(privatePrefix_ == U'>' && ch == U'q' && Param(0, 0) == 0)          // XTVERSION
            Reply("\x1bP>|AHRT " AHRT_VERSION_STRING "\x1b\\");
        else if(privatePrefix_ == U'!' && ch == U'p') screen_.SoftReset();        // DECSTR
        state_ = State::Ground;
    }

    // OSC の終わり(BEL か ST)。いま解釈するのは 0 / 2(ウィンドウのタイトル)と 52(クリップボードへの書き込み)だけ。
    // ほかは読み捨てる
    // terminator: 受けた終わりの印(BEL か ST)。問い合わせには同じ印で答える
    void FinishOsc(const char* terminator) {
        if(oscOverflow_) { osc_.clear(); return; }
        // OSC 10 / 11 / 12 ; ?: 文字・背景・カーソルの色の問い合わせ。既定の色を xterm の形(rgb:rrrr/gggg/bbbb)で答える
        if(osc_.size() == 4 && osc_[0] == U'1' && (osc_[1] == U'0' || osc_[1] == U'1' || osc_[1] == U'2') &&
           osc_[2] == U';' && osc_[3] == U'?') {
            const Color c = osc_[1] == U'0' ? kDefaultFg : osc_[1] == U'1' ? kDefaultBg : kSelectionBg;
            char text[64];
            snprintf(text, sizeof(text), "\x1b]1%c;rgb:%02x%02x/%02x%02x/%02x%02x", (char)osc_[1], RedOf(c), RedOf(c),
                     GreenOf(c), GreenOf(c), BlueOf(c), BlueOf(c));
            Reply(std::string(text) + terminator);
            osc_.clear();
            return;
        }
        if(osc_.size() >= 2 && (osc_[0] == U'0' || osc_[0] == U'2') && osc_[1] == U';') {
            if(titleChanged) titleChanged(osc_.substr(2));
        } else if(clipboardWrite && osc_.size() >= 3 && osc_[0] == U'5' && osc_[1] == U'2' && osc_[2] == U';') {
            size_t semi = osc_.find(U';', 3);
            if(semi != std::u32string::npos) {
                std::u32string data = osc_.substr(semi + 1);
                if(!data.empty() && data != U"?") {
                    if(std::optional<std::string> bytes = DecodeBase64(data); bytes && !bytes->empty())
                        clipboardWrite(*bytes);
                }
            }
        }
        osc_.clear();
    }

    void PushNumber() {
        if(params_.size() >= kParamCount) { number_ = -1; nextSub_ = false; return; }   // 多すぎる値は捨てる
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
            else if(mode == 6) screen_.SetOriginMode(on);
            else if(mode == 7) screen_.SetAutoWrap(on);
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
        else if(command == L'E') { screen_.CursorDown(Param(0, 1)); screen_.Put(U'\r'); }   // CNL
        else if(command == L'F') { screen_.CursorUp(Param(0, 1)); screen_.Put(U'\r'); }     // CPL
        else if(command == L'I') screen_.TabForward(Param(0, 1));                           // CHT
        else if(command == L'Z') screen_.TabBackward(Param(0, 1));                          // CBT
        else if(command == L'g') screen_.ClearTabStop(params_.empty() ? 0 : params_[0]);    // TBC
        else if(command == L'b') screen_.RepeatLast(Param(0, 1));                           // REP
        else if(command == L'n' && Param(0, 0) == 5) Reply("\x1b[0n");                     // DSR: 状態は良い
        else if(command == L'n' && Param(0, 0) == 6) Reply(CursorReport(""));                // CPR
        else if(command == L'c' && Param(0, 0) == 0) Reply("\x1b[?62;22c");                 // DA1: VT220、色あり
    }

    // CSI ? 6 n(DECXCPR): カーソルの位置を ? つきで答える
    void ReportPrivate() {
        if(Param(0, 0) == 6) Reply(CursorReport("?"));
    }

    std::string CursorReport(const char* prefix) const {
        return "\x1b[" + std::string(prefix) + std::to_string(screen_.ReportedRow()) + ";" +
               std::to_string(screen_.CursorX() + 1) + "R";
    }

    void Reply(const std::string& bytes) {
        if(reply) reply(bytes);
    }

    TerminalScreen& screen_;
    State state_ = State::Ground;
    int lastX_ = 0, lastY_ = 0;   // 前の文字を処理した後のカーソルの位置
    char32_t escIntermediate_ = 0;   // ESC の後の中間の文字(ESC ( B の「(」)
    std::vector<int> params_;
    std::vector<uint8_t> sub_;     // params_ のそれぞれが、コロンで区切られた下位の値か
    bool nextSub_ = false;
    int number_ = -1;
    bool privateSeq_ = false;
    char32_t privatePrefix_ = 0;   // ? > < = ! のうち最初に現れたもの
    std::u32string osc_;           // いま読んでいる OSC の中身(ESC ] の後から、終わりの BEL / ST の前まで)
    bool oscOverflow_ = false;     // 中身が kOscMax を超えた(捨てる)
};

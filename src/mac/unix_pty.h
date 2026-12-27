// SPDX-License-Identifier: Apache-2.0
// unix_pty.h — forkpty でシェルを起動し、入出力をつなぐ(macOS の Pty)。
//   * 出力は別のスレッドで読み、メインスレッドで onOutput を呼ぶ(コアロジックは複数のスレッドから呼ばれることを考えていない)。
//     UTF-8 の途中で切れたまま渡してよい(コアロジックがつなぐ)
//   * 子には TERM=xterm-256color、TERM_PROGRAM=ahrt、TERM_PROGRAM_VERSION を渡す。LANG が無ければ UTF-8 のものを入れる
//   * シェルの名前だけなら、ログインシェルとして起動する(Finder から起動すると PATH がほとんど入っていないため)
//   * シェルが終わったら onExit を呼ぶ(窓を閉じる)。Stop の後は、onOutput も onExit も呼ばない(窓はもう無いかもしれない)
//   * 窓は何枚もあるので、シェルが終わったら master を閉じる
#pragma once
#include "../pty.h"
#include "../version.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <functional>
#include <libproc.h>
#include <memory>
#include <pwd.h>
#include <signal.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <util.h>
#include <vector>

extern char** environ;

class UnixPty : public Pty {
public:
    ~UnixPty() override { Stop(); }

    // forkpty では、端末への問い合わせ(カーソルの位置など)に端末が自分で答える
    bool AnswersQueries() const override { return true; }

    // この端末(tty)につながっているプロセスを数える。閉じると SIGHUP が届くのは、これらのプロセス。
    // setsid で切り離したものは、tty を持たないので入らない
    std::vector<std::string> RunningPrograms() override {
        std::vector<std::string> names;
        if(master_ < 0 || child_ <= 0) return names;
        const char* tty = ptsname(master_);
        struct stat st{};
        if(!tty || stat(tty, &st) != 0) return names;
        int query[] = {CTL_KERN, KERN_PROC, KERN_PROC_TTY, (int)st.st_rdev};
        size_t bytes = 0;
        if(sysctl(query, 4, nullptr, &bytes, nullptr, 0) != 0) return names;
        std::vector<kinfo_proc> list(bytes / sizeof(kinfo_proc) + 16);   // 聞いてから増えたときのための余裕
        bytes = list.size() * sizeof(kinfo_proc);
        if(sysctl(query, 4, list.data(), &bytes, nullptr, 0) != 0) return names;
        list.resize(bytes / sizeof(kinfo_proc));
        for(const kinfo_proc& p : list)
            if(p.kp_proc.p_pid != child_ && p.kp_proc.p_stat != SZOMB) names.push_back(p.kp_proc.p_comm);
        return names;
    }

    // シェルの今いるフォルダ(新しい窓・タブを、同じフォルダで開くため)。分からなければ空
    std::string CurrentDirectory() const {
        if(child_ <= 0) return "";
        proc_vnodepathinfo info{};
        if(proc_pidinfo(child_, PROC_PIDVNODEPATHINFO, 0, &info, sizeof(info)) != (int)sizeof(info)) return "";
        return info.pvi_cdir.vip_path;
    }

    // command: 起動するシェル("/bin/zsh" など。空白で区切って引数を渡せる)。lang: LANG が無いときに入れる値。
    // cwd: 起動するフォルダ(空ならホーム)
    bool Start(int columns, int rows, int pixelWidth, int pixelHeight, const std::string& command,
               const std::string& lang, const std::string& cwd, std::function<void(std::string)> onOutput,
               std::function<void()> onExit) {
        // 引数を分ける(引用符には対応しない。空白を含むパスは、設定でシェルの名前だけにする)
        std::vector<std::string> args;
        for(size_t i = 0; i < command.size();) {
            size_t j = command.find_first_of(" \t", i);
            if(j == std::string::npos) j = command.size();
            if(j > i) args.push_back(command.substr(i, j - i));
            i = j + 1;
        }
        if(args.empty()) return false;
        std::string path = Resolve(args[0]);
        if(path.empty()) return false;
        // 名前だけなら、ログインシェルにする(argv[0] の先頭に -)
        if(args.size() == 1) {
            size_t slash = path.rfind('/');
            args[0] = "-" + (slash == std::string::npos ? path : path.substr(slash + 1));
        }
        // 子の環境(fork の後は malloc などを呼ばないよう、ここで作っておく)
        std::vector<std::string> env;
        bool hasLang = false;
        for(char** e = environ; e && *e; ++e) {
            std::string kv = *e;
            if(kv.rfind("TERM=", 0) == 0 || kv.rfind("TERM_PROGRAM=", 0) == 0 ||
               kv.rfind("TERM_PROGRAM_VERSION=", 0) == 0 || kv.rfind("COLORTERM=", 0) == 0)
                continue;
            if(kv.rfind("LANG=", 0) == 0) hasLang = kv.size() > 5;
            env.push_back(kv);
        }
        env.push_back("TERM=xterm-256color");
        env.push_back("COLORTERM=truecolor");
        env.push_back("TERM_PROGRAM=ahrt");
        env.push_back("TERM_PROGRAM_VERSION=" AHRT_VERSION_STRING);
        if(!hasLang && !lang.empty()) env.push_back("LANG=" + lang);
        std::vector<char*> argv, envp;
        for(auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        for(auto& e : env) envp.push_back(e.data());
        envp.push_back(nullptr);
        std::string home;
        if(const char* h = getenv("HOME")) home = h;
        else if(passwd* pw = getpwuid(getuid())) home = pw->pw_dir;

        winsize size{};
        size.ws_col = (unsigned short)columns;
        size.ws_row = (unsigned short)rows;
        size.ws_xpixel = (unsigned short)pixelWidth;
        size.ws_ypixel = (unsigned short)pixelHeight;
        int master = -1;
        pid_t pid = forkpty(&master, nullptr, nullptr, &size);
        if(pid < 0) return false;
        if(pid == 0) {   // 子
            if(cwd.empty() || chdir(cwd.c_str()) != 0)
                if(!home.empty()) (void)chdir(home.c_str());
            signal(SIGPIPE, SIG_DFL);
            execve(path.c_str(), argv.data(), envp.data());
            _exit(127);
        }
        master_ = master;
        child_ = pid;
        alive_ = std::make_shared<bool>(true);
        cellWidth_ = columns > 0 ? pixelWidth / columns : 0;
        cellHeight_ = rows > 0 ? pixelHeight / rows : 0;
        fcntl(master_, F_SETFD, FD_CLOEXEC);
        // 読むスレッドが渡すものは、メインスレッドで alive を見てから渡す(Stop の後は捨てる)
        reader_ = std::thread([fd = master_, pid, alive = alive_, onOutput, onExit] {
            std::vector<char> buf(65536);
            for(;;) {
                ssize_t n = read(fd, buf.data(), buf.size());
                if(n < 0 && errno == EINTR) continue;
                if(n <= 0) break;
                std::string bytes(buf.data(), (size_t)n);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if(*alive) onOutput(bytes);
                });
            }
            int status = 0;
            while(waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            // master はメインスレッドで閉じる(Write もメインスレッドなので、閉じた fd へ書くことがない)
            dispatch_async(dispatch_get_main_queue(), ^{
                close(fd);
                if(*alive) {
                    *alive = false;
                    onExit();
                }
            });
        });
        reader_.detach();
        return true;
    }

    void Write(const std::string& bytes) override {
        if(master_ < 0 || !alive_ || !*alive_) return;
        size_t done = 0;
        while(done < bytes.size()) {
            ssize_t n = write(master_, bytes.data() + done, bytes.size() - done);
            if(n < 0) {
                if(errno == EINTR || errno == EAGAIN) continue;
                return;
            }
            done += (size_t)n;
        }
    }

    void Resize(int columns, int rows) override {
        if(master_ < 0 || !alive_ || !*alive_) return;
        winsize size{};
        size.ws_col = (unsigned short)columns;
        size.ws_row = (unsigned short)rows;
        size.ws_xpixel = (unsigned short)(columns * cellWidth_);
        size.ws_ypixel = (unsigned short)(rows * cellHeight_);
        ioctl(master_, TIOCSWINSZ, &size);
    }

    // セルの大きさ(px)が変わった(TIOCSWINSZ の画素の大きさに使う)
    void SetCellPixels(int width, int height) {
        cellWidth_ = width;
        cellHeight_ = height;
    }

    void Stop() {
        if(child_ > 0) kill(child_, SIGHUP);
        child_ = -1;
        if(alive_) *alive_ = false;
        // 読むスレッドは、子が終わって master が EOF になれば抜け、master を閉じる
    }

private:
    // PATH から実行ファイルを探す(/ を含めばそのまま)
    static std::string Resolve(const std::string& name) {
        if(name.find('/') != std::string::npos) return access(name.c_str(), X_OK) == 0 ? name : "";
        const char* path = getenv("PATH");
        std::string dirs = path && *path ? path : "/usr/bin:/bin:/usr/sbin:/sbin";
        for(size_t i = 0; i <= dirs.size();) {
            size_t j = dirs.find(':', i);
            if(j == std::string::npos) j = dirs.size();
            std::string full = dirs.substr(i, j - i) + "/" + name;
            if(access(full.c_str(), X_OK) == 0) return full;
            i = j + 1;
        }
        return "";
    }

    int master_ = -1;
    pid_t child_ = -1;
    int cellWidth_ = 0, cellHeight_ = 0;
    std::thread reader_;
    std::shared_ptr<bool> alive_;   // false: シェルが終わった、または Stop した。メインスレッドでだけ読み書きする
};

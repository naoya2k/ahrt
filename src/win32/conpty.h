// SPDX-License-Identifier: Apache-2.0
// conpty.h — ConPTYとシェル(既定は Cygwin bash)の起動・入出力・終了待ち
#pragma once
#include "win32.h"
#include "../pty.h"
#include "../version.h"

struct OutputPacket { std::string bytes; };

class PseudoConsole : public Pty {
public:
    // ConPTY は、画面のバッファに置いたとおりの幅で出力を組み立てる(unicode.h の WidthRule::ConPty)
    WidthRule Widths() const override { return WidthRule::ConPty; }

    // commandLine: 起動するシェル(例 "C:\cygwin64\bin\bash.exe --login -i"、"pwsh.exe")。
    // 実行ファイルは PATH からも探す。作業フォルダは利用者のホーム(%USERPROFILE%)
    bool Start(HWND hwnd, int columns, int rows, const std::wstring& commandLine) {
        hwnd_ = hwnd;
        HANDLE inputRead = nullptr;
        HANDLE outputWrite = nullptr;

        if(!CreatePipe(&inputRead, &inputWrite_, nullptr, 0)) return false;
        if(!CreatePipe(&outputRead_, &outputWrite, nullptr, 0)) return false;

        COORD size{(SHORT)columns, (SHORT)rows};
        HRESULT hr = CreatePseudoConsole(size, inputRead, outputWrite, 0, &pseudoConsole_);
        CloseHandle(inputRead);
        CloseHandle(outputWrite);
        if(FAILED(hr)) return false;

        SIZE_T attributeBytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
        auto attributes = (PPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, attributeBytes);
        if(!attributes) return false;

        if(!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)) return false;
        if(!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
            pseudoConsole_, sizeof(pseudoConsole_), nullptr, nullptr)) return false;

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes;
        // 親(Cygwin bash等)の標準ハンドルを子へ継承させない。
        // 指定しないと子bashの入出力が親側のパイプへ向かい、ConPTYに何も出ない。
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

        std::wstring command = commandLine;   // CreateProcessW は書き換えられる文字列を要る
        wchar_t home[MAX_PATH];
        DWORD homeLength = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
        const wchar_t* directory = (homeLength > 0 && homeLength < MAX_PATH) ? home : nullptr;

        // 子に渡す環境変数: 自分の環境に一時的に入れて CreateProcessW に引き継がせ、終わったら元へ戻す。
        // TERM_PROGRAM と TERM_PROGRAM_VERSION は、シェルやアプリが端末とその版を見分けるため
        // (iTerm2・WezTerm・VS Code などと同じ慣習)
        struct EnvVar { const wchar_t* name; const wchar_t* value; std::wstring previous; bool had; };
        EnvVar vars[] = {{L"TERM", L"xterm-256color", {}, false}, {L"TERM_PROGRAM", L"ahrt", {}, false},
                         {L"TERM_PROGRAM_VERSION", L"" AHRT_VERSION_STRING, {}, false}};
        for(EnvVar& v : vars) {
            DWORD length = GetEnvironmentVariableW(v.name, nullptr, 0);
            if(length > 0) {
                v.previous.resize(length);
                DWORD got = GetEnvironmentVariableW(v.name, v.previous.data(), length);
                v.previous.resize(got);
                v.had = got < length;
            }
            SetEnvironmentVariableW(v.name, v.value);
        }

        PROCESS_INFORMATION process{};
        BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
            nullptr, directory, &startup.StartupInfo, &process);

        for(const EnvVar& v : vars) SetEnvironmentVariableW(v.name, v.had ? v.previous.c_str() : nullptr);

        DeleteProcThreadAttributeList(attributes);
        HeapFree(GetProcessHeap(), 0, attributes);
        if(!ok) return false;

        CloseHandle(process.hThread);
        processHandle_ = process.hProcess;
        readerThread_ = CreateThread(nullptr, 0, ReaderProc, this, 0, nullptr);
        waiterThread_ = CreateThread(nullptr, 0, WaiterProc, this, 0, nullptr);
        return readerThread_ != nullptr;
    }

    void Write(const std::string& bytes) override {
        if(!inputWrite_ || bytes.empty()) return;
        DWORD written = 0;
        WriteFile(inputWrite_, bytes.data(), (DWORD)bytes.size(), &written, nullptr);
    }

    // 端末の大きさを ConPTY に伝える。ConPTY は bash へ SIGWINCH を送り、画面を描き直して送ってくる
    void Resize(int columns, int rows) override {
        if(!pseudoConsole_) return;
        COORD size{(SHORT)columns, (SHORT)rows};
        ResizePseudoConsole(pseudoConsole_, size);
    }

    // ConPTY の中のアプリが CSI ? 9001 h(win32-input-mode)を出すと、ConPTY はその後のキー入力を
    // ESC [ 89 ; 21 ; 121 ; 1 ; 0 ; 1 _ のような形に変えてアプリへ渡すようになる。Windows の OpenSSH サーバーへ
    // ssh でつないで(向こうの conhost がこれを出す)、Ctrl-C で ssh を止めると、切る CSI ? 9001 l が来ないまま
    // 残り、bash に変な文字列が入る。このモードは ConPTY が持っていて、端末からの入力では切れない
    // (ConPTY の中で出力されたときだけ効く)。そこで、シェルと同じ ConPTY(コンソール)に AHRT 自身を一時的に
    // つないで、CSI ? 9001 l を出力する
    void ResetModes() override {
        WithConsole([] {
            HANDLE out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     nullptr, OPEN_EXISTING, 0, nullptr);
            if(out != INVALID_HANDLE_VALUE) {
                DWORD mode = 0;
                bool hadMode = GetConsoleMode(out, &mode);
                if(hadMode) SetConsoleMode(out, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
                DWORD written = 0;
                const wchar_t reset[] = L"\x1b[?9001l";
                WriteConsoleW(out, reset, (DWORD)(std::size(reset) - 1), &written, nullptr);
                if(hadMode) SetConsoleMode(out, mode);
                CloseHandle(out);
            }
        });
    }

    // シェルと同じ ConPTY(コンソール)につながっているプロセスを数える。閉じると終わるのは、これらのプロセス。
    // Cygwin のプロセスも、親子関係に頼らずに分かる(exec すると、Windows の親子関係は途切れる)。
    // メモ帳のような窓のアプリと、setsid で切り離したもの(ssh-agent など)は、つながっていないので入らない
    std::vector<std::string> RunningPrograms() override {
        std::vector<DWORD> ids(64);
        DWORD count = 0;
        WithConsole([&] {
            // 入りきらないときは何も書かず、要る数を返す
            while((count = GetConsoleProcessList(ids.data(), (DWORD)ids.size())) > ids.size()) ids.resize(count + 16);
        });
        std::vector<std::string> names;
        const DWORD shell = processHandle_ ? GetProcessId(processHandle_) : 0;
        for(DWORD i = 0; i < count; ++i) {
            if(ids[i] == shell || ids[i] == GetCurrentProcessId()) continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ids[i]);
            if(!process) {
                if(GetLastError() == ERROR_INVALID_PARAMETER) continue;   // 数えた後に終わった
                names.push_back("PID " + std::to_string(ids[i]));         // 名前を見せてもらえない
                continue;
            }
            wchar_t path[1024];
            DWORD length = (DWORD)std::size(path);
            std::wstring name;
            if(QueryFullProcessImageNameW(process, 0, path, &length)) name.assign(path, length);
            CloseHandle(process);
            name.erase(0, name.find_last_of(L'\\') + 1);   // 見つからなければ npos + 1 = 0
            if(name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) name.resize(name.size() - 4);
            std::string utf8(name.size() * 3, '\0');
            utf8.resize(WideCharToMultiByte(CP_UTF8, 0, name.data(), (int)name.size(), utf8.data(), (int)utf8.size(),
                                            nullptr, nullptr));
            names.push_back(utf8.empty() ? "PID " + std::to_string(ids[i]) : utf8);
        }
        return names;
    }

    void Stop() {
        if(pseudoConsole_) {
            ClosePseudoConsole(pseudoConsole_);
            pseudoConsole_ = nullptr;
        }
        if(inputWrite_) CloseHandle(inputWrite_);
        inputWrite_ = nullptr;
        if(outputRead_) CloseHandle(outputRead_);
        outputRead_ = nullptr;
        if(readerThread_) CloseHandle(readerThread_);
        readerThread_ = nullptr;
        if(waiterThread_) CloseHandle(waiterThread_);
        waiterThread_ = nullptr;
        if(processHandle_) CloseHandle(processHandle_);
        processHandle_ = nullptr;
    }

    ~PseudoConsole() { Stop(); }

private:
    // シェルと同じコンソールに、AHRT 自身を一時的につないで body を行う(つなげなければ何もしない)
    template <class Body>
    void WithConsole(Body body) {
        DWORD pid = processHandle_ ? GetProcessId(processHandle_) : 0;
        if(!pid) return;
        // つないでいる間に Ctrl-C(0x03 の入力)が来ても、AHRT が終わらないように
        SetConsoleCtrlHandler(nullptr, TRUE);
        if(AttachConsole(pid)) {
            body();
            FreeConsole();
        }
        SetConsoleCtrlHandler(nullptr, FALSE);
    }

    // 子プロセス(bash)の終了を待ち、ウィンドウへ通知する
    static DWORD WINAPI WaiterProc(void* context) {
        auto* self = static_cast<PseudoConsole*>(context);
        HANDLE process = self->processHandle_;
        if(process) WaitForSingleObject(process, INFINITE);
        PostMessageW(self->hwnd_, WM_TERMINAL_EXIT, 0, 0);
        return 0;
    }

    static DWORD WINAPI ReaderProc(void* context) {
        auto* self = static_cast<PseudoConsole*>(context);
        char buffer[4096];
        DWORD count = 0;

        while(ReadFile(self->outputRead_, buffer, sizeof(buffer), &count, nullptr) && count > 0) {
            auto* packet = new OutputPacket;
            packet->bytes.assign(buffer, buffer + count);
            PostMessageW(self->hwnd_, WM_TERMINAL_DATA, 0, (LPARAM)packet);
        }
        return 0;
    }

    HWND hwnd_ = nullptr;
    HPCON pseudoConsole_ = nullptr;
    HANDLE inputWrite_ = nullptr;
    HANDLE outputRead_ = nullptr;
    HANDLE processHandle_ = nullptr;
    HANDLE readerThread_ = nullptr;
    HANDLE waiterThread_ = nullptr;
};

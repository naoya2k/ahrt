// SPDX-License-Identifier: Apache-2.0
// conpty.h — ConPTYとシェル(既定は Cygwin bash)の起動・入出力・終了待ち
#pragma once
#include "win32.h"
#include "../pty.h"

struct OutputPacket { std::string bytes; };

class PseudoConsole : public Pty {
public:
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

        wchar_t previousTerm[128]{};
        DWORD previousTermLength = GetEnvironmentVariableW(
            L"TERM", previousTerm, (DWORD)std::size(previousTerm));
        SetEnvironmentVariableW(L"TERM", L"xterm-256color");

        PROCESS_INFORMATION process{};
        BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
            nullptr, directory, &startup.StartupInfo, &process);

        if(previousTermLength > 0 && previousTermLength < std::size(previousTerm))
            SetEnvironmentVariableW(L"TERM", previousTerm);
        else
            SetEnvironmentVariableW(L"TERM", nullptr);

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

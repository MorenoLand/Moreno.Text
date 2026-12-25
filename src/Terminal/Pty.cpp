#include "Terminal/Pty.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
extern char** environ;
#endif

namespace fs = std::filesystem;

// Shared by the panel and the threads; the handles are closed when the last of them lets go.
struct Pty::Impl {
    std::mutex mutex;
    std::condition_variable changed;
    std::string output, input;
    std::function<void()> wake;
    bool closing = false, outputDone = false, exited = false, signaled = false;
    std::atomic<int> code{0};
    static constexpr size_t kFull = 4 * 1024 * 1024;   // the shell waits while this much output is not taken yet

    void received(const char* data, size_t size) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return closing || output.size() < kFull; });
        if (closing) return;
        output.append(data, size);
        notify(lock);
    }
    void finished(bool shell) {   // the shell and its output can end in either order
        std::unique_lock<std::mutex> lock(mutex);
        (shell ? exited : outputDone) = true;
        changed.notify_all();
        notify(lock);
    }
    void notify(std::unique_lock<std::mutex>&) {   // under the lock, so the panel can't go away meanwhile
        if (closing || signaled || !wake) return;
        signaled = true;
        wake();
    }
    bool nextInput(std::string& bytes) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return closing || outputDone || !input.empty(); });
        if (closing || outputDone) return false;
        bytes.clear();
        bytes.swap(input);
        return true;
    }
#ifdef _WIN32
    HPCON console = nullptr;
    HANDLE toShell = nullptr, fromShell = nullptr, process = nullptr, stop = nullptr;
    void closeConsole() {
        HPCON old = nullptr;
        { std::lock_guard<std::mutex> lock(mutex); std::swap(old, console); }
        if (old) ClosePseudoConsole(old);
    }
    ~Impl() {
        if (console) ClosePseudoConsole(console);
        for (HANDLE h : {toShell, fromShell, process, stop}) if (h) CloseHandle(h);
    }
#else
    int master = -1;
    pid_t child = -1;
    ~Impl() { if (master >= 0) close(master); }
#endif
};

#ifdef _WIN32

static std::wstring wide(const std::string& utf8) {
    std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

static std::wstring workingDir(const std::string& dir) {
    std::error_code ec;
    if (!dir.empty() && fs::is_directory(dir, ec)) return fs::path(dir).wstring();
    const wchar_t* home = _wgetenv(L"USERPROFILE");
    return home ? home : L"";
}

std::string Pty::defaultShell() {
    const char* shell = std::getenv("ComSpec");
    return shell && *shell ? "\"" + std::string(shell) + "\"" : "cmd.exe";
}

bool Pty::launch(const std::string& command, const std::string& dir) {
    std::wstring line = wide(command), cwd = workingDir(dir);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

std::unique_ptr<Pty> Pty::start(const std::string& command, const std::string& dir, int cols, int rows, std::function<void()> wake) {
    auto impl = std::make_shared<Impl>();
    HANDLE shellReads = nullptr, shellWrites = nullptr;
    if (!CreatePipe(&shellReads, &impl->toShell, nullptr, 0)) return nullptr;
    if (!CreatePipe(&impl->fromShell, &shellWrites, nullptr, 0)) { CloseHandle(shellReads); return nullptr; }
    const HRESULT made = CreatePseudoConsole({static_cast<SHORT>(cols), static_cast<SHORT>(rows)}, shellReads, shellWrites, 0, &impl->console);
    CloseHandle(shellReads);
    CloseHandle(shellWrites);
    if (FAILED(made)) { impl->console = nullptr; return nullptr; }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> attributes(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;   // otherwise output of an editor started with redirected output would go there
    si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) return nullptr;
    const bool attached = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, impl->console, sizeof(impl->console), nullptr, nullptr) != 0;
    std::wstring line = wide(command), cwd = workingDir(dir);
    PROCESS_INFORMATION pi{};
    SetConsoleCtrlHandler(nullptr, FALSE);   // Ctrl+C has to work in the shell even if this process was started with it off
    const bool started = attached && CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT, nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    impl->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl->wake = std::move(wake);
    std::thread([impl] {   // reads
        char buffer[16384];
        DWORD got = 0;
        while (ReadFile(impl->fromShell, buffer, sizeof(buffer), &got, nullptr)) if (got) impl->received(buffer, got);   // an empty write is not the end
        impl->finished(false);
    }).detach();
    if (!started) { { std::lock_guard<std::mutex> lock(impl->mutex); impl->closing = true; } impl->closeConsole(); return nullptr; }
    CloseHandle(pi.hThread);
    impl->process = pi.hProcess;
    std::thread([impl] {   // writes
        std::string bytes;
        while (impl->nextInput(bytes))
            for (size_t at = 0; at < bytes.size();) {
                DWORD wrote = 0;
                if (!WriteFile(impl->toShell, bytes.data() + at, static_cast<DWORD>(bytes.size() - at), &wrote, nullptr) || !wrote) return;
                at += wrote;
            }
    }).detach();
    std::thread([impl] {   // waits for the shell to end, or for the panel to let it go
        const HANDLE either[] = {impl->process, impl->stop};
        WaitForMultipleObjects(2, either, FALSE, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess(impl->process, &code) && code != STILL_ACTIVE) impl->code = static_cast<int>(code);
        impl->finished(true);
        impl->closeConsole();   // ends what still runs in it, and with that the output
        if (WaitForSingleObject(impl->process, 3000) == WAIT_TIMEOUT) TerminateProcess(impl->process, 1);
    }).detach();
    return std::unique_ptr<Pty>(new Pty(std::move(impl)));
}

Pty::~Pty() {
    { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->closing = true; impl_->wake = nullptr; }
    impl_->changed.notify_all();
    SetEvent(impl_->stop);
}

void Pty::resize(int cols, int rows) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->console) ResizePseudoConsole(impl_->console, {static_cast<SHORT>(cols), static_cast<SHORT>(rows)});
}

#else

static std::string workingDir(const std::string& dir) {
    std::error_code ec;
    if (!dir.empty() && fs::is_directory(dir, ec)) return dir;
    const char* home = std::getenv("HOME");
    return home ? home : "/";
}

std::string Pty::defaultShell() {
    const char* shell = std::getenv("SHELL");
    std::string path = shell && *shell ? shell : "/bin/sh";
#ifdef __APPLE__
    path += " -l";
#endif
    return path;
}

// Only calls that are safe between fork and exec: other threads may hold locks.
static void becomeShell(const char* dir, char* const* arguments, char* const* environment) {
    if (chdir(dir) != 0) _exit(126);
    for (int fd = 3; fd < 1024; ++fd) close(fd);
    signal(SIGPIPE, SIG_DFL);
    execve("/bin/sh", arguments, environment);
    _exit(127);
}

static std::vector<std::string> shellEnvironment() {
    std::vector<std::string> out;
    for (char** entry = environ; entry && *entry; ++entry) {
        const std::string value = *entry;
        if (value.rfind("TERM=", 0) != 0 && value.rfind("COLORTERM=", 0) != 0) out.push_back(value);
    }
    out.push_back("TERM=xterm-256color");
    out.push_back("COLORTERM=truecolor");
    return out;
}

static std::vector<char*> pointers(std::vector<std::string>& strings) {
    std::vector<char*> out;
    for (auto& s : strings) out.push_back(s.data());
    out.push_back(nullptr);
    return out;
}

bool Pty::launch(const std::string& command, const std::string& dir) {
    std::vector<std::string> words{"/bin/sh", "-c", command + " &"}, variables;
    for (char** entry = environ; entry && *entry; ++entry) variables.push_back(*entry);
    const std::string cwd = workingDir(dir);
    const auto arguments = pointers(words), environment = pointers(variables);
    const pid_t child = fork();
    if (child == 0) { setsid(); becomeShell(cwd.c_str(), arguments.data(), environment.data()); }
    if (child < 0) return false;
    int status = 0;
    waitpid(child, &status, 0);
    return true;
}

std::unique_ptr<Pty> Pty::start(const std::string& command, const std::string& dir, int cols, int rows, std::function<void()> wake) {
    auto impl = std::make_shared<Impl>();
    std::vector<std::string> words{"/bin/sh", "-c", "exec " + command}, variables = shellEnvironment();
    const std::string cwd = workingDir(dir);
    const auto arguments = pointers(words), environment = pointers(variables);
    winsize size{};
    size.ws_col = static_cast<unsigned short>(cols);
    size.ws_row = static_cast<unsigned short>(rows);
    impl->child = forkpty(&impl->master, nullptr, nullptr, &size);
    if (impl->child == 0) becomeShell(cwd.c_str(), arguments.data(), environment.data());
    if (impl->child < 0) { impl->master = -1; return nullptr; }
    fcntl(impl->master, F_SETFD, FD_CLOEXEC);
    impl->wake = std::move(wake);
    std::thread([impl] {   // reads, then waits for the shell to end
        char buffer[16384];
        ssize_t got = 0;
        while ((got = read(impl->master, buffer, sizeof(buffer))) > 0 || (got < 0 && errno == EINTR)) if (got > 0) impl->received(buffer, static_cast<size_t>(got));
        siginfo_t info{};
        waitid(P_PID, static_cast<id_t>(impl->child), &info, WEXITED | WNOWAIT);
        {   // the process id is given back under the lock, so nothing else is ever signaled with it
            std::lock_guard<std::mutex> lock(impl->mutex);
            int status = 0;
            if (waitpid(impl->child, &status, 0) == impl->child) impl->code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            impl->child = -1;
        }
        impl->finished(true);
        impl->finished(false);
    }).detach();
    std::thread([impl] {   // writes
        std::string bytes;
        while (impl->nextInput(bytes))
            for (size_t at = 0; at < bytes.size();) {
                const ssize_t wrote = ::write(impl->master, bytes.data() + at, bytes.size() - at);
                if (wrote < 0 && errno == EINTR) continue;
                if (wrote <= 0) return;
                at += static_cast<size_t>(wrote);
            }
    }).detach();
    return std::unique_ptr<Pty>(new Pty(std::move(impl)));
}

Pty::~Pty() {
    { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->closing = true; impl_->wake = nullptr; if (impl_->child > 0) kill(-impl_->child, SIGHUP); }
    impl_->changed.notify_all();
    std::thread([impl = impl_] {   // a shell that ignores the hangup is ended after a while
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->child > 0) kill(-impl->child, SIGKILL);
    }).detach();
}

void Pty::resize(int cols, int rows) {
    winsize size{};
    size.ws_col = static_cast<unsigned short>(cols);
    size.ws_row = static_cast<unsigned short>(rows);
    ioctl(impl_->master, TIOCSWINSZ, &size);
}

#endif

void Pty::write(std::string_view bytes) {
    if (bytes.empty()) return;
    { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->input.append(bytes); }
    impl_->changed.notify_all();
}

std::string Pty::take() {
    std::string out;
    { std::lock_guard<std::mutex> lock(impl_->mutex); out.swap(impl_->output); impl_->signaled = false; }
    if (!out.empty()) impl_->changed.notify_all();
    return out;
}

bool Pty::ended() const { std::lock_guard<std::mutex> lock(impl_->mutex); return impl_->outputDone && impl_->exited && impl_->output.empty(); }

int Pty::exitCode() const { return impl_->code; }

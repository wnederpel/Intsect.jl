// Cross-platform process implementation for the arenant.
// POSIX uses pipe()/fork()/execvp(); Windows uses CreatePipe()/CreateProcess().
// Both feed a background reader thread that splits the stream into lines.

#include "intsect_arenant/process.hpp"

#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace intsect::arenant {

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty())
        return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0)
        return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    out.pop_back(); // drop the null terminator
    return out;
}

// Quotes one argument for a Windows command line.
std::wstring quote_arg(const std::string& arg) {
    std::wstring w = widen(arg);
    std::wstring quoted = L"\"";
    for (wchar_t c : w) {
        if (c == L'"')
            quoted += L"\\\"";
        else
            quoted += c;
    }
    quoted += L"\"";
    return quoted;
}

std::wstring build_command_line(const std::vector<std::string>& args) {
    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0)
            cmd += L' ';
        cmd += quote_arg(args[i]);
    }
    return cmd;
}

} // namespace

Process::~Process() {
    if (running_)
        shutdown(2.0);
}

bool Process::spawn(const std::vector<std::string>& args) {
    if (args.empty() || running_)
        return false;

    HANDLE stdin_read = nullptr;
    HANDLE stdout_write = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&stdin_read, &stdin_write_, &sa, 0))
        return false;
    // The parent's write end must not be inheritable.
    if (!SetHandleInformation(stdin_write_, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(stdin_read);
        CloseHandle(stdin_write_);
        stdin_write_ = nullptr;
        return false;
    }
    if (!CreatePipe(&stdout_read_, &stdout_write, &sa, 0)) {
        CloseHandle(stdin_read);
        CloseHandle(stdin_write_);
        stdin_write_ = nullptr;
        return false;
    }
    if (!SetHandleInformation(stdout_read_, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(stdin_read);
        CloseHandle(stdin_write_);
        CloseHandle(stdout_read_);
        CloseHandle(stdout_write);
        stdin_write_ = nullptr;
        stdout_read_ = nullptr;
        return false;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_read;
    si.hStdOutput = stdout_write;
    si.hStdError = stdout_write; // merge stderr into stdout

    PROCESS_INFORMATION pi{};
    std::wstring cmd = build_command_line(args);
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr,
                                   nullptr, &si, &pi);
    CloseHandle(stdin_read);
    CloseHandle(stdout_write);
    if (!ok) {
        CloseHandle(stdin_write_);
        CloseHandle(stdout_read_);
        stdin_write_ = nullptr;
        stdout_read_ = nullptr;
        return false;
    }
    CloseHandle(pi.hThread);
    proc_handle_ = pi.hProcess;
    stdin_open_ = true;
    running_ = true;
    reader_ = std::thread([this] { reader_loop(); });
    return true;
}

bool Process::write_line(std::string_view line) {
    if (!stdin_open_ || stdin_write_ == nullptr)
        return false;
    std::string buf(line);
    buf += '\n';
    DWORD written = 0;
    const BOOL ok = WriteFile(static_cast<HANDLE>(stdin_write_), buf.data(),
                               static_cast<DWORD>(buf.size()), &written, nullptr);
    return ok && written == buf.size();
}

void Process::reader_loop() {
    char buf[4096];
    for (;;) {
        DWORD got = 0;
        const BOOL ok = ReadFile(static_cast<HANDLE>(stdout_read_), buf, sizeof(buf), &got,
                                 nullptr);
        if (!ok || got == 0)
            break;
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.append(buf, got);
        size_t pos;
        while ((pos = pending_.find('\n')) != std::string::npos) {
            lines_.push_back(pending_.substr(0, pos));
            pending_.erase(0, pos + 1);
        }
        cv_.notify_all();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    eof_ = true;
    cv_.notify_all();
}

bool Process::has_exited() {
    if (exited_)
        return true;
    if (proc_handle_ == nullptr)
        return false;
    DWORD code = 0;
    if (GetExitCodeProcess(static_cast<HANDLE>(proc_handle_), &code)) {
        if (code != STILL_ACTIVE) {
            exited_ = true;
            reap();
            return true;
        }
    }
    return false;
}

void Process::reap() {
    if (proc_handle_ != nullptr) {
        WaitForSingleObject(static_cast<HANDLE>(proc_handle_), INFINITE);
        CloseHandle(static_cast<HANDLE>(proc_handle_));
        proc_handle_ = nullptr;
    }
}

void Process::kill() {
    if (proc_handle_ != nullptr)
        TerminateProcess(static_cast<HANDLE>(proc_handle_), 1);
}

void Process::close_child_pipes() {
    if (stdin_write_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stdin_write_));
        stdin_write_ = nullptr;
    }
    stdin_open_ = false;
}

#else // POSIX

Process::~Process() {
    if (running_)
        shutdown(2.0);
}

bool Process::spawn(const std::vector<std::string>& args) {
    if (args.empty() || running_)
        return false;

    // Writing to a dead child's pipe must fail with EPIPE, not kill us.
    std::signal(SIGPIPE, SIG_IGN);

    int in_pipe[2];
    int out_pipe[2];
    if (pipe(in_pipe) != 0)
        return false;
    if (pipe(out_pipe) != 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        return false;
    }
    if (pid == 0) {
        // Child: wire stdin/stdout/stderr to the pipes, then exec.
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(out_pipe[1], STDERR_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const std::string& a : args)
            argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    pid_ = pid;
    stdin_write_ = in_pipe[1];
    stdout_read_ = out_pipe[0];
    stdin_open_ = true;
    running_ = true;
    reader_ = std::thread([this] { reader_loop(); });
    return true;
}

bool Process::write_line(std::string_view line) {
    if (!stdin_open_ || stdin_write_ < 0)
        return false;
    std::string buf(line);
    buf += '\n';
    const char* p = buf.data();
    size_t left = buf.size();
    while (left > 0) {
        const ssize_t n = write(stdin_write_, p, left);
        if (n <= 0)
            return false;
        p += n;
        left -= static_cast<size_t>(n);
    }
    return true;
}

void Process::reader_loop() {
    char buf[4096];
    for (;;) {
        const ssize_t n = read(stdout_read_, buf, sizeof(buf));
        if (n <= 0)
            break;
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.append(buf, static_cast<size_t>(n));
        size_t pos;
        while ((pos = pending_.find('\n')) != std::string::npos) {
            lines_.push_back(pending_.substr(0, pos));
            pending_.erase(0, pos + 1);
        }
        cv_.notify_all();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    eof_ = true;
    cv_.notify_all();
}

bool Process::has_exited() {
    if (exited_)
        return true;
    if (pid_ < 0)
        return false;
    int status = 0;
    const pid_t r = waitpid(pid_, &status, WNOHANG);
    if (r == pid_) {
        exited_ = true;
        running_ = false;
        return true;
    }
    return false;
}

void Process::reap() {
    if (pid_ >= 0 && !exited_) {
        int status = 0;
        waitpid(pid_, &status, 0);
        exited_ = true;
        running_ = false;
    }
}

void Process::kill() {
    if (pid_ >= 0)
        ::kill(pid_, SIGKILL);
}

void Process::close_child_pipes() {
    if (stdin_write_ >= 0) {
        close(stdin_write_);
        stdin_write_ = -1;
    }
    stdin_open_ = false;
}

#endif

// ---- Shared logic ----

static std::string strip(std::string s) {
    const std::string_view ws = " \t\n\r";
    const size_t first = s.find_first_not_of(ws);
    if (first == std::string::npos)
        return {};
    const size_t last = s.find_last_not_of(ws);
    return s.substr(first, last - first + 1);
}

bool Process::read_line(std::string& out, double timeout_s) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(timeout_s));
    const bool ready = cv_.wait_until(lock, deadline, [this] { return !lines_.empty() || eof_; });
    if (!ready && lines_.empty())
        return false;
    if (lines_.empty())
        return false; // EOF
    out = strip(lines_.front());
    lines_.pop_front();
    return true;
}

void Process::shutdown(double timeout_s) {
    if (!running_)
        return;
    // Graceful: ask the engine to exit and close its stdin.
    static_cast<void>(write_line("exit"));
    close_child_pipes();

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(timeout_s));
    while (!has_exited() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    if (!has_exited()) {
        kill();
        reap();
    }
    running_ = false;
    if (reader_.joinable())
        reader_.join();
#ifdef _WIN32
    if (stdout_read_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stdout_read_));
        stdout_read_ = nullptr;
    }
#else
    if (stdout_read_ >= 0) {
        close(stdout_read_);
        stdout_read_ = -1;
    }
#endif
}

} // namespace intsect::arenant

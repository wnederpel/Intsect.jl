#pragma once

// Cross-platform child process with piped stdin/stdout.
//
// The arenant talks to UHP engines over pipes, so this is the one place that
// deals in OS process APIs. A background reader thread turns the byte stream
// into lines so read_line() can honor a timeout. stderr of the child is merged
// into stdout, mirroring the Julia arenant's `pipeline(cmd; stderr=stdout)`.

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace intsect::arenant {

class Process {
  public:
    Process() = default;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    Process(Process&&) = delete;
    Process& operator=(Process&&) = delete;
    ~Process();

    // Spawns the process with stderr merged into stdout.
    // Returns false if the process could not be started at all.
    [[nodiscard]] bool spawn(const std::vector<std::string>& args);

    // Writes one line (appends '\n') to the child's stdin.
    [[nodiscard]] bool write_line(std::string_view line);

    // Reads one line, stripped of surrounding whitespace.
    // Returns false on timeout or when the child's output has ended.
    [[nodiscard]] bool read_line(std::string& out, double timeout_s);

    // True once the child has exited (reaps it on POSIX).
    bool has_exited();

    // Sends "exit", closes stdin, waits up to timeout_s, then kills the child
    // if it is still running. Safe to call on an already-exited child.
    void shutdown(double timeout_s);

    [[nodiscard]] bool is_running() const {
        return running_;
    }

  private:
    void reader_loop();
    void close_child_pipes();
    void kill();
    void reap();

    // Platform-specific state, defined in process.cpp.
#ifdef _WIN32
    void* proc_handle_ = nullptr; // HANDLE
    void* stdin_write_ = nullptr; // HANDLE
    void* stdout_read_ = nullptr; // HANDLE
#else
    int pid_ = -1;
    int stdin_write_ = -1; // parent writes here
    int stdout_read_ = -1; // parent reads here
#endif

    bool running_ = false;
    bool exited_ = false;
    bool stdin_open_ = false;

    std::thread reader_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> lines_;
    std::string pending_; // partial line bytes
    bool eof_ = false;
};

} // namespace intsect::arenant

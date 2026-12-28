#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>

namespace maketex {

struct ProcessResult {
    int exitCode = -1; // -1 when the process was killed or died by signal
    // The signal that ended it, when that was not maketex's doing (POSIX;
    // Windows reports a crash through exitCode).
    std::optional<int> termSignal;
    std::string stdoutOutput;
    std::string stderrOutput;
    bool timedOut = false; // killed because the timeout expired
    bool cancelled = false; // killed because the stop token fired
    // Some output was dropped to respect WaitLimits::maxOutputBytes.
    bool outputTruncated = false;
};

// How long wait() may block, and how a caller can interrupt it.
struct WaitLimits {
    // Kill the process (SIGTERM, then SIGKILL after a grace period) once it
    // has run this long, whether or not it still has its output open. Unset
    // waits indefinitely.
    std::optional<std::chrono::milliseconds> timeout;
    // Kill the process when stop is requested — how watch mode's quit
    // interrupts an engine pass.
    std::stop_token stop;
    // Keep at most about this many bytes of each of stdout and stderr: the
    // first and last halves, with a line where the middle was dropped (see
    // BoundedOutput). The rest is still read, so the process never blocks
    // on a full pipe. Unset keeps everything.
    std::optional<std::size_t> maxOutputBytes;
};

// How a process that ran to its end ended, to follow its name in a message:
// "exited with code 1", or for one that crashed or was killed "crashed
// (segmentation fault)". Knows the Windows crash codes on every platform.
std::string describeExit(int exitCode, std::optional<int> termSignal);

// Whether it ended by a crash or a signal rather than by exiting.
bool endedAbnormally(int exitCode, std::optional<int> termSignal);

// Launches a subprocess and captures its stdout and stderr. Its stdin is
// /dev/null — TeX must never wait on the user's terminal (which watch
// mode's TUI owns), and nonstopmode makes it not ask.
// Construction spawns immediately; call wait() to block until exit.
// The destructor terminates (SIGTERM, then SIGKILL) and reaps the process if
// wait() was never called.
class Process {
public:
    // Spawns the process. Throws std::system_error on spawn failure.
    // argv[0] is looked up via PATH (posix_spawnp semantics).
    // If workingDir is non-empty the child process starts in that directory.
    // extraEnv entries are added to the inherited environment, overriding
    // any variable of the same name. With inheritEnvironment false the child
    // gets extraEnv alone: nothing of this process's environment (secrets a
    // server holds) reaches it, so extraEnv must supply PATH, HOME and the
    // like (SystemRoot on Windows) itself. argv[0] is still found through
    // this process's PATH.
    explicit Process(std::span<const std::string> argv,
        const std::filesystem::path& workingDir = { },
        std::span<const std::pair<std::string, std::string>> extraEnv = { },
        bool inheritEnvironment = true);

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    Process(Process&&) noexcept;
    Process& operator=(Process&&) noexcept;

    ~Process();

    // Drains stdout and stderr, then waits for the process to exit.
    // Call at most once; behaviour is undefined if called twice.
    ProcessResult wait(const WaitLimits& limits = { });

    // Asks the process to stop (SIGTERM on POSIX). Safe to call multiple
    // times or before wait().
    void kill() noexcept;

    // The operating system's id for the process (its pid).
    int id() const noexcept;

    // Kills every process now running, and whatever those started, without
    // waiting for any to clean up, and lets no more start. For a program
    // about to exit without unwinding, such as on a second Ctrl-C. Windows
    // does this by itself when a program ends.
    static void endAll() noexcept;

private:
    // The platform's handles (a pid and pipe fds on POSIX), defined in
    // ProcessPosix.cpp / ProcessWindows.cpp so no system header leaks here.
    // Its destructor terminates and reaps a process wait() never collected.
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace maketex

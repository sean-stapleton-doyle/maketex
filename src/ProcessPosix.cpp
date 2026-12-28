#include "maketex/Process.h"

#include "maketex/BoundedOutput.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdexcept>
#include <string_view>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

// Not declared in <unistd.h> on macOS; required by posix_spawnp.
extern char** environ;

namespace maketex {

namespace {

    // poll's revents is a short and its masks are ints: test them unsigned.
    bool hasEvent(short revents, int mask)
    {
        return (static_cast<unsigned>(static_cast<unsigned short>(revents)) & static_cast<unsigned>(mask)) != 0;
    }

    // Closes a raw fd on scope exit.
    // Replace with std::scope_exit once Apple's libc++ ships it (C++26).
    struct FdGuard {
        int fd;
        ~FdGuard()
        {
            if (fd >= 0)
                ::close(fd);
        }
    };

    // The children not reaped yet, for Process::endAll. The lock is held
    // while one is spawned or reaped, so endAll misses none that is just
    // starting, and never signals an id the system has given away again.
    struct LiveChildren {
        std::mutex mutex;
        std::vector<pid_t> pids;
        bool closed = false; // endAll ran
    };

    LiveChildren& liveChildren()
    {
        static LiveChildren children;
        return children;
    }

    // A pipe whose ends no program inherits, unless told to.
    int makePipe(int (&fds)[2])
    {
#ifdef __APPLE__
        // No pipe2. Nothing leaks in between: every spawn below closes all
        // descriptors by default.
        if (::pipe(fds) != 0)
            return -1;
        for (int fd : fds)
            ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        return 0;
#else
        // In one step: a program another thread starts between two would
        // inherit the write end, and keep this pipe from ever ending.
        return ::pipe2(fds, O_CLOEXEC);
#endif
    }

} // namespace

struct Process::Impl {
    pid_t pid { -1 };
    int stdoutFd { -1 };
    int stderrFd { -1 };

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    ~Impl()
    {
        // Close our pipe ends first so a child blocked writing into a full
        // pipe sees EPIPE instead of hanging the reap.
        if (stdoutFd != -1)
            ::close(std::exchange(stdoutFd, -1));
        if (stderrFd != -1)
            ::close(std::exchange(stderrFd, -1));
        if (pid != -1)
            terminateAndReap();
    }

    // SIGTERM, a grace period for cleanup, then SIGKILL; reaps the child.
    void terminateAndReap() noexcept;

    // Reaps the child if it has ended, and gives its wait status. Sets
    // error when there is no such child to wait for.
    std::optional<int> reapIfEnded(std::error_code& error) noexcept;

    // Waits for the child to end; nothing if giveUp said so first.
    template <typename GiveUp>
    std::optional<int> waitForEnd(const GiveUp& giveUp);
};

Process::Process(std::span<const std::string> argv,
    const std::filesystem::path& workingDir,
    std::span<const std::pair<std::string, std::string>> extraEnv,
    bool inheritEnvironment)
{
    if (argv.empty())
        throw std::invalid_argument("Process: argv must not be empty");
    // Allocated before the spawn, so nothing after it can fail and leak a child.
    m_impl = std::make_unique<Impl>();

    int pOut[2];
    int pErr[2];
    if (makePipe(pOut) != 0)
        throw std::system_error(errno, std::system_category(), "pipe(stdout)");
    // Guard all four ends so they're closed if anything below throws.
    FdGuard gOut0 { pOut[0] }, gOut1 { pOut[1] };
    FdGuard gErr0 { -1 }, gErr1 { -1 };

    if (makePipe(pErr) != 0)
        throw std::system_error(errno, std::system_category(), "pipe(stderr)");
    gErr0.fd = pErr[0];
    gErr1.fd = pErr[1];

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (!workingDir.empty()) {
#ifdef MAKETEX_HAVE_SPAWN_ADDCHDIR
        posix_spawn_file_actions_addchdir(&fa, workingDir.c_str());
#else
        posix_spawn_file_actions_addchdir_np(&fa, workingDir.c_str());
#endif
    }
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, pOut[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, pErr[1], STDERR_FILENO);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // The child starts with nothing blocked and default dispositions, even
    // when this process blocks signals to handle them on its own thread —
    // otherwise TeX would inherit the mask and ignore our SIGTERM.
    sigset_t noSignals;
    sigemptyset(&noSignals);
    posix_spawnattr_setsigmask(&attr, &noSignals);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (int sig : { SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGUSR1 })
        sigaddset(&defaults, sig);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    // The child leads a process group of its own, so stopping it also stops
    // whatever it started (a shell-escape command, epstopdf, gs). It never
    // needs the terminal: stdin is /dev/null and its output goes to pipes.
    posix_spawnattr_setpgroup(&attr, 0);
    // The flag macros are plain ints; combine them unsigned.
    auto flags = static_cast<unsigned>(POSIX_SPAWN_SETSIGMASK) | static_cast<unsigned>(POSIX_SPAWN_SETSIGDEF)
        | static_cast<unsigned>(POSIX_SPAWN_SETPGROUP);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    // macOS: the child gets only the descriptors set up above, never one
    // the parent happens to hold (the state database, a watched file).
    flags |= static_cast<unsigned>(POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
    posix_spawnattr_setflags(&attr, static_cast<short>(flags));

    std::vector<char*> cargv;
    cargv.reserve(argv.size() + 1);
    for (const auto& s : argv)
        cargv.push_back(const_cast<char*>(s.c_str())); // NOLINT — POSIX API
    cargv.push_back(nullptr);

    // Inherited environment (unless a clean one was asked for) with extraEnv
    // overrides appended. envStorage owns the "KEY=VALUE" strings; cenvp
    // must outlive posix_spawnp only.
    std::vector<std::string> envStorage;
    std::vector<char*> cenv;
    char** cenvp = environ;
    if (!extraEnv.empty() || !inheritEnvironment) {
        auto overridden = [&](std::string_view entry) {
            auto eq = entry.find('=');
            auto name = entry.substr(0, eq);
            for (const auto& [key, value] : extraEnv)
                if (key == name)
                    return true;
            return false;
        };
        for (char** e = environ; inheritEnvironment && *e; ++e)
            if (!overridden(*e))
                cenv.push_back(*e);
        envStorage.reserve(extraEnv.size());
        for (const auto& [key, value] : extraEnv) {
            std::string entry = key;
            entry += '=';
            entry += value;
            envStorage.push_back(std::move(entry));
            cenv.push_back(envStorage.back().data());
        }
        cenv.push_back(nullptr);
        cenvp = cenv.data();
    }

    pid_t pid = -1;
    int err = ECANCELED;
    {
        auto& children = liveChildren();
        std::lock_guard lock(children.mutex);
        children.pids.reserve(children.pids.size() + 1); // may fail: before the spawn
        if (!children.closed)
            err = ::posix_spawnp(&pid, cargv[0], &fa, &attr, cargv.data(), cenvp);
        if (err == 0)
            children.pids.push_back(pid);
    }
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);

    if (err != 0)
        throw std::system_error(err, std::system_category(),
            std::string("posix_spawnp: ") + cargv[0]);

    // Spawn succeeded — parent takes ownership of the read ends and releases
    // the guards so they aren't closed on scope exit.
    m_impl->pid = pid;
    m_impl->stdoutFd = pOut[0];
    m_impl->stderrFd = pErr[0];
    gOut0.fd = -1;
    gErr0.fd = -1;
    // Write ends (gOut1, gErr1) are intentionally left to close via RAII;
    // the parent must not hold them open or the pipes never reach EOF.
}

Process::Process(Process&&) noexcept = default;
Process& Process::operator=(Process&&) noexcept = default;
Process::~Process() = default;

int Process::id() const noexcept
{
    return m_impl ? static_cast<int>(m_impl->pid) : -1;
}

void Process::kill() noexcept
{
    if (m_impl && m_impl->pid != -1)
        ::kill(-m_impl->pid, SIGTERM); // the child's whole process group
}

void Process::endAll() noexcept
{
    auto& children = liveChildren();
    std::lock_guard lock(children.mutex);
    children.closed = true;
    for (pid_t pid : children.pids)
        ::kill(-pid, SIGKILL);
}

std::optional<int> Process::Impl::reapIfEnded(std::error_code& error) noexcept
{
    auto& children = liveChildren();
    std::lock_guard lock(children.mutex);
    int status = 0;
    pid_t reaped = 0;
    do
        reaped = ::waitpid(pid, &status, WNOHANG);
    while (reaped < 0 && errno == EINTR);
    if (reaped == 0)
        return std::nullopt;
    if (reaped < 0)
        error = std::error_code(errno, std::system_category());
    std::erase(children.pids, pid);
    pid = -1;
    return reaped < 0 ? std::nullopt : std::optional { status };
}

template <typename GiveUp>
std::optional<int> Process::Impl::waitForEnd(const GiveUp& giveUp)
{
    // Most programs end right after they close their output, so look again
    // soon at first, then less and less often.
    constexpr useconds_t kLongestPause = 10'000;
    useconds_t pause = 50;
    while (true) {
        std::error_code error;
        if (auto status = reapIfEnded(error))
            return status;
        if (error)
            throw std::system_error(error, "waitpid");
        if (giveUp())
            return std::nullopt;
        ::usleep(pause);
        pause = std::min(pause * 2, kLongestPause);
    }
}

void Process::Impl::terminateAndReap() noexcept
{
    using namespace std::chrono_literals;
    // Signals go to the child's process group (-pid): TeX and anything it
    // started. TeX and the tools exit promptly on SIGTERM; something wedged
    // (a shell-escape child ignoring signals) gets SIGKILL after the grace.
    const pid_t group = pid;
    ::kill(-group, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    std::error_code error;
    while (!reapIfEnded(error) && !error) {
        if (std::chrono::steady_clock::now() >= deadline)
            ::kill(-group, SIGKILL);
        ::usleep(10'000);
    }
    // A grandchild that outlived its parent (one ignoring SIGTERM) is still
    // in the group; the group id cannot be reused while it is.
    ::kill(-group, SIGKILL);
}

ProcessResult Process::wait(const WaitLimits& limits)
{
    using Clock = std::chrono::steady_clock;
    ProcessResult result;
    auto& self = *m_impl;

    struct pollfd fds[2] = {
        { self.stdoutFd, POLLIN, 0 },
        { self.stderrFd, POLLIN, 0 },
    };
    BoundedOutput outputs[2] = { BoundedOutput(limits.maxOutputBytes), BoundedOutput(limits.maxOutputBytes) };
    // Moves what was kept into result, on every return path below.
    auto collect = [&] {
        result.outputTruncated = outputs[0].truncated() || outputs[1].truncated();
        result.stdoutOutput = outputs[0].take();
        result.stderrOutput = outputs[1].take();
    };
    int open = 2;

    // Closes one pipe end and mirrors the change into the member fd, so the
    // destructor never double-closes if poll/read throws mid-drain.
    auto closeEnd = [&](int i) {
        ::close(fds[i].fd);
        fds[i].fd = -1;
        (i == 0 ? self.stdoutFd : self.stderrFd) = -1;
        --open;
    };

    std::optional<Clock::time_point> deadline;
    if (limits.timeout)
        deadline = Clock::now() + *limits.timeout;
    // With a limit to watch, wake periodically to check it; otherwise block.
    const bool limited = deadline || limits.stop.stop_possible();
    constexpr int kSliceMs = 100;

    std::array<char, 65536> buf;

    auto limitReached = [&] {
        if (limits.stop.stop_requested())
            result.cancelled = true;
        else if (deadline && Clock::now() >= *deadline)
            result.timedOut = true;
        return result.cancelled || result.timedOut;
    };

    while (open > 0 && !limitReached()) {
        int n = ::poll(fds, 2, limited ? kSliceMs : -1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::system_category(), "poll");
        }
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0)
                continue;
            if (hasEvent(fds[i].revents, POLLIN | POLLHUP)) {
                ssize_t r = ::read(fds[i].fd, buf.data(), buf.size());
                if (r > 0)
                    outputs[i].append({ buf.data(), static_cast<size_t>(r) });
                else if (r == 0 || errno != EINTR)
                    closeEnd(i); // EOF, or a real read error
            } else if (hasEvent(fds[i].revents, POLLERR | POLLNVAL)) {
                closeEnd(i);
            }
        }
    }

    // A program can close its output and run on: the limits still hold.
    std::optional<int> ended;
    if (!result.cancelled && !result.timedOut)
        ended = self.waitForEnd(limitReached);
    if (!ended) {
        for (int i = 0; i < 2; ++i)
            if (fds[i].fd >= 0)
                closeEnd(i);
        self.terminateAndReap();
        collect();
        result.exitCode = -1;
        return result;
    }

    const int status = *ended;
    collect();
    result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (WIFSIGNALED(status))
        result.termSignal = WTERMSIG(status);
    return result;
}

} // namespace maketex

#include "maketex/build/BuildLock.h"

#include "maketex/Build.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <chrono>
#include <thread>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::build {

namespace {

    // A held lock is polled, not blocked on: nothing else lets the wait end
    // when a stop is requested.
    constexpr std::chrono::milliseconds kRetryInterval { 50 };

} // namespace

#ifdef _WIN32

BuildLock::BuildLock(const fs::path& path, const std::stop_token& stop,
    const std::function<void()>& onWait)
    : m_handle(INVALID_HANDLE_VALUE)
{
    bool waited = false;
    // A file its last holder deleted keeps its name until every handle on
    // it closes, and cannot be opened meanwhile: retry that for a moment.
    int openRetries = 0;
    while (true) {
        HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
            // A link at the lock's name is opened itself, not followed.
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            if (openRetries-- > 0 && ::GetLastError() == ERROR_ACCESS_DENIED) {
                std::this_thread::sleep_for(kRetryInterval);
                continue;
            }
            return;
        }
        // The whole file (every byte offset).
        OVERLAPPED whole { };
        while (!::LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
            0, MAXDWORD, MAXDWORD, &whole)) {
            if (::GetLastError() != ERROR_LOCK_VIOLATION || stop.stop_requested()) {
                ::CloseHandle(handle);
                return;
            }
            if (!std::exchange(waited, true) && onWait)
                onWait();
            std::this_thread::sleep_for(kRetryInterval);
        }
        FILE_STANDARD_INFO info { };
        if (::GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof(info))
            && (info.DeletePending || info.NumberOfLinks == 0)) {
            ::CloseHandle(handle);
            openRetries = 20;
            continue;
        }
        m_handle = handle;
        return;
    }
}

BuildLock::~BuildLock()
{
    if (m_handle == INVALID_HANDLE_VALUE)
        return;
    // Closing the handle releases the lock too, but only "when the system
    // gets to it"; unlock first so a waiting build starts at once.
    OVERLAPPED whole { };
    ::UnlockFileEx(m_handle, 0, MAXDWORD, MAXDWORD, &whole);
    ::CloseHandle(m_handle);
}

#else

namespace {

    // Whether path still names the file open as fd: its last holder may
    // have deleted it while we waited.
    bool stillNames(const fs::path& path, int fd)
    {
        struct stat held { };
        struct stat named { };
        return ::fstat(fd, &held) == 0 && ::lstat(path.c_str(), &named) == 0
            && held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    }

} // namespace

BuildLock::BuildLock(const fs::path& path, const std::stop_token& stop,
    const std::function<void()>& onWait)
    : m_fd(-1)
{
    bool waited = false;
    while (true) {
        // O_NOFOLLOW: a link at the lock's name is neither followed (creating
        // or locking whatever it leads to) nor used; the build goes unlocked.
        int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0)
            return;
        while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno == EINTR)
                continue;
            if (errno != EWOULDBLOCK || stop.stop_requested()) {
                ::close(fd);
                return;
            }
            if (!std::exchange(waited, true) && onWait)
                onWait();
            std::this_thread::sleep_for(kRetryInterval);
        }
        if (stillNames(path, fd)) {
            m_fd = fd;
            return;
        }
        ::close(fd);
    }
}

BuildLock::~BuildLock()
{
    if (m_fd >= 0)
        ::close(m_fd); // releases the lock
}

#endif

} // namespace maketex::build

namespace maketex {

fs::path buildLockPath(const fs::path& outDir, const std::string& jobName)
{
    return outDir / ("." + jobName + ".lock");
}

} // namespace maketex

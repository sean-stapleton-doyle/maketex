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
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace maketex::build {

#ifdef _WIN32

BuildLock::BuildLock(const fs::path& path)
    : m_handle(::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
          // A link at the lock's name is opened itself, not followed.
          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr))
{
    if (m_handle == INVALID_HANDLE_VALUE)
        return;
    // Blocks until the whole file (every byte offset) is ours.
    OVERLAPPED whole { };
    if (!::LockFileEx(m_handle, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &whole)) {
        ::CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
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

BuildLock::BuildLock(const fs::path& path)
    // O_NOFOLLOW: a link at the lock's name is neither followed (creating
    // or locking whatever it leads to) nor used; the build goes unlocked.
    : m_fd(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600))
{
    if (m_fd >= 0)
        while (::flock(m_fd, LOCK_EX) != 0 && errno == EINTR) { }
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

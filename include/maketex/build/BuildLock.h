#pragma once

#include <filesystem>
#include <functional>
#include <stop_token>

namespace maketex::build {

// An exclusive lock on a lock file (flock(2) on POSIX, LockFileEx on
// Windows), released on destruction. Lock trouble (an unwritable directory)
// is not fatal: the build proceeds unlocked, as before locks existed.
//
// The holder may delete the lock file (`maketex clean --all`): whoever was
// waiting on it takes the lock on the file that has the name now, so two
// holders can never each own a different file.
class BuildLock {
public:
    // Waits until the lock is free, or until stop is requested: the caller
    // checks stop then, the lock not being held. onWait is called once, when
    // someone else turns out to hold it.
    explicit BuildLock(const std::filesystem::path& path, const std::stop_token& stop = { },
        const std::function<void()>& onWait = { });
    ~BuildLock();

    BuildLock(const BuildLock&) = delete;
    BuildLock& operator=(const BuildLock&) = delete;

private:
#ifdef _WIN32
    void* m_handle; // HANDLE; INVALID_HANDLE_VALUE when unlocked
#else
    int m_fd; // -1 when unlocked
#endif
};

} // namespace maketex::build

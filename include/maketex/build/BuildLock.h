#pragma once

#include <filesystem>

namespace maketex::build {

// An exclusive lock on a lock file (flock(2) on POSIX, LockFileEx on
// Windows), released on destruction. Lock trouble (an unwritable directory)
// is not fatal: the build proceeds unlocked, as before locks existed.
class BuildLock {
public:
    explicit BuildLock(const std::filesystem::path& path);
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

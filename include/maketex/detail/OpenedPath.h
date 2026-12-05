#pragma once

#include <filesystem>
#include <optional>

namespace maketex::detail {

// Where an open file or directory really is, every symlink resolved, as
// the system reports it for the descriptor (Linux: /proc/self/fd; macOS:
// F_GETPATH) or, on Windows, for the handle (GetFinalPathNameByHandleW,
// without its \\?\ prefix). Nothing where the system cannot say. What
// RegularFile and NewFile check a ReadGuard against.
#ifdef _WIN32
std::optional<std::filesystem::path> openedPath(void* handle);
#else
std::optional<std::filesystem::path> openedPath(int fd);
#endif

} // namespace maketex::detail

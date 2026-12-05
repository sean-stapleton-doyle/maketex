#include "maketex/detail/OpenedPath.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <string>
#else
#include <fcntl.h>
#ifdef __APPLE__
#include <array>
#include <sys/param.h>
#endif
#ifdef __linux__
#include <string>
#include <system_error>
#endif
#endif

namespace fs = std::filesystem;

namespace maketex::detail {

#ifdef _WIN32
std::optional<fs::path> openedPath(void* handle)
{
    std::wstring buffer(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 2; ++attempt) {
        DWORD n = ::GetFinalPathNameByHandleW(
            handle, buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0)
            return std::nullopt;
        if (n < buffer.size()) {
            buffer.resize(n);
            if (buffer.starts_with(L"\\\\?\\UNC\\"))
                return fs::path(L"\\\\" + buffer.substr(8));
            if (buffer.starts_with(L"\\\\?\\"))
                return fs::path(buffer.substr(4));
            return fs::path(buffer);
        }
        buffer.resize(n); // n is the size needed, terminator included
    }
    return std::nullopt;
}
#else
std::optional<fs::path> openedPath([[maybe_unused]] int fd)
{
#if defined(__APPLE__)
    std::array<char, MAXPATHLEN> buffer { };
    if (::fcntl(fd, F_GETPATH, buffer.data()) == -1)
        return std::nullopt;
    return fs::path(buffer.data());
#elif defined(__linux__)
    std::error_code ec;
    auto path = fs::read_symlink("/proc/self/fd/" + std::to_string(fd), ec);
    if (ec)
        return std::nullopt;
    return path;
#else
    return std::nullopt;
#endif
}
#endif

} // namespace maketex::detail

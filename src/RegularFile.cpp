#include "maketex/RegularFile.h"

#include "maketex/detail/OpenedPath.h"

#include <array>
#include <cerrno>
#include <streambuf>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace maketex {

namespace {

    std::error_code lastError()
    {
#ifdef _WIN32
        return { static_cast<int>(::GetLastError()), std::system_category() };
#else
        return { errno, std::generic_category() };
#endif
    }

    // Reads a CRT file descriptor (an fd on POSIX; on Windows one made from
    // the handle, which does the text-mode translation std::ifstream does).
    class DescriptorBuffer : public std::streambuf {
    public:
        explicit DescriptorBuffer(int fd)
            : m_fd(fd)
        {
        }

        DescriptorBuffer(const DescriptorBuffer&) = delete;
        DescriptorBuffer& operator=(const DescriptorBuffer&) = delete;

        ~DescriptorBuffer() override
        {
#ifdef _WIN32
            ::_close(m_fd);
#else
            ::close(m_fd);
#endif
        }

        std::error_code error() const { return m_error; }

    protected:
        int_type underflow() override
        {
            if (gptr() < egptr())
                return traits_type::to_int_type(*gptr());
#ifdef _WIN32
            int n = ::_read(m_fd, m_buffer.data(), static_cast<unsigned>(m_buffer.size()));
#else
            ssize_t n = 0;
            do
                n = ::read(m_fd, m_buffer.data(), m_buffer.size());
            while (n < 0 && errno == EINTR);
#endif
            if (n < 0)
                m_error = std::error_code(errno, std::generic_category());
            if (n <= 0)
                return traits_type::eof();
            setg(m_buffer.data(), m_buffer.data(), m_buffer.data() + n);
            return traits_type::to_int_type(*gptr());
        }

    private:
        int m_fd;
        std::error_code m_error;
        std::array<char, std::size_t { 64 } * 1024> m_buffer { };
    };

} // namespace

struct RegularFile::Impl {
    explicit Impl(int fd)
        : buffer(fd)
        , stream(&buffer)
    {
    }

    DescriptorBuffer buffer;
    std::istream stream;
};

std::expected<RegularFile, std::error_code> RegularFile::open(
    const fs::path& path, const ReadGuard& guard, Mode mode)
{
#ifdef _WIN32
    // Backup semantics so a directory opens too and is reported as one.
    HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return std::unexpected(lastError());
    auto refuse = [handle](std::errc why) {
        ::CloseHandle(handle);
        return std::unexpected(std::make_error_code(why));
    };
    BY_HANDLE_FILE_INFORMATION info { };
    if (!::GetFileInformationByHandle(handle, &info)) {
        auto error = lastError();
        ::CloseHandle(handle);
        return std::unexpected(error);
    }
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return refuse(std::errc::is_a_directory);
    // NUL, CON and the like are character devices; pipes are FILE_TYPE_PIPE.
    if (::GetFileType(handle) != FILE_TYPE_DISK)
        return refuse(std::errc::not_supported);
    if (guard.confined()) {
        auto real = detail::openedPath(handle);
        if (!real || !guard.allows(*real))
            return refuse(std::errc::permission_denied);
    }
    int fd = ::_open_osfhandle(
        reinterpret_cast<intptr_t>(handle), _O_RDONLY | (mode == Mode::Text ? _O_TEXT : _O_BINARY));
    if (fd == -1) {
        ::CloseHandle(handle);
        return std::unexpected(std::make_error_code(std::errc::io_error));
    }
#else
    (void)mode; // POSIX reads text and binary alike, as std::ifstream does
    // A FIFO or a device is not even opened when it can be seen beforehand:
    // opening one does something (a FIFO's waiting writer is released, some
    // devices act on open). What decides is the check after the open, on
    // what was opened, in case the path was swapped in between.
    if (struct stat before { }; ::stat(path.c_str(), &before) == 0
        && !S_ISREG(before.st_mode) && !S_ISDIR(before.st_mode))
        return std::unexpected(std::make_error_code(std::errc::not_supported));
    // O_NONBLOCK: opening a FIFO with no writer would otherwise wait for one.
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
        return std::unexpected(lastError());
    auto refuse = [fd](std::errc why) {
        ::close(fd);
        return std::unexpected(std::make_error_code(why));
    };
    struct stat st { };
    if (::fstat(fd, &st) != 0) {
        auto error = lastError();
        ::close(fd);
        return std::unexpected(error);
    }
    if (S_ISDIR(st.st_mode))
        return refuse(std::errc::is_a_directory);
    if (!S_ISREG(st.st_mode))
        return refuse(std::errc::not_supported);
    if (guard.confined()) {
        auto real = detail::openedPath(fd);
        if (!real || !guard.allows(*real))
            return refuse(std::errc::permission_denied);
    }
    // A regular file ignores O_NONBLOCK; cleared so reads are plainly blocking.
    if (int flags = ::fcntl(fd, F_GETFL); flags != -1)
        ::fcntl(fd, F_SETFL, static_cast<unsigned>(flags) & ~static_cast<unsigned>(O_NONBLOCK));
#endif
    return RegularFile(std::make_unique<Impl>(fd));
}

RegularFile::RegularFile(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

RegularFile::RegularFile(RegularFile&&) noexcept = default;
RegularFile& RegularFile::operator=(RegularFile&&) noexcept = default;
RegularFile::~RegularFile() = default;

std::istream& RegularFile::stream()
{
    return m_impl->stream;
}

std::error_code RegularFile::readError() const
{
    return m_impl->buffer.error();
}

} // namespace maketex

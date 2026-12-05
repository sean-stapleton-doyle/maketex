#include "maketex/NewFile.h"

#include "maketex/detail/OpenedPath.h"

#include <array>
#include <cerrno>
#include <streambuf>
#include <string>
#include <tuple>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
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

    // Writes to a CRT file descriptor, remembering the first error.
    class WriteBuffer : public std::streambuf {
    public:
        explicit WriteBuffer(int fd)
            : m_fd(fd)
        {
            setp(m_buffer.data(), m_buffer.data() + m_buffer.size());
        }

        WriteBuffer(const WriteBuffer&) = delete;
        WriteBuffer& operator=(const WriteBuffer&) = delete;

        // Nothing to report an error to here: close() is how to see one.
        ~WriteBuffer() override { std::ignore = close(); }

        // Writes out what is buffered and closes: the first error, if any.
        std::error_code close()
        {
            if (m_fd < 0)
                return m_error;
            flush();
#ifdef _WIN32
            if (::_close(m_fd) != 0 && !m_error)
                m_error = std::error_code(errno, std::generic_category());
#else
            if (::close(m_fd) != 0 && !m_error)
                m_error = lastError();
#endif
            m_fd = -1;
            return m_error;
        }

    protected:
        int_type overflow(int_type c) override
        {
            if (!flush())
                return traits_type::eof();
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                *pptr() = traits_type::to_char_type(c);
                pbump(1);
            }
            return traits_type::not_eof(c);
        }

        int sync() override { return flush() ? 0 : -1; }

    private:
        bool flush()
        {
            const char* next = pbase();
            while (next < pptr() && !m_error) {
                auto left = pptr() - next;
#ifdef _WIN32
                int n = ::_write(m_fd, next, static_cast<unsigned>(left));
                if (n < 0)
                    m_error = std::error_code(errno, std::generic_category());
#else
                ssize_t n = ::write(m_fd, next, static_cast<size_t>(left));
                if (n < 0 && errno != EINTR)
                    m_error = lastError();
#endif
                if (n > 0)
                    next += n;
            }
            setp(m_buffer.data(), m_buffer.data() + m_buffer.size());
            return !m_error;
        }

        int m_fd;
        std::error_code m_error;
        std::array<char, std::size_t { 64 } * 1024> m_buffer { };
    };

} // namespace

struct NewFile::Impl {
#ifdef _WIN32
    Impl(fs::path filePath, int fd)
        : path(std::move(filePath))
        , buffer(fd)
        , stream(&buffer)
    {
    }

    fs::path path;
#else
    Impl(int dir, std::string fileName, int fd)
        : dirFd(dir)
        , name(std::move(fileName))
        , buffer(fd)
        , stream(&buffer)
    {
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    ~Impl() { ::close(dirFd); }

    // The directory as checked, kept open so the rename happens in it.
    int dirFd;
    std::string name;
#endif
    WriteBuffer buffer;
    std::ostream stream;
};

std::expected<NewFile, std::error_code> NewFile::create(
    const fs::path& path, const ReadGuard& guard, IfExists ifExists, [[maybe_unused]] fs::perms mode)
{
    auto name = path.filename();
    if (name.empty() || name == "." || name == "..")
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    fs::path dir = path.parent_path().empty() ? fs::path(".") : path.parent_path();

#ifdef _WIN32
    if (guard.confined()) {
        HANDLE dirHandle = ::CreateFileW(dir.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (dirHandle == INVALID_HANDLE_VALUE)
            return std::unexpected(lastError());
        auto real = detail::openedPath(dirHandle);
        ::CloseHandle(dirHandle);
        if (!real || !guard.allows(*real))
            return std::unexpected(std::make_error_code(std::errc::permission_denied));
    }
    // DeleteFileW removes a file symlink itself, not its target.
    if (ifExists == IfExists::Replace && !::DeleteFileW(path.c_str())
        && ::GetLastError() != ERROR_FILE_NOT_FOUND)
        return std::unexpected(lastError());
    // CREATE_NEW fails on any existing name, a link included. Without
    // FILE_FLAG_OPEN_REPARSE_POINT it follows a dangling link and makes
    // the file the link leads to.
    HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        if (::GetLastError() == ERROR_FILE_EXISTS)
            return std::unexpected(std::make_error_code(std::errc::file_exists));
        return std::unexpected(lastError());
    }
    // The directory could have been swapped since it was checked: check
    // where the file was made, and take it back if that is outside.
    if (guard.confined()) {
        auto real = detail::openedPath(handle);
        if (!real || !guard.allows(*real)) {
            FILE_DISPOSITION_INFO remove { TRUE };
            ::SetFileInformationByHandle(handle, FileDispositionInfo, &remove, sizeof remove);
            ::CloseHandle(handle);
            return std::unexpected(std::make_error_code(std::errc::permission_denied));
        }
    }
    int fd = ::_open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_WRONLY | _O_BINARY);
    if (fd == -1) {
        ::CloseHandle(handle);
        ::DeleteFileW(path.c_str());
        return std::unexpected(std::make_error_code(std::errc::io_error));
    }
    return NewFile(std::make_unique<Impl>(path, fd));
#else
    int dirFd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd < 0)
        return std::unexpected(lastError());
    auto fail = [dirFd](std::error_code error) {
        ::close(dirFd);
        return std::unexpected(error);
    };
    if (guard.confined()) {
        auto real = detail::openedPath(dirFd);
        if (!real || !guard.allows(*real))
            return fail(std::make_error_code(std::errc::permission_denied));
    }
    if (ifExists == IfExists::Replace && ::unlinkat(dirFd, name.c_str(), 0) != 0 && errno != ENOENT)
        return fail(lastError());
    // O_EXCL: never through a link at the name, nor onto anything there.
    int fd = ::openat(dirFd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
        static_cast<mode_t>(mode & fs::perms::all));
    if (fd < 0)
        return fail(lastError());
    return NewFile(std::make_unique<Impl>(dirFd, name.string(), fd));
#endif
}

NewFile::NewFile(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

NewFile::NewFile(NewFile&&) noexcept = default;
NewFile& NewFile::operator=(NewFile&&) noexcept = default;
NewFile::~NewFile() = default;

std::ostream& NewFile::stream()
{
    return m_impl->stream;
}

std::error_code NewFile::close()
{
    return m_impl->buffer.close();
}

std::error_code NewFile::renameTo(const fs::path& name)
{
    auto error = close();
#ifdef _WIN32
    fs::path target = m_impl->path.parent_path() / name;
    if (!error && !::MoveFileExW(m_impl->path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING))
        error = lastError();
    if (error)
        ::DeleteFileW(m_impl->path.c_str());
#else
    if (!error && ::renameat(m_impl->dirFd, m_impl->name.c_str(), m_impl->dirFd, name.c_str()) != 0)
        error = lastError();
    if (error)
        ::unlinkat(m_impl->dirFd, m_impl->name.c_str(), 0);
#endif
    return error;
}

} // namespace maketex

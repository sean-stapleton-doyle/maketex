#include "maketex/FileStateTracker.h"
#include "maketex/StateDatabase.h"

#include <cerrno>
#include <chrono>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace maketex {

FileStateTracker::FileStateTracker(const StateDatabase& db, const IFileHasher& hasher)
    : m_db(db)
    , m_hasher(hasher)
{
}

void FileStateTracker::setIgnorePattern(std::string extension, std::regex pattern)
{
    m_ignorePatterns.insert_or_assign(std::move(extension), std::move(pattern));
}

#ifdef _WIN32

std::expected<std::optional<FileStateTracker::FileStat>, std::error_code>
FileStateTracker::statFile(const std::filesystem::path& path)
{
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        auto err = ::GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return std::nullopt;
        return std::unexpected(std::error_code(static_cast<int>(err), std::system_category()));
    }
    // FILETIME counts 100 ns ticks since 1601-01-01; FileState::mtime (and
    // the racy-clean check against system_clock) use ns since 1970-01-01.
    constexpr int64_t kTicksFrom1601To1970 = 116'444'736'000'000'000;
    auto ticks = (static_cast<int64_t>(data.ftLastWriteTime.dwHighDateTime) << 32)
        | static_cast<int64_t>(data.ftLastWriteTime.dwLowDateTime);
    return FileStat {
        .mtimeNanos = (ticks - kTicksFrom1601To1970) * 100,
        .size = (static_cast<int64_t>(data.nFileSizeHigh) << 32)
            | static_cast<int64_t>(data.nFileSizeLow),
        .regular = (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0,
    };
}

#else

std::expected<std::optional<FileStateTracker::FileStat>, std::error_code>
FileStateTracker::statFile(const std::filesystem::path& path)
{
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
        if (errno == ENOENT)
            return std::nullopt;
        return std::unexpected(std::error_code(errno, std::system_category()));
    }
#ifdef __APPLE__
    const auto& ts = st.st_mtimespec;
#else
    const auto& ts = st.st_mtim;
#endif
    return FileStat {
        .mtimeNanos = static_cast<int64_t>(ts.tv_sec) * 1'000'000'000
            + static_cast<int64_t>(ts.tv_nsec),
        .size = static_cast<int64_t>(st.st_size),
        .regular = S_ISREG(st.st_mode),
    };
}

#endif

std::expected<FileState, std::error_code> FileStateTracker::snapshot(
    const std::filesystem::path& path) const
{
    if (!m_guard.allows(path))
        return FileState::absent(path.string());
    auto stat = statFile(path);
    if (!stat)
        return std::unexpected(stat.error());
    if (!*stat || !(*stat)->regular)
        return FileState::absent(path.string());
    auto mtime = (*stat)->mtimeNanos;
    auto size = (*stat)->size;

    // Fast path: reuse the stored hash when mtime and size are unchanged.
    if (auto stored = m_db.getFileState(path.string());
        stored && stored->exists && stored->mtime == mtime && stored->size == size)
        return *stored;

    // Cold path: look up the ignore pattern for this extension, then hash.
    std::optional<std::regex> ignorePattern;
    auto ext = path.extension().string();
    if (!ext.empty() && ext.front() == '.')
        ext = ext.substr(1);
    if (auto it = m_ignorePatterns.find(ext); it != m_ignorePatterns.end())
        ignorePattern = it->second;

    auto hashed = m_hasher.hashFile(path, ignorePattern);
    if (!hashed.has_value())
        return std::unexpected(hashed.error());

    // A file modified within a timestamp tick of now could be rewritten
    // again with the same size and the same mtime (Linux stamps files with
    // a coarse clock, HFS+ to the second, FAT to two seconds), and the fast
    // path would then return this hash for the new content. Like git's
    // "racily clean" entries, such a state is kept without its mtime, so
    // the next lookup hashes again.
    constexpr int64_t kRacyWindowNanos = 3'000'000'000;
    auto nowNanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    bool racy = nowNanos - mtime < kRacyWindowNanos; // also true for future mtimes

    return FileState {
        .path = path.string(),
        .exists = true,
        .mtime = racy ? 0 : mtime,
        .size = size,
        .hash = hashed.value(),
    };
}

} // namespace maketex

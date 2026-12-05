#pragma once

#include "maketex/IFileHasher.h"
#include "maketex/ReadGuard.h"
#include "maketex/StateDatabase.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace maketex {

// Computes and caches FileState for paths, applying the (mtime, size) fast
// path to avoid rehashing files whose metadata is unchanged since the last
// persisted snapshot.
//
// The tracker is read-only with respect to the database — it uses stored
// states only as a fast-path baseline. The loop driver is responsible for
// deciding when to persist updated states back to the database.
class FileStateTracker {
public:
    FileStateTracker(const StateDatabase& db, const IFileHasher& hasher);

    // Register a per-extension ignore-line pattern for hash computation.
    // Extension without leading dot, e.g. "eps" not ".eps".
    void setIgnorePattern(std::string extension, std::regex pattern);

    // Paths the guard refuses are reported absent without being opened.
    void setReadGuard(ReadGuard guard) { m_guard = std::move(guard); }

    // Returns the current FileState for path.
    // Fast path: if the mtime+size from statFile() match the stored state, reuses stored hash.
    // Cold path: reads the file and calls hasher.hashFile() with any registered
    // ignore pattern for the file's extension.
    // Success cases include "file does not exist" — that returns
    // FileState::absent(path). So do a path the read guard refuses and
    // anything that is not a regular file (a FIFO would block the read, a
    // device such as /dev/zero never end it): neither is opened. The error channel carries system errors from
    // statFile/open (permission denied, I/O error, etc.).
    std::expected<FileState, std::error_code> snapshot(
        const std::filesystem::path& path) const;

    // What the fast path compares: the modification time in nanoseconds
    // since the Unix epoch (as stored in FileState::mtime) and the size.
    // Whole-second granularity would let a same-size rewrite within one
    // second falsely hit the fast path and return a stale hash.
    struct FileStat {
        int64_t mtimeNanos = 0;
        int64_t size = 0;
        // False for directories, FIFOs, devices and sockets.
        bool regular = true;
    };

    // The file's FileStat, nullopt when it does not exist, or the system
    // error (permission denied, I/O error) from stat / GetFileAttributesExW.
    static std::expected<std::optional<FileStat>, std::error_code> statFile(
        const std::filesystem::path& path);

private:
    const StateDatabase& m_db;
    const IFileHasher& m_hasher;
    std::unordered_map<std::string, std::regex> m_ignorePatterns;
    ReadGuard m_guard;
};

} // namespace maketex

#pragma once

#include "maketex/ReadGuard.h"

#include <expected>
#include <filesystem>
#include <memory>
#include <ostream>
#include <system_error>

namespace maketex {

// A file maketex writes itself, made afresh so that nothing is written
// through a link: a document, or a project someone shared, can leave a
// symlink to any file at a name maketex writes. Every file maketex writes
// in a project is made this way.
//
// create() makes the file exclusively, never following a link at its
// name. With IfExists::Replace, whatever already has that name is removed
// first: the name only, never what a link there leads to. A directory by
// that name is not removed (the error is the system's). With
// IfExists::Keep, it is left alone and the error is errc::file_exists.
//
// When guard is confined, the directory the file is made in must lie
// inside it, as checked on the directory that was opened (see
// RegularFile): errc::permission_denied otherwise.
//
// The file is made with mode, less the umask; Windows ignores it. The
// default gives no access to others.
class NewFile {
public:
    enum class IfExists {
        Replace,
        Keep,
    };

    static constexpr std::filesystem::perms kDefaultMode = std::filesystem::perms::owner_read
        | std::filesystem::perms::owner_write | std::filesystem::perms::group_read
        | std::filesystem::perms::group_write;

    static std::expected<NewFile, std::error_code> create(const std::filesystem::path& path,
        const ReadGuard& guard = { }, IfExists ifExists = IfExists::Replace,
        std::filesystem::perms mode = kDefaultMode);

    NewFile(NewFile&&) noexcept;
    NewFile& operator=(NewFile&&) noexcept;
    NewFile(const NewFile&) = delete;
    NewFile& operator=(const NewFile&) = delete;
    // Closes the file, if close() or renameTo() has not, and keeps it.
    ~NewFile();

    // Binary: written as given on every platform.
    std::ostream& stream();

    // Writes out what stream() holds and closes the file: the first error
    // writing it, if any. The file is kept either way.
    std::error_code close();

    // close(), then renames the file to name (a file name, not a path) in
    // the same directory, replacing whatever has that name: a link there
    // is replaced, not followed. On any error the file is removed instead.
    std::error_code renameTo(const std::filesystem::path& name);

private:
    struct Impl;
    explicit NewFile(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

} // namespace maketex

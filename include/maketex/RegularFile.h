#pragma once

#include "maketex/ReadGuard.h"

#include <expected>
#include <filesystem>
#include <istream>
#include <memory>
#include <system_error>

namespace maketex {

// A file opened for reading, checked on the file that was opened rather
// than on its path, so nothing swapped in between a check and the open
// gets through. Everything maketex reads because a build named it, or
// because a document could have put it there, is opened this way.
//
// The open itself never blocks, so a FIFO cannot hang it. Refused, with
// the file left unread:
// - a directory: errc::is_a_directory;
// - anything else that is not a regular file, such as a FIFO or a device
//   like /dev/zero: errc::not_supported;
// - when guard is confined, a file whose real path, the one the open
//   reached after every symlink, is outside guard's roots:
//   errc::permission_denied. Where the real path cannot be found, the file
//   is refused too.
// Otherwise the error is the open's own, such as
// errc::no_such_file_or_directory.
class RegularFile {
public:
    // As std::ifstream: Text without std::ios::binary, which on Windows
    // reads CRLF as LF.
    enum class Mode {
        Text,
        Binary,
    };

    static std::expected<RegularFile, std::error_code> open(const std::filesystem::path& path,
        const ReadGuard& guard = { }, Mode mode = Mode::Text);

    RegularFile(RegularFile&&) noexcept;
    RegularFile& operator=(RegularFile&&) noexcept;
    RegularFile(const RegularFile&) = delete;
    RegularFile& operator=(const RegularFile&) = delete;
    ~RegularFile();

    // The file's contents, from the start.
    std::istream& stream();

    // Why a read failed, such as a failing disk. The stream ends there as it
    // does at the end of the file, so check this after reading to the end;
    // no error means that all of the file was read.
    std::error_code readError() const;

private:
    struct Impl;
    explicit RegularFile(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

} // namespace maketex

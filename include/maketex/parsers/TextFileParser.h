#pragma once

#include "maketex/ReadGuard.h"
#include "maketex/RegularFile.h"

#include <expected>
#include <filesystem>
#include <string>
#include <system_error>

namespace maketex::detail {

// Opens path as a RegularFile through guard and calls fn(line) for every
// line in order. Returns an error_code if the file cannot be opened.
//
// Templated on Fn so the callback is monomorphized into the calling TU —
// avoids the per-line std::function indirection that would otherwise dominate
// parsing cost on large .log files.
template <typename Fn>
std::expected<void, std::error_code> forEachLine(
    const std::filesystem::path& path, const ReadGuard& guard, Fn&& fn)
{
    // The paths read here can come from files a document wrote. RegularFile
    // refuses, on the file it opened, a FIFO (which would block the read),
    // a device such as /dev/zero (which would never end it), a directory,
    // and with a confined guard anything that resolves outside it.
    auto file = RegularFile::open(path, guard);
    if (!file)
        return std::unexpected(file.error());
    std::string line;
    while (std::getline(file->stream(), line))
        fn(line);
    if (auto error = file->readError())
        return std::unexpected(error);
    return { };
}

} // namespace maketex::detail

#pragma once

#include "maketex/IFileHasher.h"
#include "maketex/ReadGuard.h"

#include <utility>

namespace maketex {

class Blake3Hasher : public IFileHasher {
public:
    // Files are opened as RegularFile with guard: anything that is not a
    // regular file, or that turns out to lie outside guard, is an error
    // rather than hashed.
    explicit Blake3Hasher(ReadGuard guard = { })
        : m_guard(std::move(guard))
    {
    }

    std::expected<Hash, std::error_code> hashFile(
        const std::filesystem::path& path,
        const std::optional<std::regex>& ignorePattern = { }) const override;

    Hash hashBytes(std::string_view bytes) const override;

private:
    ReadGuard m_guard;
};

} // namespace maketex

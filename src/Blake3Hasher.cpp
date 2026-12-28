#include "maketex/Blake3Hasher.h"

#include "maketex/RegularFile.h"

#include <blake3.h>

#include <array>
#include <string>

namespace maketex {

std::expected<Hash, std::error_code> Blake3Hasher::hashFile(
    const std::filesystem::path& path,
    const std::optional<std::regex>& ignorePattern) const
{
    blake3_hasher ctx;
    blake3_hasher_init(&ctx);

    if (ignorePattern) {
        // Text mode: feed lines that don't match the ignore pattern. Preserve
        // the input's final-newline state so a file with no ignored lines
        // hashes the same in text mode and binary mode. getline strips the
        // delimiter unconditionally; eof() set after the read means we ran
        // out of bytes before finding one — i.e. no trailing newline on
        // that line.
        //
        // Binary, so the bytes hashed are the file's own on every platform
        // (a Windows text stream would turn \r\n into \n). The pattern sees
        // the line without a CRLF's \r, which `.` and `$` would trip on.
        auto opened = RegularFile::open(path, m_guard, RegularFile::Mode::Binary);
        if (!opened)
            return std::unexpected(opened.error());
        auto& file = opened->stream();
        std::string line;
        while (std::getline(file, line)) {
            bool trailingNewline = !file.eof();
            std::string_view text(line);
            if (text.ends_with('\r'))
                text.remove_suffix(1);
            if (!std::regex_search(text.begin(), text.end(), *ignorePattern)) {
                blake3_hasher_update(&ctx, line.data(), line.size());
                if (trailingNewline)
                    blake3_hasher_update(&ctx, "\n", 1);
            }
        }
        if (auto error = opened->readError())
            return std::unexpected(error);
    } else {
        // Binary mode: feed raw bytes in chunks.
        auto opened = RegularFile::open(path, m_guard, RegularFile::Mode::Binary);
        if (!opened)
            return std::unexpected(opened.error());
        auto& file = opened->stream();
        std::array<char, 65536> buf;
        while (file.read(buf.data(), static_cast<std::streamsize>(buf.size()))
            || file.gcount() > 0)
            blake3_hasher_update(&ctx, buf.data(),
                static_cast<size_t>(file.gcount()));
        if (auto error = opened->readError())
            return std::unexpected(error);
    }

    Hash result { };
    blake3_hasher_finalize(&ctx, result.data(), result.size());
    return result;
}

Hash Blake3Hasher::hashBytes(std::string_view bytes) const
{
    blake3_hasher ctx;
    blake3_hasher_init(&ctx);
    blake3_hasher_update(&ctx, bytes.data(), bytes.size());
    Hash result { };
    blake3_hasher_finalize(&ctx, result.data(), result.size());
    return result;
}

} // namespace maketex

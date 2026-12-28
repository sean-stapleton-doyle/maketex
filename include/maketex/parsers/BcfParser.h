#pragma once

#include "maketex/ReadGuard.h"

#include <expected>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace maketex {

// The parts of a biblatex control file (.bcf) maketex schedules on.
struct BcfRecord {
    // Database names from <bcf:datasource type="file" …>NAME</bcf:datasource>,
    // as given to \addbibresource — the caller locates the files.
    std::vector<std::string> dataSources;
    // Patterns, from \addbibresource[glob]{bib/*.bib}: biber expands them.
    std::vector<std::string> globSources;
};

class BcfParser {
public:
    // Reads through guard (see RegularFile): confined, a bcf file that
    // resolves outside it is an error rather than read.
    explicit BcfParser(ReadGuard guard = { })
        : m_guard(std::move(guard))
    {
    }

    std::expected<BcfRecord, std::error_code> parse(
        const std::filesystem::path& path) const;

private:
    ReadGuard m_guard;
};

} // namespace maketex

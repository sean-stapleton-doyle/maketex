#pragma once

#include "maketex/ReadGuard.h"

#include <filesystem>
#include <optional>
#include <string>

namespace maketex::diagnostics {

// Filesystem queries made while attributing log output to source files.
class ISourceResolver {
public:
    virtual ~ISourceResolver() = default;
    virtual bool isFile(const std::filesystem::path& p) const = 0;
    virtual std::filesystem::path canonical(const std::filesystem::path& p) const = 0;
    virtual std::optional<std::string> readText(const std::filesystem::path& p) const = 0;
};

// The filesystem through guard. Confined, a file outside the guard is not
// a file, so a log forged to name one (a "(/etc/..." line) never makes the
// diagnostics name or read it. Files are read as RegularFile.
class FilesystemSourceResolver : public ISourceResolver {
public:
    explicit FilesystemSourceResolver(ReadGuard guard = { });

    bool isFile(const std::filesystem::path& p) const override;
    std::filesystem::path canonical(const std::filesystem::path& p) const override;
    std::optional<std::string> readText(const std::filesystem::path& p) const override;

private:
    ReadGuard m_guard;
};

// Unconfined.
const ISourceResolver& filesystemResolver();

} // namespace maketex::diagnostics

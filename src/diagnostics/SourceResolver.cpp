#include "maketex/diagnostics/SourceResolver.h"

#include "maketex/RegularFile.h"

#include <sstream>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::diagnostics {

FilesystemSourceResolver::FilesystemSourceResolver(ReadGuard guard)
    : m_guard(std::move(guard))
{
}

bool FilesystemSourceResolver::isFile(const fs::path& p) const
{
    std::error_code ec;
    return fs::is_regular_file(p, ec) && m_guard.allows(p);
}

fs::path FilesystemSourceResolver::canonical(const fs::path& p) const
{
    std::error_code ec;
    return fs::weakly_canonical(p, ec);
}

std::optional<std::string> FilesystemSourceResolver::readText(const fs::path& p) const
{
    auto file = RegularFile::open(p, m_guard);
    if (!file)
        return std::nullopt;
    std::ostringstream ss;
    ss << file->stream().rdbuf();
    if (file->readError())
        return std::nullopt;
    return ss.str();
}

const ISourceResolver& filesystemResolver()
{
    static const FilesystemSourceResolver kInstance;
    return kInstance;
}

} // namespace maketex::diagnostics

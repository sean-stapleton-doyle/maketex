#include "maketex/ReadGuard.h"

#include <algorithm>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex {

namespace {

    // As build::isWithin resolves: symlinks and "..", as far as the path
    // exists.
    fs::path resolved(const fs::path& path)
    {
        std::error_code ec;
        auto canonical = fs::weakly_canonical(fs::absolute(path, ec), ec);
        return ec ? fs::absolute(path, ec).lexically_normal() : canonical;
    }

} // namespace

ReadGuard::ReadGuard(const std::vector<fs::path>& roots)
    : m_confined(true)
{
    m_roots.reserve(roots.size());
    for (const auto& root : roots)
        m_roots.push_back(resolved(root));
}

bool ReadGuard::allows(const fs::path& path) const
{
    if (!m_confined)
        return true;
    auto target = resolved(path);
    return std::ranges::any_of(m_roots, [&](const fs::path& root) {
        auto relative = target.lexically_relative(root);
        return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
    });
}

} // namespace maketex

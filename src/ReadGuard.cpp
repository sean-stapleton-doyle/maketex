#include "maketex/ReadGuard.h"

#include "maketex/build/Containment.h"

#include <algorithm>

namespace fs = std::filesystem;

namespace maketex {

ReadGuard::ReadGuard(const std::vector<fs::path>& roots)
    : m_confined(true)
{
    m_roots.reserve(roots.size());
    for (const auto& root : roots)
        m_roots.push_back(build::resolvedPath(root));
}

bool ReadGuard::allows(const fs::path& path) const
{
    if (!m_confined)
        return true;
    auto target = build::resolvedPath(path);
    return std::ranges::any_of(m_roots, [&](const fs::path& root) { return build::resolvedIsWithin(target, root); });
}

} // namespace maketex

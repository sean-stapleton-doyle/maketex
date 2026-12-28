#include "maketex/build/Containment.h"

#include <format>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex::build {

namespace {

    std::string shown(const fs::path& path, const fs::path& root)
    {
        auto relative = path.lexically_relative(root);
        return (relative.empty() ? path : relative).generic_string();
    }

} // namespace

fs::path resolvedPath(const fs::path& path)
{
    std::error_code ec;
    auto canonical = fs::weakly_canonical(fs::absolute(path, ec), ec);
    return ec ? fs::absolute(path, ec).lexically_normal() : canonical;
}

bool resolvedIsWithin(const fs::path& path, const fs::path& root)
{
    auto relative = path.lexically_relative(root);
    return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
}

bool isWithin(const fs::path& path, const fs::path& root)
{
    return resolvedIsWithin(resolvedPath(path), resolvedPath(root));
}

std::optional<std::string> checkContainment(const fs::path& projectRoot,
    const fs::path& texFile,
    const fs::path& outputDir)
{
    if (!isWithin(texFile, projectRoot))
        return std::format("{} is outside the project", texFile.generic_string());
    if (!isWithin(outputDir, projectRoot))
        return std::format("the output directory {} is outside the project", outputDir.generic_string());

    // Not followed into symlinked directories: each symlink is checked
    // itself, and one that stays inside leads to files checked here anyway.
    std::error_code ec;
    for (fs::recursive_directory_iterator it(projectRoot, fs::directory_options::skip_permission_denied, ec), end;
        !ec && it != end; it.increment(ec)) {
        if (!it->is_symlink(ec))
            continue;
        // Resolved from its target, not the link: a dangling link counts
        // too, since whatever it names could appear later.
        auto target = fs::read_symlink(it->path(), ec);
        if (ec)
            return std::format("cannot read the link {}: {}", shown(it->path(), projectRoot), ec.message());
        if (target.is_relative())
            target = it->path().parent_path() / target;
        if (!isWithin(target, projectRoot))
            return std::format("{} links outside the project", shown(it->path(), projectRoot));
    }
    if (ec)
        return std::format("cannot list the project: {}", ec.message());
    return std::nullopt;
}

} // namespace maketex::build

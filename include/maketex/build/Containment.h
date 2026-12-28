#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace maketex::build {

// path as the containment checks compare it: absolute, with symlinks and
// ".." resolved as far as the path exists.
std::filesystem::path resolvedPath(const std::filesystem::path& path);

// True when path is root or lies under it. Both must be resolved. Every
// containment check ends here: it is what keeps a build inside its project.
bool resolvedIsWithin(const std::filesystem::path& path, const std::filesystem::path& root);

// True when path, with symlinks and ".." resolved, is root or lies under
// it. Paths that do not exist yet are resolved as far as they do.
bool isWithin(const std::filesystem::path& path, const std::filesystem::path& root);

// Checks a build stays inside projectRoot before anything runs: the
// document and the output directory must lie under it, and no symlink
// under it may lead outside (an uploaded "evil.tex -> /etc/passwd"). Returns
// what is wrong, naming the offending path relative to the root, or
// nullopt when the build is contained.
std::optional<std::string> checkContainment(const std::filesystem::path& projectRoot,
    const std::filesystem::path& texFile,
    const std::filesystem::path& outputDir);

} // namespace maketex::build

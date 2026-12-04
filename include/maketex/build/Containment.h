#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace maketex::build {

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

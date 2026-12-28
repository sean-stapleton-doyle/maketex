#pragma once

#include "PackageTree.h"

#include "maketex/Build.h"
#include "maketex/ToolFactory.h"
#include "maketex/engines/EngineFactory.h"
#include "maketex/tools/ToolRecipe.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace maketex::cli {

// Values read from maketex.toml. Fields are optional so the merge layer can
// tell "set in config" from "library default". Relative paths are resolved
// against the config file's directory.
struct Config {
    std::optional<std::filesystem::path> main;
    std::optional<std::string> jobName;
    std::optional<EngineKind> engine;
    std::optional<std::string> engineProgram;
    std::vector<std::string> engineOptions;
    std::optional<std::vector<ToolKind>> tools;
    std::vector<ToolRecipe> customTools;
    std::optional<std::filesystem::path> outputDir;
    std::optional<bool> shellEscape;
    std::optional<bool> synctex;
    std::optional<bool> haltOnError;
    std::optional<bool> preambleCache;
    std::optional<int> maxPasses;
    std::optional<int> timeoutSeconds;
    std::optional<bool> installMissing;
    std::optional<InstallTarget> installTo;

    SearchPaths searchPaths;
    std::vector<std::pair<std::string, std::string>> extraEnv;
    std::vector<std::pair<std::string, std::string>> contentFilters;

    std::optional<bool> warningsAsErrors;
    std::vector<std::string> failOn;
    std::vector<std::string> ignoreWarnings;

    std::optional<int> watchIntervalMs;
    std::vector<std::filesystem::path> watchExtraPaths;
    std::vector<std::string> cleanExtraExtensions;

    std::vector<std::string> warnings; // unknown keys and categories — reported, not fatal
    std::filesystem::path sourceFile;
};

// The built-in tools as error messages list them.
inline constexpr std::string_view kToolNames
    = "biber, bib2gls, bibtex, makeindex, nomencl, makeglossaries, or pythontex";

// Nearest maketex.toml in startDir or a parent, or nullopt. The search
// stops at the repository root (.git/.hg/.svn) and before $HOME.
std::optional<std::filesystem::path> findConfigFile(
    const std::filesystem::path& startDir);

// Parses TOML text as if it lived at sourceFile (seam for tests).
// The error is a user-facing message including file and line.
std::expected<Config, std::string> parseConfig(std::string_view toml,
    const std::filesystem::path& sourceFile);

std::expected<Config, std::string> loadConfig(const std::filesystem::path& path);

} // namespace maketex::cli

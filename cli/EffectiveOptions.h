#pragma once

#include "CliArgs.h"
#include "Config.h"
#include "PackageTree.h"

#include "maketex/Build.h"

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace maketex::cli {

// How a finished build is reported on stdout.
enum class OutputFormat {
    Human, // styled InlineReport, or plain text when piped/--plain/NO_COLOR
    Json, // one JSON document; nothing else on stdout
    Github, // GitHub Actions ::error/::warning annotations
};

// CLI-layer settings that don't map onto BuildOptions.
struct CliExtras {
    bool verbose = false;
    bool plain = false;
    OutputFormat format = OutputFormat::Human;
    int watchIntervalMs = 300;
    std::vector<std::filesystem::path> watchExtraPaths;
    std::vector<std::string> cleanExtraExtensions;
    bool cleanAll = false;
    bool dryRun = false;
    bool noTui = false;
    // Run tlmgr for missing packages and rebuild. On by default.
    bool installMissing = true;
    // Set by --install-missing or the config key, as opposed to the
    // default — decides whether installs outside a writable TeX tree are
    // confirmed first, and whether doctor installs at all.
    bool installMissingRequested = false;
    InstallDestination installDestination;
};

// An option that is not at its default, and what set it.
struct Setting {
    std::string name; // as in maketex.toml
    std::string value;
    std::string source; // "--engine" or "maketex.toml"
};

struct EffectiveOptions {
    Command command = Command::Build;
    BuildOptions build;
    CliExtras extras;
    // For doctor and --verbose: the config file in use, if any, and where
    // the settings came from.
    std::optional<std::filesystem::path> configFile;
    std::vector<Setting> settings;
    // Reported, not fatal: magic comments that have no effect.
    std::vector<std::string> warnings;
};

// The directory to search upwards from for maketex.toml: that of the
// document to build. For a chapter with "% !TEX root" it is the root's, so
// both builds use the same settings.
std::filesystem::path configSearchDir(const CliArgs& args);

// Lists the config file and settings, for --verbose.
void printSettings(const EffectiveOptions& options, std::ostream& out);

// Folds flags over config over library defaults and validates the result:
// the tex file must resolve and exist, engine/tool names must parse, and the
// output directory is created for build/watch. Errors are user-facing.
std::expected<EffectiveOptions, std::string> assembleOptions(
    const CliArgs& args, const std::optional<Config>& config);

} // namespace maketex::cli

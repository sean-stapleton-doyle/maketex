#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace maketex::cli {

// Process exit codes, shared by every command.
inline constexpr int kExitSuccess = 0;
inline constexpr int kExitBuildFailed = 1; // the document did not build
inline constexpr int kExitUsage = 2; // bad flags, config, or input file
inline constexpr int kExitEnvironment = 3; // engine/tool missing, I/O trouble

enum class Command {
    Build,
    Watch,
    Clean,
    Doctor,
    Update,
    Version,
};

// Raw command-line values. Every field the config file can also supply is an
// optional so the merge layer can tell "flag given" from "not mentioned".
// Enum-like strings (engine, tools) are validated later, in assembleOptions.
struct CliArgs {
    Command command = Command::Build;

    std::optional<std::filesystem::path> texFile;
    std::optional<std::string> jobName;
    std::optional<std::string> engine;
    std::optional<std::string> engineProgram;
    std::vector<std::string> engineOptions;
    std::optional<std::string> tools; // comma-separated
    std::optional<std::filesystem::path> outputDir;
    std::optional<bool> haltOnError;
    std::optional<bool> shellEscape;
    std::optional<bool> synctex;
    std::optional<bool> preambleCache;
    std::optional<int> maxPasses;
    std::optional<int> timeoutSeconds;
    std::optional<bool> installMissing;
    std::optional<std::string> installTo; // project, user, or system
    std::optional<bool> warningsAsErrors;

    bool verbose = false;
    bool plain = false;
    std::optional<std::string> format; // build only: human, json, or github
    std::optional<std::filesystem::path> configPath;
    bool noConfig = false;

    // watch
    std::optional<int> intervalMs;
    bool noTui = false;

    // clean
    bool cleanAll = false;
    bool dryRun = false;

    // update
    bool updateCheck = false;
    bool updateForce = false;
};

// latexmk-style default command: when the first argument names no subcommand
// and isn't a bare --help/--version, "build" is inserted so `maketex foo.tex`
// works. args excludes the program name.
std::vector<std::string> normalizeArgv(std::vector<std::string> args);

// Parsed arguments, or the exit code for main: after --help or --version,
// which are printed here, or with the message of a usage error.
struct ParseResult {
    std::optional<CliArgs> args;
    int exitCode = 0;
    std::string error;
};

ParseResult parseCliArgs(const std::vector<std::string>& args);

// The message for a word that names no file, when it looks like a mistyped
// command ("biuld"); nullopt otherwise.
std::optional<std::string> mistypedCommand(const std::string& word);

} // namespace maketex::cli

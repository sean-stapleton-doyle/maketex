#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <ostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace maketex::cli {

// Why a tlmgr run did not do what it was asked.
struct TlmgrFailure {
    enum class Kind {
        Failed, // for a reason only its output tells
        CannotRun, // not installed, or not on PATH
        Stopped, // interrupted by the user
        TimedOut,
        Unreachable, // could not load the package repository
        OtherRelease, // the repository is for another year's TeX Live
    };
    Kind kind = Kind::Failed;
    // What went wrong, as one phrase safe to print; empty when only the
    // terminal saw what tlmgr said (under sudo).
    std::string detail;
    // All it printed, safe to print on a terminal.
    std::string output;
    // For OtherRelease: the years of the TeX Live and of the repository; 0
    // when unknown.
    int localYear = 0;
    int repositoryYear = 0;
    // It was killed while running, so what it was changing may be incomplete.
    bool interrupted = false;
};

// How long a lookup or install that failed is left alone before a session
// that keeps running (watch) tries it again.
inline constexpr std::chrono::minutes kTlmgrRetryAfter { 2 };

// Reads why tlmgr failed from what it printed.
TlmgrFailure tlmgrFailure(std::string_view output);

// How long tlmgr may take: it downloads the packages it installs, and the
// repository's package database even to answer a question.
inline constexpr std::chrono::minutes kInstallTimeout { 10 };
inline constexpr std::chrono::minutes kListingTimeout { 1 };
inline constexpr std::chrono::seconds kSearchTimeout { 30 };

// Runs tlmgr on one tree of packages, until stop is requested.
class Tlmgr {
public:
    // For the TeX installation.
    explicit Tlmgr(std::stop_token stop = { });
    // For tree, in user mode and under env.
    Tlmgr(const std::filesystem::path& tree, std::vector<std::pair<std::string, std::string>> env,
        std::stop_token stop);

    // The command line, without "tlmgr" itself, that does args: for this
    // tree, from a repository that answers (see repositoryArguments).
    std::vector<std::string> arguments(const std::vector<std::string>& args) const;

    // Runs that command: what it printed to stdout, or why it failed.
    std::expected<std::string, TlmgrFailure> run(const std::vector<std::string>& args,
        std::chrono::milliseconds timeout) const;

    // Makes the tree's directories and its package database.
    std::expected<std::string, TlmgrFailure> initializeTree() const;

private:
    std::expected<std::string, TlmgrFailure> launch(std::vector<std::string> args,
        std::chrono::milliseconds timeout) const;

    std::vector<std::string> m_mode; // the arguments that name the tree
    std::vector<std::pair<std::string, std::string>> m_env;
    std::stop_token m_stop;
};

// Sends what a failed run printed to log.
void logFailure(const TlmgrFailure& failure, std::ostream& log);

// The last few lines of what tlmgr printed, for a diagnostic's context.
std::string lastLines(std::string_view output);

} // namespace maketex::cli

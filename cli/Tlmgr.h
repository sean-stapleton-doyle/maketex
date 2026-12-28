#pragma once

#include "maketex/Process.h"

#include <chrono>
#include <expected>
#include <ostream>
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

// Runs tlmgr with args: what it printed to stdout, or why it failed.
std::expected<std::string, TlmgrFailure> runTlmgr(std::vector<std::string> args,
    const WaitLimits& limits,
    const std::vector<std::pair<std::string, std::string>>& env = { });

// Sends what a failed run printed to log.
void logFailure(const TlmgrFailure& failure, std::ostream& log);

// The last few lines of what tlmgr printed, for a diagnostic's context.
std::string lastLines(std::string_view output);

} // namespace maketex::cli

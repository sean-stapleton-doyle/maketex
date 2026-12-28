#pragma once

#include "maketex/Diagnostic.h"

#include <string>
#include <string_view>
#include <vector>

namespace maketex {

// How many engine passes a build may take before it is given up.
inline constexpr int kDefaultMaxPasses = 8;

// Why a build failed, for callers to act on. DriverResult::lastError says
// it in words, which may change from one version to the next.
enum class FailureKind {
    None, // it succeeded
    Cancelled, // through BuildOptions::stopToken
    TimedOut, // a program ran longer than BuildOptions::processTimeout
    MissingProgram, // the engine or a tool is not installed
    EngineFailed, // the engine reported errors or crashed
    ToolFailed, // the same for an auxiliary tool or xdvipdfmx
    UnreadableFile, // maketex could not read a file the build depends on
    NotConverged, // still changing after BuildOptions::maxPasses
    DiagnosticPolicy, // a warning that BuildOptions::diagnosticPolicy fails on
    OutsideProject, // refused: something leads outside BuildOptions::projectRoot
    InvalidOptions, // the options allow no build
    // For callers to report an exception runBuild threw: maketex could not
    // use its state database or the output directory.
    Environment,
};

// A name that stays the same, such as "missing-program"; empty for None.
std::string_view failureKindName(FailureKind kind);

// Result of a complete BuildDriver run.
struct DriverResult {
    bool success = false;
    int passes = 0; // how many latex passes were run
    // Nothing needed doing: no engine pass and no tool run.
    bool upToDate = false;
    // Why each extra engine pass ran, in order: "pass 2: main.aux changed",
    // "pass 3: biber rewrote main.bbl", …
    std::vector<std::string> rerunReasons;
    FailureKind failureKind = FailureKind::None;
    std::string lastError; // set on failure
    std::vector<Diagnostic> diagnostics; // extracted from engine/tool output
};

} // namespace maketex

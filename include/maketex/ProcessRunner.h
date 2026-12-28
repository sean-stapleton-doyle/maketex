#pragma once

#include "maketex/Process.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace maketex {

// Everything needed to spawn one subprocess and wait for it.
struct ProcessLaunchSpec {
    std::vector<std::string> argv;
    std::filesystem::path workingDir;
    std::vector<std::pair<std::string, std::string>> extraEnv;
    WaitLimits limits;
    // False: the program gets extraEnv alone, none of maketex's own
    // environment. See Process.
    bool inheritEnvironment = true;
};

// Subprocess execution seam shared by engines, auxiliary tools, and build
// helpers. Must be safe to call concurrently (BuildDriver runs a tool wave on
// parallel threads). Throws std::system_error on spawn failure exactly like
// Process does; ENOENT for a missing program is translated to notFound by
// launchProcess.
using ProcessRunner = std::function<ProcessResult(const ProcessLaunchSpec&)>;

// How long a kpsewhich lookup may take. It answers in milliseconds, or
// seconds from a slow network drive; one that hangs must not hang the build.
inline constexpr std::chrono::seconds kKpsewhichTimeout { 30 };

// Default runner: spawns directly via maketex::Process.
ProcessResult runSystemProcess(const ProcessLaunchSpec& spec);

} // namespace maketex

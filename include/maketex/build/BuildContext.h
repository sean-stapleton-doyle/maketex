#pragma once

#include "maketex/Build.h"
#include "maketex/EngineInvocation.h"

#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace maketex::build {

// What the steps of one build share: its options and what follows from
// them, worked out once.
struct BuildContext {
    BuildOptions options; // engineArguments without a -jobname: see jobName
    EngineKind engine = EngineKind::PdfLaTeX;
    std::filesystem::path outDir;
    // From options.jobName or a -jobname; unset, TeX uses the file's stem.
    std::optional<std::string> jobName;
    // extraEnv plus the kpathsea variables searchPaths stands for.
    std::vector<std::pair<std::string, std::string>> env;
    std::vector<std::filesystem::path> systemRoots; // see texSystemRootsFor
    ReadGuard readGuard; // see readGuardFor

    std::filesystem::path sourceDir() const { return options.texFile.parent_path(); }
    std::string resolvedJobName() const { return invocation().resolvedJobName(); }
    // The engine's run, without a preamble or a format.
    EngineInvocation invocation() const;
};

BuildContext makeBuildContext(const BuildOptions& options, EngineKind engine);

// The runner for programs a build of options starts: options.processRunner,
// or runSystemProcess, under options.inheritEnvironment and
// options.maxProcessOutputBytes. Sets truncated, when given, once a
// program's output was cut.
ProcessRunner runnerFor(const BuildOptions& options, std::atomic<bool>* truncated = nullptr);

} // namespace maketex::build

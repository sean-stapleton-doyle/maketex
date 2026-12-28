#pragma once

#include "maketex/BuildEvent.h"
#include "maketex/Diagnostic.h"
#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/ProcessRunner.h"
#include "maketex/RunResult.h"
#include "maketex/StateDatabase.h"
#include "maketex/ToolContext.h"
#include "maketex/ToolInvocation.h"
#include "maketex/driver/FileDigests.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace maketex::driver {

// Outcome of running the stale auxiliary tools once.
struct ToolPassOutcome {
    bool ranAny = false;
    // A tool rewrote a file the engine reads back (or has unknown outputs), so
    // the engine must run again.
    bool outputsChanged = false;
    // What changed, for rerun reasons: "biber rewrote main.bbl".
    std::vector<std::string> changes;
    std::optional<RunResult<ToolInvocation>> failure;
    std::string failedToolName;
    std::optional<FileError> snapshotError;
    // Warnings (e.g. bibtex's "I didn't find a database entry") from the
    // latest successful run of every tool that applies, now or earlier.
    std::vector<Diagnostic> diagnostics;
};

// Rule name for an auxiliary tool scoped by job name so two documents built in
// the same directory never clobber each other's snapshots.
std::string toolRuleName(std::string_view toolName, std::string_view jobName);

// Builds the ToolInvocation for one tool given the active EngineInvocation.
ToolInvocation makeToolInvocation(const EngineInvocation& inv, const ITool& tool);

// Plans, waves, executes, and records all applicable stale auxiliary tools for
// one build step.
class ToolPass {
public:
    struct Deps {
        StateDatabase& db;
        FileDigests& digests;
        const ProcessRunner& runner;
        const WaitLimits& limits;
        const BuildObserver& observer;
        std::function<std::int64_t()> clock;
    };

    ToolPass(Deps deps, const EngineInvocation& inv);

    // Runs every tool that applies and is stale, recording each run (inputs
    // consumed, outputs produced) as each wave completes. Stops after the first
    // wave that fails.
    ToolPassOutcome run(std::span<ITool* const> tools, const ToolContext& ctx);

private:
    struct PendingTool {
        ITool* tool = nullptr;
        std::vector<ToolInput> rawInputs;
        Digests inputs;
        std::unordered_set<std::string> inputKeys;
        std::vector<std::filesystem::path> outputs;
        std::vector<std::optional<Hash>> before;
        std::unordered_set<std::string> outputKeys;
        std::filesystem::path transcript; // see ITool::transcript
        std::vector<std::string> args;
        ToolInvocation inv;
    };

    // Runs the stale tools, stopping at the first wave that fails.
    ToolPassOutcome runStale(std::span<ITool* const> tools, const ToolContext& ctx);

    std::expected<bool, FileError> isStale(const ITool& tool, const Digests& inputs);
    std::expected<std::vector<PendingTool>, FileError> planStale(
        std::span<ITool* const> tools, const ToolContext& ctx);
    std::expected<void, FileError> refreshWaveInputs(
        std::span<PendingTool> pending, std::span<const std::size_t> wave);
    std::vector<RunResult<ToolInvocation>> executeWave(
        std::span<const PendingTool> pending,
        std::span<const std::size_t> wave,
        const std::vector<std::pair<std::string, std::string>>& toolEnv);
    std::expected<void, FileError> recordWaveOutcomes(
        std::span<PendingTool> pending,
        std::span<const std::size_t> wave,
        std::vector<RunResult<ToolInvocation>>& results,
        const ReadGuard& guard,
        ToolPassOutcome& outcome);
    std::expected<void, FileError> recordSuccess(
        PendingTool& item,
        const RunResult<ToolInvocation>& toolResult,
        const ReadGuard& guard,
        ToolPassOutcome& outcome);
    void recordFailure(
        const PendingTool& item,
        RunResult<ToolInvocation> toolResult,
        ToolPassOutcome& outcome);
    void notify(const BuildEvent& event) const;
    std::int64_t nowEpoch() const;

    Deps m_deps;
    const EngineInvocation& m_inv;
};

} // namespace maketex::driver

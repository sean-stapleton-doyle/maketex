#pragma once

#include "EffectiveOptions.h"
#include "FileWatcher.h"
#include "PackageInstaller.h"

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace maketex::cli {

// Mutable UI/session state for `maketex watch` TUI mode.
struct WatchState {
    enum class Phase {
        Building,
        Watching,
    };

    Phase phase = Phase::Building;
    int currentPass = 0;
    std::string currentTool;
    std::string rerunReason; // why the current pass runs (passes 2+)
    bool waitingForLock = false; // another maketex is building the document
    bool skippedUpToDate = false;
    BuildResult lastResult;
    std::chrono::milliseconds lastDuration { };
    std::size_t watchedCount = 0;
    int buildCount = 0;
    std::vector<std::filesystem::path> lastChanged;
    bool verbose = false;
    // Shown until the first build reports the engine it used; computed
    // once, as detection reads the document.
    std::string initialEngine;
};

// Which part of the diagnostics the screen shows. Used by the thread that
// draws and handles keys only, so it needs no lock.
struct WatchScroll {
    int offset = 0; // lines scrolled past
    int page = 0; // lines on screen, and
    int limit = 0; // the largest useful offset, both as last drawn
    int buildCount = 0; // the build whose diagnostics were last drawn
};

// Scrolls for an arrow, Page Up/Down, Home, End or mouse wheel event;
// returns false for any other.
bool scrollOnEvent(WatchScroll& scroll, ftxui::Event event);

// Pure state-machine reducers for WatchState.
void applyBuildEvent(WatchState& state, const BuildEvent& event);
void applyBuildResult(WatchState& state, BuildResult result,
    std::chrono::milliseconds duration, std::size_t watchedCount);
void applyRebuild(WatchState& state, std::vector<std::filesystem::path> changed);

// Pure watch-set and output-exclusion helpers.
std::vector<std::filesystem::path> computeWatchSet(const BuildOptions& build,
    const std::optional<BuildFileSets>& files, const BuildResult& result,
    const std::vector<std::filesystem::path>& extraPaths);

// Adds to baseline, as not existing yet, each file of current it does not
// know that was written at or after start: found by the build that began
// then, and saved too late for that build to be sure of having read it.
void markEditedSince(std::filesystem::file_time_type start,
    const std::vector<IFileWatcher::Entry>& current,
    std::vector<IFileWatcher::Entry>& baseline);

IFileWatcher::Exclusion makeWatchExclusion(const BuildOptions& build,
    const std::vector<std::filesystem::path>& publishedArtifacts);

// FTXUI view builders for the watch TUI. Drawing the element updates scroll,
// which must outlive it; without one the diagnostics stay at the top.
ftxui::Element watchStatusLine(const WatchState& state);
ftxui::Element renderWatch(const WatchState& state, const BuildOptions& build,
    WatchScroll* scroll = nullptr);

struct WatchLoopCallbacks {
    BuildObserver observer; // forwarded into BuildOptions; may be empty
    // result, wall-clock duration, number of watched paths
    std::function<void(BuildResult, std::chrono::milliseconds, std::size_t)> onResult;
    // changed paths that triggered the next build (empty = forced rebuild)
    std::function<void(std::vector<std::filesystem::path>)> onRebuild;
};

// External seams for watch orchestration so build execution, exception
// recovery, sticky engine retry, watch-set updates, and plain-mode reporting
// are unit-testable without invoking TeX or sleeping.
class IWatchEnv {
public:
    virtual ~IWatchEnv() = default;

    virtual BuildResult runBuild(const BuildOptions& options) = 0;
    virtual BuildResult buildInstallingMissing(const BuildOptions& options,
        const InstallPolicy& policy, std::ostream& log) = 0;
    virtual std::optional<BuildFileSets> scanBuildFiles(
        const BuildOptions& options) = 0;
    virtual void addInstallHints(std::vector<Diagnostic>& diagnostics,
        const InstallDestination& destination) = 0;
    virtual std::vector<std::filesystem::path> publishedArtifactPaths(
        const BuildOptions& options) = 0;
    virtual bool isStyled(bool plainFlag) const = 0;
    virtual std::chrono::steady_clock::time_point now() const = 0;
    virtual std::ostream& out() = 0;
    virtual std::ostream& err() = 0;
};

// Build → refresh watch set from the .fls → wait → repeat until stopToken fires.
void runWatchLoop(const EffectiveOptions& options, IFileWatcher& watcher,
    const std::stop_token& stopToken, const WatchLoopCallbacks& callbacks,
    IWatchEnv& env);
void runWatchLoop(const EffectiveOptions& options, IFileWatcher& watcher,
    const std::stop_token& stopToken, const WatchLoopCallbacks& callbacks);

// Says on err which installs were cut short, and how to repair them: quitting
// the full-screen UI takes its last report off the screen.
void printInterruptedInstalls(const BuildResult& result, std::ostream& err);

// Plain (non-TUI) watch mode, used with --no-tui or when stdout is not a tty.
int runWatchPlain(const EffectiveOptions& options, IFileWatcher& watcher,
    IWatchEnv& env);
int runWatchPlain(const EffectiveOptions& options, IFileWatcher& watcher);

} // namespace maketex::cli

#include "commands/WatchSession.h"

#include "PackageHints.h"
#include "PackageInstaller.h"
#include "PathUtil.h"
#include "TerminalText.h"
#include "render/Condense.h"
#include "render/InlineReport.h"
#include "render/ProgressLine.h"

#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <exception>
#include <iostream>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;
using namespace ftxui;

namespace maketex::cli {

namespace {

    class SystemWatchEnv final : public IWatchEnv {
    public:
        explicit SystemWatchEnv(std::stop_token stop)
            : m_stop(std::move(stop))
        {
        }

        BuildResult runBuild(const BuildOptions& options) override
        {
            return maketex::runBuild(options);
        }

        BuildResult buildInstallingMissing(const BuildOptions& options,
            const InstallPolicy& policy, std::ostream& log) override
        {
            return maketex::cli::buildInstallingMissing(options, policy, log);
        }

        std::optional<BuildFileSets> scanBuildFiles(const BuildOptions& options) override
        {
            return maketex::scanBuildFiles(options);
        }

        void addInstallHints(std::vector<Diagnostic>& diagnostics,
            const InstallDestination& destination) override
        {
            maketex::cli::addInstallHints(diagnostics, destination, m_stop);
        }

        std::vector<fs::path> publishedArtifactPaths(const BuildOptions& options) override
        {
            return maketex::publishedArtifactPaths(options);
        }

        bool isStyled(bool plainFlag) const override
        {
            return useStyledOutput(plainFlag);
        }

        std::chrono::steady_clock::time_point now() const override
        {
            return std::chrono::steady_clock::now();
        }

        std::ostream& out() override { return std::cout; }
        std::ostream& err() override { return std::cerr; }

    private:
        std::stop_token m_stop; // ends a package lookup
    };

    // Shows the part of its child that scroll says, and keeps the offset
    // within what there is. (ftxui's own frame follows a focused element
    // instead of a line offset, and tells nobody how far it can go.)
    class ScrollPane final : public Node {
    public:
        ScrollPane(Element child, WatchScroll& scroll)
            : Node(Elements { std::move(child) })
            , m_scroll(scroll)
        {
        }

        void ComputeRequirement() override
        {
            Node::ComputeRequirement();
            requirement_ = children_[0]->requirement();
        }

        void SetBox(Box box) override
        {
            Node::SetBox(box);
            const int height = std::max(0, box.y_max - box.y_min + 1);
            const int content = std::max(height, children_[0]->requirement().min_y);
            m_scroll.page = height;
            m_scroll.limit = content - height;
            m_scroll.offset = std::clamp(m_scroll.offset, 0, m_scroll.limit);
            box.y_min -= m_scroll.offset;
            box.y_max = box.y_min + content - 1;
            children_[0]->SetBox(box);
        }

        void Render(Screen& screen) override
        {
            const Box outer = screen.stencil;
            screen.stencil = Box::Intersection(box_, outer);
            children_[0]->Render(screen);
            screen.stencil = outer;
        }

    private:
        WatchScroll& m_scroll;
    };

    // "a.tex, b.tex"
    std::string fileNames(const std::vector<fs::path>& paths)
    {
        std::string names;
        for (const auto& p : paths) {
            if (!names.empty())
                names += ", ";
            names += p.filename().string();
        }
        return names;
    }

} // namespace

bool scrollOnEvent(WatchScroll& scroll, Event event)
{
    constexpr int kWheelLines = 3;
    // One line of the last page stays visible, to keep the reader's place.
    const int page = std::max(1, scroll.page - 1);
    int target = scroll.offset;
    if (event == Event::ArrowDown)
        target += 1;
    else if (event == Event::ArrowUp)
        target -= 1;
    else if (event == Event::PageDown)
        target += page;
    else if (event == Event::PageUp)
        target -= page;
    else if (event == Event::Home)
        target = 0;
    else if (event == Event::End)
        target = scroll.limit;
    else if (event.is_mouse() && event.mouse().button == Mouse::WheelDown)
        target += kWheelLines;
    else if (event.is_mouse() && event.mouse().button == Mouse::WheelUp)
        target -= kWheelLines;
    else
        return false;
    scroll.offset = std::clamp(target, 0, scroll.limit);
    return true;
}

void applyBuildEvent(WatchState& state, const BuildEvent& event)
{
    state.waitingForLock = event.kind == BuildEvent::Kind::WaitingForLock;
    switch (event.kind) {
    case BuildEvent::Kind::PassStarted:
        state.currentPass = event.pass;
        state.currentTool.clear();
        break;
    case BuildEvent::Kind::PassFinished:
        break;
    case BuildEvent::Kind::ToolStarted:
        state.currentTool = event.toolName;
        break;
    case BuildEvent::Kind::ToolFinished:
        state.currentTool.clear();
        break;
    case BuildEvent::Kind::SkippedUpToDate:
        state.skippedUpToDate = true;
        break;
    case BuildEvent::Kind::RerunScheduled:
        state.rerunReason = event.detail;
        break;
    case BuildEvent::Kind::WaitingForLock:
        break;
    }
}

void applyBuildResult(WatchState& state, BuildResult result,
    std::chrono::milliseconds duration, std::size_t watchedCount)
{
    state.phase = WatchState::Phase::Watching;
    state.waitingForLock = false;
    state.lastResult = std::move(result);
    state.lastDuration = duration;
    state.watchedCount = watchedCount;
    ++state.buildCount;
}

void applyRebuild(WatchState& state, std::vector<fs::path> changed)
{
    state.phase = WatchState::Phase::Building;
    state.currentPass = 0;
    state.currentTool.clear();
    state.rerunReason.clear();
    state.skippedUpToDate = false;
    state.lastChanged = std::move(changed);
}

std::vector<fs::path> computeWatchSet(const BuildOptions& build,
    const std::optional<BuildFileSets>& files, const BuildResult& result,
    const std::vector<fs::path>& extraPaths)
{
    std::vector<fs::path> watchSet { build.texFile };
    if (files) {
        watchSet.insert(watchSet.end(), files->sources.begin(),
            files->sources.end());
    }
    watchSet.insert(watchSet.end(), extraPaths.begin(), extraPaths.end());

    // A missing file is not in the .fls; watch for it to appear beside the
    // document, so creating it triggers the rebuild.
    for (const auto& d : result.diagnostics) {
        if (d.category != "missing-file" || d.missingFile.empty())
            continue;
        fs::path missing { d.missingFile };
        if (!missing.has_extension())
            missing += ".tex";
        watchSet.push_back(build.texFile.parent_path() / missing);
    }
    return watchSet;
}

void markEditedSince(fs::file_time_type start,
    const std::vector<IFileWatcher::Entry>& current,
    std::vector<IFileWatcher::Entry>& baseline)
{
    const auto startNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        start.time_since_epoch())
                             .count();
    std::set<fs::path> known;
    for (const auto& entry : baseline)
        known.insert(entry.path);
    for (const auto& entry : current)
        if (entry.exists && entry.mtimeNs >= startNs && !known.contains(entry.path))
            baseline.push_back({ .path = entry.path });
}

IFileWatcher::Exclusion makeWatchExclusion(const BuildOptions& build,
    const std::vector<fs::path>& publishedArtifacts)
{
    const auto outDir = fs::weakly_canonical(build.resolvedOutputDir());
    std::vector<fs::path> published;
    published.reserve(publishedArtifacts.size());
    for (const auto& p : publishedArtifacts)
        published.push_back(fs::weakly_canonical(p));

    return [outDir, published = std::move(published)](const fs::path& p) {
        return isInside(p, outDir)
            || std::ranges::contains(published, fs::weakly_canonical(p));
    };
}

Element watchStatusLine(const WatchState& state)
{
    if (state.waitingForLock)
        return hbox(text("● ") | color(Color::Yellow),
            text("waiting for another build of this document to finish") | color(Color::Yellow));
    if (state.phase == WatchState::Phase::Building) {
        std::string detail = "building";
        if (state.currentPass > 0)
            detail += " · pass " + std::to_string(state.currentPass);
        if (state.currentPass > 1 && !state.rerunReason.empty())
            detail += " · " + state.rerunReason;
        if (!state.currentTool.empty())
            detail += " · " + state.currentTool;
        return hbox(text("● ") | color(Color::Yellow),
            text(detail) | color(Color::Yellow));
    }

    std::string watching = " · watching "
        + std::to_string(state.watchedCount) + " paths";
    if (auto warnings = warningCount(state.lastResult.diagnostics); !warnings.empty())
        watching += " · " + warnings;
    if (state.skippedUpToDate)
        return hbox(text("✓ ") | color(Color::Green),
            text("up to date" + watching));
    if (state.lastResult.success)
        return hbox(text("✓ ") | color(Color::Green),
            text("built in " + std::to_string(state.lastDuration.count())
                + " ms" + watching));
    return hbox(text("✗ ") | color(Color::Red),
        text(state.lastResult.lastError) | color(Color::Red),
        text(watching) | dim);
}

Element renderWatch(const WatchState& state, const BuildOptions& build, WatchScroll* scroll)
{
    // A new list starts at its top; an up-to-date build repeats the old one.
    if (scroll && std::exchange(scroll->buildCount, state.buildCount) != state.buildCount
        && !state.skippedUpToDate)
        scroll->offset = 0;

    Elements rows = diagnosticRows(state.lastResult.diagnostics, state.verbose);
    if (rows.empty())
        rows.push_back(text("no diagnostics") | dim);
    Element pane = vbox(std::move(rows));
    if (scroll)
        pane = std::make_shared<ScrollPane>(vscroll_indicator(std::move(pane)), *scroll);
    else
        pane = yframe(std::move(pane));

    return vbox({
               hbox(text("maketex watch ") | bold,
                   text(build.texFile.filename().string()),
                   text("  ·  ") | dim,
                   text(state.buildCount == 0
                           ? state.initialEngine
                           : engineLabel(state.lastResult.engine,
                                 state.lastResult.engineReason))
                       | dim,
                   filler(),
                   text("build #" + std::to_string(state.buildCount)) | dim),
               separator(),
               watchStatusLine(state),
               text(state.lastChanged.empty() ? "" : "changed: " + fileNames(state.lastChanged)) | dim,
               separator(),
               std::move(pane) | flex,
               separator(),
               text("q quit · r rebuild · v details · ↑↓ scroll") | dim,
           })
        | border;
}

void runWatchLoop(const EffectiveOptions& options, IFileWatcher& watcher,
    const std::stop_token& stopToken, const WatchLoopCallbacks& callbacks,
    IWatchEnv& env)
{
    BuildOptions build = options.build;
    build.observer = callbacks.observer;
    // Quitting interrupts the running engine pass rather than waiting for the
    // build to converge.
    build.stopToken = stopToken;

    InstallHistory installs;

    // What the last build read, if there was one, is watched from the start,
    // so an edit made during the very first build is not lost either.
    watcher.setWatchSet(
        computeWatchSet(build, env.scanBuildFiles(build), { }, options.extras.watchExtraPaths),
        makeWatchExclusion(build, env.publishedArtifactPaths(build)));

    while (!stopToken.stop_requested()) {
        // Snapshot before building: a save that lands mid-build must trigger
        // the next build, not be absorbed into the baseline.
        auto preBuild = watcher.captureBaseline();
        const auto startedAt = fs::file_time_type::clock::now();
        auto start = env.now();
        BuildResult result;
        try {
            // Never prompts: the TUI owns the terminal. Installs happen only
            // into a writable TeX tree, or where the configuration or
            // --install-missing allows; otherwise a hint says what to run.
            // The log has no place on the screen: when an install fails, its
            // note says why and holds the end of tlmgr's output.
            std::ostringstream installLog;
            result = options.extras.installMissing
                ? env.buildInstallingMissing(build,
                      InstallPolicy { .requested = options.extras.installMissingRequested,
                          .destination = options.extras.installDestination,
                          .history = &installs },
                      installLog)
                : env.runBuild(build);
            env.addInstallHints(result.diagnostics, options.extras.installDestination);
            // Don't pay for the failing pdflatex attempt on every save.
            if (result.retriedEngine)
                build.engine = result.engine;
        } catch (const std::exception& e) {
            // Engine not installed, database trouble — surface it like a failed
            // build instead of tearing down the watch session.
            result.success = false;
            result.failureKind = FailureKind::Environment;
            result.lastError = e.what();
        }
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
            env.now() - start);

        auto watchSet = computeWatchSet(build, env.scanBuildFiles(build),
            result, options.extras.watchExtraPaths);
        // Our own outputs must never retrigger a build: drop anything under
        // the output directory and the published PDF/SyncTeX.
        watcher.setWatchSet(watchSet,
            makeWatchExclusion(build, env.publishedArtifactPaths(build)));

        markEditedSince(startedAt, watcher.captureBaseline(), preBuild);

        callbacks.onResult(std::move(result), duration, watchSet.size());

        auto changed = watcher.waitForChange(stopToken, preBuild);
        if (stopToken.stop_requested())
            return;
        // Nothing changed: the user asked for this build, so it must run even
        // though everything is up to date.
        build.forceRebuild = changed.empty();
        if (changed.empty()) {
            // Asked for by the user: they may have fixed what failed.
            installs.clear();
            forgetFailedLookups();
        }
        callbacks.onRebuild(std::move(changed));
    }
}

void runWatchLoop(const EffectiveOptions& options, IFileWatcher& watcher,
    const std::stop_token& stopToken, const WatchLoopCallbacks& callbacks)
{
    SystemWatchEnv env(stopToken);
    runWatchLoop(options, watcher, stopToken, callbacks, env);
}

void printInterruptedInstalls(const BuildResult& result, std::ostream& err)
{
    for (const auto& d : result.diagnostics) {
        if (d.category != "install" || d.severity != Diagnostic::Severity::Warning)
            continue;
        err << "maketex: warning: " << terminalSafe(d.message) << "\n";
        if (!d.hint.empty())
            err << "  hint: " << d.hint << "\n";
    }
}

int runWatchPlain(const EffectiveOptions& options, IFileWatcher& watcher,
    IWatchEnv& env)
{
    const bool styled = env.isStyled(options.extras.plain);

    WatchLoopCallbacks callbacks {
        .observer = announceWaiting(options.build, env.err()),
        .onResult =
            [&](const BuildResult& result,
                std::chrono::milliseconds duration, std::size_t watched) {
                printHumanReport(result, options.build, options.extras.verbose,
                    styled, env.out(), env.err());
                env.out() << "maketex: watching " << watched << " path"
                          << (watched == 1 ? "" : "s") << " ("
                          << duration.count()
                          << " ms build, Ctrl-C to stop)\n";
                // Each report must reach a pipe (`| tee log`, an editor
                // plugin) now, not when the buffer fills or we exit.
                env.out().flush();
                env.err().flush();
            },
        .onRebuild =
            [&](const std::vector<fs::path>& changed) {
                for (const auto& p : changed)
                    env.out() << "maketex: changed: "
                              << p.filename().string() << "\n";
                env.out().flush();
            },
    };

    // Runs until a signal (Ctrl-C, SIGTERM) requests the stop; the build in
    // progress is cancelled with it.
    runWatchLoop(options, watcher, options.build.stopToken, callbacks, env);
    return 0;
}

int runWatchPlain(const EffectiveOptions& options, IFileWatcher& watcher)
{
    SystemWatchEnv env(options.build.stopToken);
    return runWatchPlain(options, watcher, env);
}

} // namespace maketex::cli

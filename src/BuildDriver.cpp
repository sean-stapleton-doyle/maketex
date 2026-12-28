#include "maketex/BuildDriver.h"

#include "maketex/DiagnosticExtractor.h"
#include "maketex/FileStateTracker.h"
#include "maketex/IFileHasher.h"
#include "maketex/ITool.h"
#include "maketex/Launch.h"
#include "maketex/StateDatabase.h"
#include "maketex/ToolContext.h"
#include "maketex/ToolInvocation.h"
#include "maketex/build/BuildFileSets.h"
#include "maketex/driver/FileDigests.h"
#include "maketex/driver/PassAnalysis.h"
#include "maketex/driver/ToolPass.h"
#include "maketex/graph/FileNode.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/FlsParser.h"
#include "maketex/parsers/LogParser.h"
#include "maketex/tools/InputLocator.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <format>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace maketex {

namespace fs = std::filesystem;

BuildDriver::BuildDriver(IEngine& engine,
    StateDatabase& db,
    IFileHasher& hasher,
    EngineInvocation inv,
    Config config)
    : m_engine(engine)
    , m_db(db)
    , m_hasher(hasher)
    , m_inv(std::move(inv))
    , m_maxPasses(config.maxPasses)
    , m_tools(std::move(config.tools))
    , m_ignorePrefixes(std::move(config.ignorePrefixes))
    , m_observer(std::move(config.observer))
    , m_processLimits(std::move(config.processLimits))
    , m_contentFilters(std::move(config.contentFilters))
    , m_diagnosticPolicy(std::move(config.diagnosticPolicy))
    , m_preambleProvider(std::move(config.preambleProvider))
    , m_draftFirstPass(config.draftFirstPass)
    , m_xelatexXdvSplit(config.xelatexXdvSplit)
    , m_processRunner(std::move(config.processRunner))
    , m_clock(std::move(config.clock))
    , m_readGuard(std::move(config.readGuard))
    , m_sourceResolver(m_readGuard)
{
}

BuildDriver::BuildDriver(IEngine& engine,
    StateDatabase& db,
    IFileHasher& hasher,
    EngineInvocation inv)
    : BuildDriver(engine, db, hasher, std::move(inv), Config { })
{
}

void BuildDriver::notify(const BuildEvent& event) const
{
    if (m_observer)
        m_observer(event);
}

std::int64_t BuildDriver::nowEpoch() const
{
    return m_clock ? m_clock() : static_cast<std::int64_t>(std::time(nullptr));
}

// ── helpers ───────────────────────────────────────────────────────────────────

namespace {

    std::optional<std::pair<fs::file_time_type, std::uintmax_t>> stampOf(const fs::path& path)
    {
        std::error_code ec;
        auto mtime = fs::last_write_time(path, ec);
        if (ec)
            return std::nullopt;
        auto size = fs::file_size(path, ec);
        if (ec)
            return std::nullopt;
        return std::pair { mtime, size };
    }

} // namespace

std::string BuildDriver::engineRuleName() const
{
    return std::string(m_engine.name()) + ":" + m_inv.resolvedJobName();
}

FlsParser BuildDriver::makeFlsParser() const
{
    return projectFlsParser(m_inv.texFile.parent_path(), m_ignorePrefixes, m_readGuard);
}

FileStateTracker BuildDriver::makeTracker() const
{
    FileStateTracker tracker(m_db, m_hasher);
    for (const auto& [extension, pattern] : m_contentFilters)
        tracker.setIgnorePattern(extension, pattern);
    tracker.setReadGuard(m_readGuard);
    return tracker;
}

driver::ToolPass BuildDriver::makeToolPass(driver::FileDigests& digests) const
{
    return driver::ToolPass(
        driver::ToolPass::Deps {
            .db = m_db,
            .digests = digests,
            .runner = m_processRunner,
            .limits = m_processLimits,
            .observer = m_observer,
            .clock = m_clock,
        },
        m_inv);
}

ToolContext BuildDriver::makeToolContext() const
{
    auto logFile = m_inv.jobFile(".log");
    auto auxFile = m_inv.jobFile(".aux");
    auto flsFile = m_inv.jobFile(".fls");
    auto flsParser = makeFlsParser();
    return ToolContext(
        m_inv,
        [logFile, guard = m_readGuard] { return LogParser { guard }.parse(logFile).value_or(LogRecord { }); },
        [auxFile, guard = m_readGuard] {
            if (!fs::exists(auxFile))
                return AuxRecord { };
            return AuxParser { guard }.parse(auxFile).value_or(AuxRecord { });
        },
        [flsFile, flsParser] { return flsParser.parse(flsFile).value_or(FlsRecord { }); },
        m_processRunner,
        m_readGuard);
}

// ── BuildDriver::updateGraphFromFls ───────────────────────────────────────────

void BuildDriver::updateGraphFromFls(const fs::path& fls)
{
    auto parsed = makeFlsParser().parse(fls);
    if (!parsed.has_value())
        return; // .fls unreadable — nothing to wire up this pass
    const auto& rec = parsed.value();

    // Build a set of paths that appear as inputs so we can distinguish
    // output-only files (log, pdf) from read-write files (aux) that must
    // be snapshotted for convergence detection.
    std::unordered_set<std::string> inputPaths;
    for (const auto& p : rec.inputs)
        inputPaths.insert(driver::FileDigests::canonicalKey(p));

    // The .fls is the complete record of one pass: an \input the user
    // removed must stop being a dependency (and stop being persisted).
    auto& latexRule = m_graph.getOrAddRule(engineRuleName());
    latexRule.clearEdges();

    for (const auto& p : rec.inputs) {
        auto& node = m_graph.getOrAddFile(p, FileRole::Source);
        latexRule.addInput(&node);
    }
    for (const auto& p : rec.outputs) {
        if (inputPaths.contains(driver::FileDigests::canonicalKey(p))) {
            auto& node = m_graph.getOrAddFile(p, FileRole::Generated);
            node.setRole(FileRole::Generated);
            latexRule.addOutput(&node);
        } else {
            auto& node = m_graph.getOrAddFile(p, FileRole::Output);
            // A tool may have registered it first (as a tool input, e.g.
            // the .idx); the engine writing it settles its role.
            if (node.role() == FileRole::Source)
                node.setRole(FileRole::Output);
            latexRule.addOutput(&node);
        }
    }
}

// ── BuildDriver::engineUpToDate ──────────────────────────────────────────────

bool BuildDriver::engineUpToDate(FileStateTracker& tracker)
{
    auto fls = m_inv.jobFile(".fls");
    if (!fs::exists(fls))
        return false;

    updateGraphFromFls(fls);

    auto* latexRule = m_graph.findRule(engineRuleName());
    if (!latexRule || latexRule->inputs().empty())
        return false;

    for (auto* node : latexRule->inputs())
        if (auto r = node->refresh(tracker); !r)
            return false; // snapshot error — fall through to a real build pass
    if (latexRule->isStale(m_db))
        return false;

    // Inputs are unchanged, but a deleted product (the PDF) or read-back
    // file (the .aux) still requires a rebuild — isStale only looks at
    // inputs. Scratch files a package writes and deletes in the same run
    // (minted's .pyg) are neither and must not block the skip.
    // A read-back file counts only if it existed when the build was
    // recorded: minted writes, reads, and deletes main.pyg in every pass.
    for (auto* node : latexRule->outputs()) {
        bool needed = driver::isFinalProduct(node->path())
            || (node->role() == FileRole::Generated
                && m_db.getRuleInputHash(engineRuleName(), node->path().string()));
        if (needed && !fs::exists(node->path()))
            return false;
    }
    // Under XeLaTeX -no-pdf split, the .fls records .xdv rather than .pdf:
    // verify the final PDF produced by xdvipdfmx still exists.
    if (m_xelatexXdvSplit && !fs::exists(m_inv.jobFile(".pdf")))
        return false;
    return true;
}

// ── convergence signals ───────────────────────────────────────────────────────

std::optional<std::string> BuildDriver::appearedInput(const LogRecord& log) const
{
    // Every cold run logs "No file <job>.aux.". What it writes there is
    // mostly checked already — LaTeX warns "Label(s) may have changed",
    // tools key on bibliography records — so a newly written .aux forces a
    // second pass only when it holds content nothing checks. That keeps a
    // simple document at one pass without trusting a package's custom
    // .aux data to a single run.
    auto ownAux = m_inv.resolvedJobName() + ".aux";
    std::error_code ec;
    for (const auto& name : log.missingFiles) {
        if (name == ownAux) {
            auto aux = m_inv.jobFile(".aux");
            if (fs::exists(aux, ec))
                if (auto rec = AuxParser { m_readGuard }.parse(aux); rec && rec->hasUncheckedContent)
                    return name + " holds package data LaTeX doesn't check";
            continue;
        }
        for (const auto& dir : { m_inv.outputDir, m_inv.texFile.parent_path() })
            if (fs::exists(dir / name, ec))
                return name + " now exists";
    }
    return std::nullopt;
}

BuildDriver::Stamps BuildDriver::stampKnownSources() const
{
    Stamps stamps;
    stamps[m_inv.texFile] = { .stamp = stampOf(m_inv.texFile) };
    if (const auto* latexRule = m_graph.findRule(engineRuleName()))
        for (const auto* node : latexRule->inputs())
            if (node->role() == FileRole::Source)
                stamps[node->path()] = {
                    .stamp = stampOf(node->path()),
                    .hash = node->hasFreshState() && node->state().exists
                        ? std::optional { node->state().hash }
                        : std::nullopt,
                };
    return stamps;
}

std::optional<fs::path> BuildDriver::editedDuringPass(
    const Stamps& before, const FileStateTracker& tracker)
{
    for (const auto& [path, known] : before) {
        if (stampOf(path) == known.stamp)
            continue;
        auto now = tracker.snapshot(path);
        if (known.hash && now && now->exists && now->hash == *known.hash)
            continue;
        return path;
    }
    return std::nullopt;
}

std::optional<fs::path> BuildDriver::newSourceSavedSince(
    fs::file_time_type start, const Stamps& before) const
{
    constexpr std::array<std::string_view, 8> kWritten = {
        ".tex", ".ltx", ".sty", ".cls", ".def", ".cfg", ".tikz", ".pgf"
    };
    const auto* latexRule = m_graph.findRule(engineRuleName());
    if (!latexRule)
        return std::nullopt;
    for (const auto* node : latexRule->inputs()) {
        const auto& path = node->path();
        if (node->role() != FileRole::Source || before.contains(path)
            || !std::ranges::contains(kWritten, path.extension().string())
            || build::isUnderRoot(path, m_inv.outputDir))
            continue;
        if (auto stamp = stampOf(path); stamp && stamp->first >= start)
            return path;
    }
    return std::nullopt;
}

void BuildDriver::persistFileStates()
{
    std::vector<FileState> states;
    for (auto* f : m_graph.files()) {
        if (f->hasFreshState())
            states.push_back(f->state());
    }
    m_db.upsertFileStates(states);
}

// ── BuildDriver::run steps ────────────────────────────────────────────────────

void BuildDriver::recordUnreadable(DriverResult& result, const driver::FileError& error) const
{
    result.failureKind = FailureKind::UnreadableFile;
    result.lastError = driver::describe(error, m_inv.texFile.parent_path());
    result.diagnostics = { Diagnostic {
        .severity = Diagnostic::Severity::Error,
        .message = result.lastError,
        .category = "unreadable-file",
        .hint = "the build depends on this file: check its permissions",
    } };
}

void BuildDriver::recordNotConverged(ConvergenceState& state) const
{
    auto& result = state.result;
    result.failureKind = FailureKind::NotConverged;
    result.lastError = std::format("did not converge after {} {}: {}",
        m_maxPasses, m_maxPasses == 1 ? "pass" : "passes", state.pending);
    result.diagnostics = { Diagnostic {
        .severity = Diagnostic::Severity::Error,
        .message = std::format("another pass was still needed after pass {}: {}", m_maxPasses, state.pending),
        .category = "not-converged",
        .hint = "allow more passes with --max-passes; if that does not help, something in the "
                "document writes different content in every pass",
    } };
    std::ranges::move(state.engineDiagnostics, std::back_inserter(result.diagnostics));
    std::ranges::move(state.toolWarnings, std::back_inserter(result.diagnostics));
}

void BuildDriver::recordToolFailure(DriverResult& result, driver::ToolPassOutcome& outcome) const
{
    if (outcome.snapshotError) {
        recordUnreadable(result, *outcome.snapshotError);
        return;
    }
    if (!outcome.failure) {
        result.failureKind = FailureKind::ToolFailed;
        result.lastError = outcome.failedToolName + " failed";
        return;
    }
    result.failureKind = driver::failureKindOf(*outcome.failure, FailureKind::ToolFailed);
    result.lastError = driver::failureMessage(outcome.failedToolName, *outcome.failure);
    result.diagnostics = diagnostics::extract(*outcome.failure);
}

std::optional<DriverResult> BuildDriver::finishWithoutEnginePass(driver::FileDigests& digests)
{
    // The engine's own inputs are unchanged, but a tool's may not be (.bib
    // files are read by bibtex, never by latex). Run just those tools; only if
    // one rewrites a file latex reads is a pass needed.
    auto ctx = makeToolContext();
    auto tools = makeToolPass(digests).run(m_tools, ctx);
    DriverResult result;
    if (tools.failure || tools.snapshotError) {
        recordToolFailure(result, tools);
        return result;
    }
    if (tools.outputsChanged)
        return std::nullopt;

    persistFileStates();
    result.diagnostics = m_db.getRuleDiagnostics(engineRuleName());
    std::ranges::move(tools.diagnostics, std::back_inserter(result.diagnostics));
    if (auto policyError = applyDiagnosticPolicy(result.diagnostics, m_diagnosticPolicy)) {
        result.failureKind = FailureKind::DiagnosticPolicy;
        result.lastError = std::move(*policyError);
        result.success = false;
        return result;
    }
    if (!tools.ranAny) {
        notify({ .kind = BuildEvent::Kind::SkippedUpToDate });
        result.upToDate = true;
    }
    result.success = true;
    return result;
}

void BuildDriver::ensurePreamble()
{
    if (m_inv.preamble.empty() && m_preambleProvider)
        m_inv.preamble = m_preambleProvider();
}

std::expected<void, driver::FileError> BuildDriver::refreshEngineInputs(
    RuleNode& latexRule, FileStateTracker& tracker)
{
    if (auto fls = m_inv.jobFile(".fls"); fs::exists(fls))
        updateGraphFromFls(fls);
    for (auto* node : latexRule.inputs()) {
        if (auto r = node->refresh(tracker); !r)
            return std::unexpected(driver::FileError { node->path(), r.error() });
    }
    return { };
}

bool BuildDriver::finalizeXdv(RuleNode& latexRule,
    const std::string& command,
    ConvergenceState& state)
{
    auto xdv = m_inv.jobFile(".xdv");
    if (!fs::exists(xdv))
        return true;

    notify({ .kind = BuildEvent::Kind::ToolStarted, .toolName = "xdvipdfmx" });
    // Run from the source directory, where the engine ran: the .xdv records
    // image names as written, and kpathsea never searches for "./fig.png",
    // so only the engine's working directory resolves them.
    const auto sourceDir = m_inv.texFile.parent_path();
    ToolInvocation xdvInv {
        .workingDir = sourceDir,
        .jobName = m_inv.resolvedJobName(),
        .outputDir = m_inv.outputDir,
        .sourceDir = sourceDir,
    };
    std::vector<std::string> xdvArgs {
        "xdvipdfmx", "-o", m_inv.jobFile(".pdf").string(), xdv.string()
    };
    auto xdvEnv = toolSearchEnv(sourceDir, m_inv.extraEnv);
    auto xdvRes = launchProcess(m_processRunner, xdvArgs, sourceDir,
        InvokerKind::Xdvipdfmx, std::move(xdvInv), xdvEnv, m_processLimits);
    notify({ .kind = BuildEvent::Kind::ToolFinished,
        .toolName = "xdvipdfmx",
        .success = xdvRes.success() });
    if (!xdvRes.success()) {
        latexRule.markRan(m_db, false, command);
        state.result.failureKind = driver::failureKindOf(xdvRes, FailureKind::ToolFailed);
        state.result.lastError = driver::failureMessage("xdvipdfmx", xdvRes);
        state.result.diagnostics = diagnostics::extract(xdvRes);
        return false;
    }
    state.xdvWarnings = diagnostics::extract(xdvRes);
    return true;
}

void BuildDriver::finalizeConverged(const RunResult<EngineInvocation>& engineResult,
    RuleNode& latexRule,
    const std::string& command,
    ConvergenceState& state)
{
    // TeX leaves the last run's files alone when it has no pages to write:
    // none of them belongs to the document as it is now.
    if (diagnostics::producedNoPages(engineResult)) {
        for (const char* ext : { ".pdf", ".synctex.gz", ".xdv" }) {
            std::error_code ec;
            fs::remove(m_inv.jobFile(ext), ec);
        }
    }
    if (m_xelatexXdvSplit && !finalizeXdv(latexRule, command, state))
        return;

    state.result.diagnostics = diagnostics::extract(engineResult, m_sourceResolver);
    std::ranges::move(state.xdvWarnings, std::back_inserter(state.result.diagnostics));
    const auto engineDiagnostics = state.result.diagnostics;
    std::ranges::move(state.toolWarnings, std::back_inserter(state.result.diagnostics));
    if (auto policyError = applyDiagnosticPolicy(state.result.diagnostics, m_diagnosticPolicy)) {
        // Failed by diagnostic policy: don't record as succeeded so the next
        // invocation does not skip as "up to date".
        latexRule.markRan(m_db, false, command);
        persistFileStates();
        state.result.failureKind = FailureKind::DiagnosticPolicy;
        state.result.lastError = std::move(*policyError);
        state.result.success = false;
        return;
    }
    latexRule.markRan(m_db, true, command);
    // As found, before the policy: another build may apply a different one.
    m_db.setRuleDiagnostics(engineRuleName(), engineDiagnostics);
    persistFileStates();
    state.result.success = true;
}

RunResult<EngineInvocation> BuildDriver::runEngine(EngineInvocation inv)
{
    auto result = m_engine.run(inv, m_processLimits);
    if (inv.formatName.empty() || !diagnostics::rejectedFormat(result))
        return result;
    // Removed, so that the next build dumps it afresh.
    std::error_code ec;
    fs::remove(m_inv.outputDir / (inv.formatName + ".fmt"), ec);
    for (auto* each : { &m_inv, &inv }) {
        each->formatName.clear();
        each->skipPreamble = false;
    }
    return m_engine.run(inv, m_processLimits);
}

BuildDriver::PassStep BuildDriver::runPass(int pass,
    FileStateTracker& tracker,
    driver::FileDigests& digests,
    RuleNode& latexRule,
    const std::string& command,
    ConvergenceState& state)
{
    auto before = digests.takeSnapshot();
    if (!before) {
        recordUnreadable(state.result, before.error());
        return PassStep::Done;
    }

    notify({ .kind = BuildEvent::Kind::PassStarted, .pass = pass + 1 });
    // Sources that exist before the pass; a file created during it
    // (epstopdf's figure-eps-converted-to.pdf) is generated, not edited.
    auto sourcesBefore = stampKnownSources();
    const auto passStart = fs::file_time_type::clock::now();
    EngineInvocation passInv = m_inv;
    passInv.draftMode = (pass == 0 && m_draftFirstPass) || m_xelatexXdvSplit;
    auto engineResult = runEngine(std::move(passInv));
    // Checked now, before tools rewrite their outputs (.bbl is a source the
    // engine reads): only the user's saves during the pass count.
    auto edited = editedDuringPass(sourcesBefore, tracker);
    ++state.result.passes;
    notify({ .kind = BuildEvent::Kind::PassFinished,
        .pass = pass + 1,
        .success = engineResult.success() });

    if (!engineResult.success()) {
        latexRule.markRan(m_db, false, command);
        state.result.failureKind = driver::failureKindOf(engineResult, FailureKind::EngineFailed);
        state.result.lastError = driver::failureMessage("latex", engineResult);
        state.result.diagnostics = diagnostics::extract(engineResult, m_sourceResolver);
        return PassStep::Done;
    }

    if (auto r = refreshEngineInputs(latexRule, tracker); !r) {
        recordUnreadable(state.result, r.error());
        return PassStep::Done;
    }
    if (!edited)
        edited = newSourceSavedSince(passStart, sourcesBefore);
    auto after = digests.takeSnapshot();
    if (!after) {
        recordUnreadable(state.result, after.error());
        return PassStep::Done;
    }

    auto readBackChanged = driver::firstChangedReadBack(
        std::as_const(m_graph).files(), *before, *after);
    auto ctx = makeToolContext();
    auto tools = makeToolPass(digests).run(m_tools, ctx);
    if (tools.failure || tools.snapshotError) {
        latexRule.markRan(m_db, false, command);
        recordToolFailure(state.result, tools);
        return PassStep::Done;
    }
    state.toolWarnings = std::move(tools.diagnostics);

    auto reasons = driver::rerunReasons(driver::PassSignals {
        .pass = pass,
        .logAskedRerun = ctx.log().rerunNeeded,
        .readBackChanged = std::move(readBackChanged),
        .appearedInput = appearedInput(ctx.log()),
        .editedDuringPass = std::move(edited),
        .toolChanges = std::move(tools.changes),
        .draftFirstPass = m_draftFirstPass,
        .xdvSplit = m_xelatexXdvSplit,
    });
    if (!reasons.empty()) {
        if (pass + 1 == m_maxPasses) { // there is no next pass to announce
            state.pending = driver::joinRerunReasons(reasons);
            state.engineDiagnostics = diagnostics::extract(engineResult, m_sourceResolver);
            return PassStep::Rerun;
        }
        state.result.rerunReasons.push_back(driver::formatRerunReason(pass + 2, reasons));
        notify({ .kind = BuildEvent::Kind::RerunScheduled,
            .pass = pass + 2,
            .detail = driver::joinRerunReasons(reasons) });
        return PassStep::Rerun;
    }

    finalizeConverged(engineResult, latexRule, command, state);
    return PassStep::Done;
}

DriverResult BuildDriver::run()
{
    if (m_maxPasses < 1)
        return DriverResult { .failureKind = FailureKind::InvalidOptions, .lastError = "max passes must be at least 1" };

    auto tracker = makeTracker();
    driver::FileDigests digests(m_graph, tracker, m_hasher);
    if (engineUpToDate(tracker)) {
        if (auto done = finishWithoutEnginePass(digests))
            return *std::move(done);
    }

    auto& latexRule = m_graph.getOrAddRule(engineRuleName());
    const auto command = m_inv.texFile.string();
    ensurePreamble();

    ConvergenceState state;
    for (int pass = 0; pass < m_maxPasses; ++pass) {
        if (runPass(pass, tracker, digests, latexRule, command, state) == PassStep::Done)
            return std::move(state.result);
    }

    // A non-converged PDF must not count as current: the next invocation has
    // to rebuild rather than report "up to date".
    latexRule.markRan(m_db, false, command);
    recordNotConverged(state);
    return std::move(state.result);
}

} // namespace maketex

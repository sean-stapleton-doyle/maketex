#include "maketex/Build.h"

#include "maketex/Blake3Hasher.h"
#include "maketex/DocumentProbe.h"
#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/StateDatabase.h"
#include "maketex/ToolFactory.h"
#include "maketex/build/BuildAttempts.h"
#include "maketex/build/BuildHeuristics.h"
#include "maketex/build/BuildLock.h"
#include "maketex/build/Containment.h"
#include "maketex/build/EngineMemory.h"
#include "maketex/build/Environment.h"
#include "maketex/build/Fingerprint.h"
#include "maketex/build/JobName.h"
#include "maketex/build/OutputDir.h"
#include "maketex/build/PreambleFormat.h"
#include "maketex/build/PreambleHooks.h"
#include "maketex/build/Publish.h"
#include "maketex/build/TexSystemRoots.h"
#include "maketex/engines/EngineFactory.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

#ifndef MAKETEX_VERSION
#define MAKETEX_VERSION "0.0.0-unknown"
#endif

namespace maketex {

std::string_view version()
{
    return MAKETEX_VERSION;
}

namespace {

    std::runtime_error cannotWriteTo(const fs::path& dir, const std::string& reason)
    {
        return std::runtime_error("cannot write to " + dir.string() + ": " + reason
            + " (make the folder writable, or choose another output folder with -o)");
    }

    fs::path prepareOutputDir(const BuildOptions& options, const ReadGuard& readGuard)
    {
        fs::path outDir = options.resolvedOutputDir();
        std::error_code ec;
        fs::create_directories(outDir, ec);
        if (ec)
            throw cannotWriteTo(outDir, ec.message());
        if (options.usesDefaultOutputDir())
            build::ignoreInVersionControl(outDir, readGuard);
        build::mirrorSourceDirectories(options.texFile.parent_path(), outDir);
        return outDir;
    }

    std::vector<std::unique_ptr<ITool>> createTools(const BuildOptions& options)
    {
        std::vector<std::unique_ptr<ITool>> tools;
        tools.reserve(options.tools.size() + options.customTools.size());
        for (ToolKind kind : options.tools)
            tools.push_back(createTool(kind));
        for (const auto& recipe : options.customTools)
            tools.push_back(std::make_unique<HashTriggeredTool>(recipe));
        return tools;
    }

    EngineInvocation makeEngineInvocation(const BuildOptions& options,
        const fs::path& outDir,
        const std::optional<std::string>& flagJobName,
        std::vector<std::pair<std::string, std::string>> extraEnv)
    {
        return EngineInvocation {
            .texFile = options.texFile,
            .outputDir = outDir,
            .jobName = options.jobName ? options.jobName : flagJobName,
            .haltOnError = options.haltOnError,
            .shellEscape = options.shellEscape,
            .synctex = options.synctex,
            .extraEnv = std::move(extraEnv),
        };
    }

    void maybeAttachPreambleFormat(const BuildOptions& options,
        EngineKind engineKind,
        const EngineArguments& engineArguments,
        const fs::path& outDir,
        const std::vector<std::pair<std::string, std::string>>& extraEnv,
        StateDatabase& stateDb,
        Blake3Hasher& hasher,
        EngineInvocation& inv)
    {
        if (!options.preambleCache || engineKind != EngineKind::PdfLaTeX)
            return;
        auto fmt = build::preparePreambleFormat(options, engineArguments, outDir,
            inv.resolvedJobName(), extraEnv, stateDb, hasher, options.processRunner);
        if (fmt.empty())
            return;
        inv.formatName = std::move(fmt);
        inv.skipPreamble = true;
        inv.extraEnv.emplace_back("TEXFORMATS", build::prependTexFormats(outDir));
    }

    BuildDriver::Config makeDriverConfig(const BuildOptions& options,
        EngineKind engineKind,
        const EngineArguments& engineArguments,
        const fs::path& outDir,
        const EngineInvocation& inv,
        std::vector<ITool*> toolPtrs,
        ReadGuard readGuard)
    {
        const bool xdvAvailable = engineKind == EngineKind::XeLaTeX
            && build::findOnPath("xdvipdfmx").has_value();
        const bool coldMultiPass = !xdvAvailable
            && (engineKind == EngineKind::PdfLaTeX || engineKind == EngineKind::LuaLaTeX)
            && options.maxPasses >= 2
            && build::likelyMultiPassColdBuild(options.texFile, inv.jobFile(".aux"));
        const auto modes = build::chooseDriverModes(
            engineKind, options.maxPasses, xdvAvailable, coldMultiPass);

        BuildDriver::Config driverConfig {
            .maxPasses = options.maxPasses,
            .tools = std::move(toolPtrs),
            .ignorePrefixes = texSystemRootsFor(options),
            .observer = options.observer,
            .processLimits = WaitLimits {
                .timeout = options.processTimeout,
                .stop = options.stopToken,
            },
            .diagnosticPolicy = options.diagnosticPolicy,
            .preambleProvider = [texFile = options.texFile, outDir, engineKind, prog = engineArguments.program, shellEscape = options.shellEscape, runner = options.processRunner, within = options.projectRoot] {
                return build::buildPreambleHooks(texFile, outDir, engineKind, prog, shellEscape, runner, within);
            },
            .draftFirstPass = modes.draftFirstPass,
            .xelatexXdvSplit = modes.xelatexXdvSplit,
        };
        driverConfig.processRunner = options.processRunner;
        driverConfig.readGuard = std::move(readGuard);
        if (!options.contentFilters.empty())
            driverConfig.contentFilters = build::mergeContentFilters(options.contentFilters);
        return driverConfig;
    }

    // A document that lost its pages leaves the PDF published before beside
    // it: say so, rather than let it pass for this build's.
    void noteStalePdf(std::vector<Diagnostic>& diagnostics, const fs::path& pdf)
    {
        std::error_code ec;
        auto noOutput = std::ranges::find(diagnostics, "no-output", &Diagnostic::category);
        if (noOutput != diagnostics.end() && fs::exists(pdf, ec))
            noOutput->hint = pdf.filename().string() + " is from an earlier build";
    }

    void reportPublishFailures(BuildResult& result,
        const std::vector<PublishFailure>& failures,
        const fs::path& outDir,
        const fs::path& texDir,
        const DiagnosticPolicy& policy)
    {
        std::vector<Diagnostic> warnings;
        for (const auto& failure : failures) {
            const auto name = failure.path.filename();
            warnings.push_back(Diagnostic {
                .severity = Diagnostic::Severity::Warning,
                .message = "cannot write " + name.string() + " beside the document: "
                    + failure.error.message(),
                .category = "publish",
                .hint = "this build's is " + (outDir / name).lexically_relative(texDir).generic_string(),
            });
        }
        // The driver applied the policy to what it found; this came later.
        if (auto error = applyDiagnosticPolicy(warnings, policy)) {
            result.success = false;
            result.upToDate = false;
            result.lastError = std::move(*error);
            result.published.clear();
        }
        std::ranges::move(warnings, std::back_inserter(result.diagnostics));
    }

    void finalizeBuildResult(BuildResult& result,
        const BuildOptions& options,
        const fs::path& outDir,
        const EngineInvocation& inv,
        StateDatabase& stateDb,
        const ReadGuard& readGuard,
        bool suppressResetNotice)
    {
        if (stateDb.wasReset() && !suppressResetNotice)
            result.diagnostics.insert(result.diagnostics.begin(),
                Diagnostic {
                    .severity = Diagnostic::Severity::Info,
                    .message = "build options or the maketex version changed — "
                               "rebuilt from scratch",
                });

        if (!result.success)
            return;
        if (!options.usesDefaultOutputDir()) {
            std::error_code ec;
            if (fs::exists(inv.jobFile(".pdf"), ec))
                result.published.push_back(inv.jobFile(".pdf"));
            return;
        }
        const auto texDir = options.texFile.parent_path();
        const auto job = inv.resolvedJobName();
        std::vector<PublishFailure> failures;
        result.published = build::publishResultArtifacts(
            result.upToDate, outDir, texDir, job, stateDb, readGuard, &failures);
        noteStalePdf(result.diagnostics, texDir / (job + ".pdf"));
        if (!failures.empty())
            reportPublishFailures(result, failures, outDir, texDir, options.diagnosticPolicy);
    }

    // The state database at path, begun afresh when the file there is
    // damaged: it only saves work, and no build could get past it.
    // damaged tells whether that happened.
    std::unique_ptr<StateDatabase> openState(
        const fs::path& path, const StateDbConfig& config, bool& damaged)
    {
        auto open = [&] {
            return std::make_unique<StateDatabase>(
                openDatabaseFile(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE), config);
        };
        try {
            try {
                return open();
            } catch (const SQLite::Exception& e) {
                if (!isDamagedDatabase(e))
                    throw;
            }
            damaged = true;
            for (const char* suffix : { "", "-wal", "-shm", "-journal" }) {
                fs::path file = path;
                file += suffix;
                std::error_code ec;
                fs::remove(file, ec);
            }
            return open();
        } catch (const SQLite::Exception& e) {
            // The database is the first file a build creates here.
            std::error_code ec;
            if (e.getErrorCode() == SQLITE_CANTOPEN && !fs::exists(fs::symlink_status(path, ec)))
                throw cannotWriteTo(path.parent_path(), "no file can be created there");
            throw std::runtime_error(
                "cannot use the build state in " + path.string() + ": " + e.what());
        }
    }

    BuildResult cancelledResult(EngineKind engine)
    {
        BuildResult result;
        result.engine = engine;
        result.lastError = "cancelled";
        result.diagnostics.push_back(Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .message = "build cancelled",
            .category = "cancelled",
        });
        return result;
    }

    BuildResult buildWith(const BuildOptions& options, EngineKind engineKind,
        bool suppressResetNotice)
    {
        auto [engineArguments, flagJobName] = build::splitJobName(options.engineArguments);
        auto engine = createEngine(engineKind, engineArguments, options.processRunner);
        // What this build may read, and where it may write: the hasher opens
        // files through it, as the driver's parsers do.
        auto readGuard = readGuardFor(options);
        fs::path outDir = prepareOutputDir(options, readGuard);
        Blake3Hasher hasher { readGuard };
        auto tools = createTools(options);
        auto extraEnv = build::searchPathEnv(options);
        auto inv = makeEngineInvocation(options, outDir, flagJobName, extraEnv);

        // Held until the build returns: a second maketex building this
        // document (watch plus a manual run) waits instead of interleaving
        // writes to the same .aux and PDF.
        build::BuildLock lock(buildLockPath(outDir, inv.resolvedJobName()), options.stopToken, [&options] {
            if (options.observer)
                options.observer({ .kind = BuildEvent::Kind::WaitingForLock });
        });
        // The wait may have ended without the lock: the files are not ours.
        if (options.stopToken.stop_requested())
            return cancelledResult(engineKind);

        std::vector<std::string_view> toolNames;
        std::vector<ITool*> toolPtrs;
        toolNames.reserve(tools.size());
        toolPtrs.reserve(tools.size());
        for (const auto& t : tools) {
            toolNames.push_back(t->name());
            toolPtrs.push_back(t.get());
        }

        bool damagedState = false;
        auto state = openState(outDir / ".maketex.db",
            StateDbConfig {
                .projectRoot = options.texFile.parent_path(),
                .fingerprint = build::buildFingerprint(options, engine->name(), toolNames),
                .jobName = inv.resolvedJobName(),
            },
            damagedState);
        StateDatabase& stateDb = *state;
        if (options.forceRebuild)
            stateDb.forgetJobRules(inv.resolvedJobName());

        maybeAttachPreambleFormat(
            options, engineKind, engineArguments, outDir, extraEnv, stateDb, hasher, inv);

        auto driverConfig = makeDriverConfig(
            options, engineKind, engineArguments, outDir, inv, std::move(toolPtrs), readGuard);
        BuildDriver driver(*engine, stateDb, hasher, inv, std::move(driverConfig));
        BuildResult result;
        static_cast<DriverResult&>(result) = driver.run();
        result.engine = engineKind;

        if (damagedState)
            result.diagnostics.insert(result.diagnostics.begin(),
                Diagnostic {
                    .severity = Diagnostic::Severity::Info,
                    .message = "stored build state was damaged — started from a full rebuild",
                });
        finalizeBuildResult(result, options, outDir, inv, stateDb, readGuard, suppressResetNotice);
        return result;
    }

    class SystemBuildAttempts final : public build::IBuildAttempts {
    public:
        EngineChoice chooseEngine(const BuildOptions& options) override
        {
            return maketex::chooseEngine(options);
        }

        BuildResult attempt(const BuildOptions& options,
            EngineKind engine,
            bool suppressResetNotice) override
        {
            return buildWith(options, engine, suppressResetNotice);
        }

        std::optional<EngineKind> rememberedEngine(const BuildOptions& options) override
        {
            return build::loadDetectedEngine(options);
        }

        void rememberEngine(const BuildOptions& options, EngineKind engine) override
        {
            build::saveDetectedEngine(options, engine);
        }

        void discardPartialAux(const BuildOptions& options) override
        {
            std::error_code ec;
            fs::remove(options.resolvedOutputDir() / (jobNameFor(options) + ".aux"), ec);
        }
    };

} // namespace

std::string jobNameFor(const BuildOptions& options)
{
    if (options.jobName && !options.jobName->empty())
        return *options.jobName;
    return build::splitJobName(options.engineArguments)
        .second.value_or(options.texFile.stem().string());
}

std::vector<fs::path> publishedArtifactPaths(const BuildOptions& options)
{
    if (!options.usesDefaultOutputDir())
        return { };
    auto texDir = options.texFile.parent_path();
    auto job = jobNameFor(options);
    return { texDir / (job + ".pdf"), texDir / (job + ".synctex.gz") };
}

EngineChoice chooseEngine(const BuildOptions& options)
{
    if (options.engine)
        return { .kind = *options.engine, .reason = "" };
    return detectEngine(options.texFile, options.projectRoot);
}

BuildResult runBuild(const BuildOptions& options)
{
    if (options.projectRoot) {
        auto problem = build::checkContainment(
            *options.projectRoot, options.texFile, options.resolvedOutputDir());
        if (problem) {
            BuildResult refused;
            refused.success = false;
            refused.lastError = *problem;
            refused.diagnostics.push_back(Diagnostic {
                .severity = Diagnostic::Severity::Error,
                .message = *problem,
            });
            return refused;
        }
    }

    SystemBuildAttempts attempts;
    if (options.inheritEnvironment && !options.maxProcessOutputBytes)
        return build::runBuild(options, attempts);

    // Every launch site builds its own spec; applying the policy here keeps
    // them all covered, the runner a caller supplied included.
    std::atomic<bool> truncated { false }; // tools run on parallel threads
    auto policed = options;
    policed.processRunner = [inner = options.processRunner,
                                inherit = options.inheritEnvironment,
                                maxOutput = options.maxProcessOutputBytes,
                                &truncated](const ProcessLaunchSpec& spec) {
        auto applied = spec;
        applied.inheritEnvironment = applied.inheritEnvironment && inherit;
        if (maxOutput)
            applied.limits.maxOutputBytes = maxOutput;
        auto result = inner ? inner(applied) : runSystemProcess(applied);
        if (result.outputTruncated)
            truncated = true;
        return result;
    };
    auto result = build::runBuild(policed, attempts);
    result.outputTruncated = truncated;
    return result;
}

} // namespace maketex

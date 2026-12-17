#include "maketex/build/BuildFileSets.h"

#include "maketex/Build.h"
#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/ToolContext.h"
#include "maketex/ToolFactory.h"
#include "maketex/build/Environment.h"
#include "maketex/build/JobName.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/LogParser.h"
#include "maketex/tools/ScheduledTools.h"

#include <algorithm>
#include <memory>
#include <ranges>
#include <string>
#include <system_error>
#include <unordered_set>

namespace fs = std::filesystem;

namespace maketex::build {

bool isUnderRoot(const fs::path& p, const fs::path& root)
{
    auto [a, b] = std::ranges::mismatch(root, p);
    return a == root.end();
}

std::vector<fs::path> sourcesFromFls(const FlsRecord& record)
{
    std::unordered_set<std::string> outputPaths;
    for (const auto& p : record.outputs)
        outputPaths.insert(p.string());

    std::vector<fs::path> sources;
    std::unordered_set<std::string> seenSources;
    for (const auto& p : record.inputs) {
        if (!outputPaths.contains(p.string()) && seenSources.insert(p.string()).second)
            sources.push_back(p);
    }
    return sources;
}

} // namespace maketex::build

namespace maketex {

namespace {

    fs::path safeCanonical(const fs::path& p)
    {
        std::error_code ec;
        auto c = fs::weakly_canonical(p, ec);
        return ec ? p.lexically_normal() : c;
    }

    void appendPreambleFlsSources(const EngineInvocation& inv,
        const FlsParser& flsParser,
        const fs::path& outDirCanonical,
        const std::unordered_set<std::string>& outputPaths,
        std::unordered_set<std::string>& seenSources,
        std::vector<fs::path>& sources)
    {
        // When a precompiled preamble format was used, local files loaded inside
        // the preamble (e.g. shared/preamble.tex, custom.cls) are recorded in
        // `<job>-preamble.fls` rather than `<job>.fls`. Include them as sources so
        // `maketex watch` rebuilds when preamble files change.
        if (auto fmtFls = inv.outputDir / (inv.resolvedJobName() + "-preamble.fls");
            fs::exists(fmtFls)) {
            if (auto fmtRec = flsParser.parse(fmtFls)) {
                for (const auto& p : fmtRec->inputs) {
                    auto canon = safeCanonical(p);
                    if (outputPaths.contains(canon.string())
                        || build::isUnderRoot(canon, outDirCanonical))
                        continue;
                    if (seenSources.insert(canon.string()).second)
                        sources.push_back(std::move(canon));
                }
            }
        }
    }

    // Adds the files the tools read to sources, and to generated the files of
    // makeindex runs: the .fls names only the .idx the engine wrote.
    void appendToolFiles(const BuildOptions& options,
        const ReadGuard& guard,
        const EngineInvocation& inv,
        const FlsRecord& record,
        const fs::path& outDirCanonical,
        const std::vector<fs::path>& systemRootsCanonical,
        const std::unordered_set<std::string>& outputPaths,
        std::unordered_set<std::string>& seenSources,
        std::vector<fs::path>& sources,
        std::vector<fs::path>& generated)
    {
        auto logFile = inv.jobFile(".log");
        auto auxFile = inv.jobFile(".aux");
        ToolContext ctx(
            inv,
            [logFile, guard] { return LogParser { guard }.parse(logFile).value_or(LogRecord { }); },
            [auxFile, guard] {
                std::error_code ec;
                if (!fs::exists(auxFile, ec))
                    return AuxRecord { };
                return AuxParser { guard }.parse(auxFile).value_or(AuxRecord { });
            },
            [record] { return record; },
            { },
            guard);

        std::vector<std::unique_ptr<ITool>> owned;
        std::vector<ITool*> roster;
        for (ToolKind kind : options.tools) {
            owned.push_back(createTool(kind));
            roster.push_back(owned.back().get());
        }
        const auto scheduled = scheduleTools(roster, ctx);
        for (const auto* tool : scheduled.tools) {
            if (!tool->applies(ctx))
                continue;
            if (tool->invokerKind() == InvokerKind::Makeindex) {
                for (const auto& output : tool->outputs(ctx)) {
                    generated.push_back(output);
                    // The transcript takes either name (see MakeindexTool).
                    generated.push_back(fs::path(output).replace_extension(".ilg"));
                    generated.push_back(fs::path(output) += ".ilg");
                }
            }
            for (const auto& input : tool->inputs(ctx)) {
                if (input.content.has_value())
                    continue;
                std::error_code ec;
                if (!fs::is_regular_file(input.path, ec))
                    continue;
                auto canon = safeCanonical(input.path);
                if (outputPaths.contains(canon.string())
                    || build::isUnderRoot(canon, outDirCanonical))
                    continue;
                bool inSystem = std::ranges::any_of(systemRootsCanonical,
                    [&](const fs::path& root) { return build::isUnderRoot(canon, root); });
                if (inSystem)
                    continue;
                if (seenSources.insert(canon.string()).second)
                    sources.push_back(std::move(canon));
            }
        }
    }

} // namespace

std::optional<BuildFileSets> scanBuildFiles(const BuildOptions& options)
{
    auto flagJobName = build::splitJobName(options.engineArguments).second;
    EngineInvocation inv {
        .texFile = options.texFile,
        .outputDir = options.resolvedOutputDir(),
        .jobName = options.jobName ? options.jobName : flagJobName,
        .extraEnv = build::searchPathEnv(options),
    };
    fs::path flsPath = inv.jobFile(".fls");
    auto systemRoots = texSystemRootsFor(options);
    auto guard = readGuardFor(options, systemRoots);
    auto flsParser = projectFlsParser(options.texFile.parent_path(), systemRoots, guard);

    auto record = flsParser.parse(flsPath);
    if (!record)
        return std::nullopt;

    std::unordered_set<std::string> outputPaths;
    for (const auto& p : record->outputs)
        outputPaths.insert(p.string());

    BuildFileSets sets;
    sets.sources = build::sourcesFromFls(*record);
    std::unordered_set<std::string> seenSources;
    for (const auto& p : sets.sources)
        seenSources.insert(p.string());

    const fs::path outDirCanonical = safeCanonical(inv.outputDir);
    std::vector<fs::path> systemRootsCanonical;
    systemRootsCanonical.reserve(systemRoots.size());
    for (const auto& r : systemRoots)
        systemRootsCanonical.push_back(safeCanonical(r));

    appendPreambleFlsSources(
        inv, flsParser, outDirCanonical, outputPaths, seenSources, sets.sources);
    // Auxiliary tools read files the TeX engine never opens (.bib databases,
    // local .bst styles), so they are absent from the .fls. Include them as
    // sources so `maketex watch` rebuilds when a bibliography is edited.
    sets.generated = record->outputs;
    appendToolFiles(options, guard, inv, *record, outDirCanonical, systemRootsCanonical,
        outputPaths, seenSources, sets.sources, sets.generated);
    return sets;
}

} // namespace maketex

#include "maketex/build/BuildFileSets.h"

#include "maketex/Build.h"
#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/ToolContext.h"
#include "maketex/ToolFactory.h"
#include "maketex/build/BuildContext.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/LogParser.h"
#include "maketex/tools/ScheduledTools.h"

#include <algorithm>
#include <memory>
#include <ranges>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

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

    // Collects a build's files from what its last run left behind.
    class FileSetScan {
    public:
        FileSetScan(const build::BuildContext& context, const FlsParser& parser, const FlsRecord& record)
            : m_context(context)
            , m_inv(context.invocation())
            , m_parser(parser)
            , m_record(record)
            , m_outDir(safeCanonical(context.outDir))
        {
            for (const auto& root : context.systemRoots)
                m_systemRoots.push_back(safeCanonical(root));
            for (const auto& output : record.outputs)
                m_written.insert(output.string());
            m_sets.sources = build::sourcesFromFls(record);
            for (const auto& source : m_sets.sources)
                m_seen.insert(source.string());
            m_sets.generated = record.outputs;
        }

        BuildFileSets run()
        {
            addPreambleSources();
            // Auxiliary tools read files the TeX engine never opens (.bib
            // databases, local .bst styles), so they are absent from the
            // .fls. Include them as sources so `maketex watch` rebuilds when
            // a bibliography is edited.
            addToolFiles();
            return std::move(m_sets);
        }

    private:
        // Adds a file the build read, unless it wrote it as well.
        void addSource(const fs::path& path)
        {
            auto canon = safeCanonical(path);
            if (m_written.contains(canon.string()) || build::isUnderRoot(canon, m_outDir))
                return;
            if (m_seen.insert(canon.string()).second)
                m_sets.sources.push_back(std::move(canon));
        }

        // When a precompiled preamble format was used, local files loaded inside
        // the preamble (e.g. shared/preamble.tex, custom.cls) are recorded in
        // `<job>-preamble.fls` rather than `<job>.fls`. Include them as sources so
        // `maketex watch` rebuilds when preamble files change.
        void addPreambleSources()
        {
            const auto fls = m_inv.jobFile("-preamble.fls");
            std::error_code ec;
            if (!fs::exists(fls, ec))
                return;
            if (auto record = m_parser.parse(fls))
                std::ranges::for_each(record->inputs, [this](const fs::path& path) { addSource(path); });
        }

        // Adds the files the tools read to the sources, and to the generated
        // files those of makeindex runs: the .fls names only the .idx the
        // engine wrote.
        void addToolFiles()
        {
            const auto& guard = m_context.readGuard;
            ToolContext ctx(
                m_inv,
                [this, &guard] { return LogParser { guard }.parse(m_inv.jobFile(".log")).value_or(LogRecord { }); },
                [this, &guard] {
                    const auto aux = m_inv.jobFile(".aux");
                    std::error_code ec;
                    if (!fs::exists(aux, ec))
                        return AuxRecord { };
                    return AuxParser { guard }.parse(aux).value_or(AuxRecord { });
                },
                [this] { return m_record; },
                m_context.options.processRunner,
                guard);

            std::vector<std::unique_ptr<ITool>> owned;
            std::vector<ITool*> roster;
            for (ToolKind kind : m_context.options.tools) {
                owned.push_back(createTool(kind));
                roster.push_back(owned.back().get());
            }
            const auto scheduled = scheduleTools(roster, ctx);
            for (const auto* tool : scheduled.tools) {
                if (!tool->applies(ctx))
                    continue;
                if (tool->invokerKind() == InvokerKind::Makeindex)
                    addIndexFiles(tool->outputs(ctx));
                for (const auto& input : tool->inputs(ctx)) {
                    std::error_code ec;
                    if (!input.content && fs::is_regular_file(input.path, ec) && !inTexSystem(input.path))
                        addSource(input.path);
                }
            }
        }

        void addIndexFiles(const std::vector<fs::path>& outputs)
        {
            for (const auto& output : outputs) {
                m_sets.generated.push_back(output);
                // The transcript takes either name (see MakeindexTool).
                m_sets.generated.push_back(fs::path(output).replace_extension(".ilg"));
                m_sets.generated.push_back(fs::path(output) += ".ilg");
            }
        }

        bool inTexSystem(const fs::path& path) const
        {
            const auto canon = safeCanonical(path);
            return std::ranges::any_of(m_systemRoots,
                [&](const fs::path& root) { return build::isUnderRoot(canon, root); });
        }

        const build::BuildContext& m_context;
        EngineInvocation m_inv;
        const FlsParser& m_parser;
        const FlsRecord& m_record;
        fs::path m_outDir;
        std::vector<fs::path> m_systemRoots;
        std::unordered_set<std::string> m_written; // by the engine
        std::unordered_set<std::string> m_seen; // the sources so far
        BuildFileSets m_sets;
    };

} // namespace

std::optional<BuildFileSets> scanBuildFiles(const BuildOptions& options)
{
    // The tools' hooks run kpsewhich: as in the build, through the caller's
    // runner and under its limits.
    auto policed = options;
    policed.processRunner = build::runnerFor(options);
    const auto context = build::makeBuildContext(policed, options.engine.value_or(EngineKind::PdfLaTeX));
    const auto parser = projectFlsParser(context.sourceDir(), context.systemRoots, context.readGuard);
    const auto record = parser.parse(context.invocation().jobFile(".fls"));
    if (!record)
        return std::nullopt;
    return FileSetScan(context, parser, *record).run();
}

} // namespace maketex

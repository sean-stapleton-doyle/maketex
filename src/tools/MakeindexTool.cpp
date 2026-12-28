#include "maketex/tools/MakeindexTool.h"

#include "maketex/EngineInvocation.h"
#include "maketex/parsers/FlsParser.h"
#include "maketex/parsers/IndexDeclarations.h"
#include "maketex/parsers/TexSource.h"
#include "maketex/tools/InputLocator.h"

#include <algorithm>
#include <array>
#include <system_error>
#include <utility>

namespace maketex {

namespace fs = std::filesystem;

namespace {

    bool isTexSource(const fs::path& file)
    {
        constexpr std::array<std::string_view, 4> kExtensions { ".tex", ".ltx", ".sty", ".cls" };
        return std::ranges::contains(kExtensions, file.extension().string());
    }

    // The indexes declared in the files of the project that the pass read.
    std::vector<IndexDeclaration> declaredIndexes(const ToolContext& ctx)
    {
        const auto job = ctx.inv().resolvedJobName();
        std::vector<IndexDeclaration> declared;
        auto collect = [&](const fs::path& file) {
            std::ranges::move(parseIndexDeclarations(readTexSource(file, ctx.readGuard()), job),
                std::back_inserter(declared));
        };
        const auto root = fs::weakly_canonical(ctx.inv().texFile);
        collect(root);
        for (const auto& file : ctx.fls().inputs)
            if (file != root && isTexSource(file))
                collect(file);
        return declared;
    }

    void addStyle(MakeindexTool::Index& index, const std::string& style, const ToolContext& ctx)
    {
        if (style.empty())
            return;
        auto local = locateToolInput(style, ".ist", ctx.inv(), std::nullopt);
        if (local) {
            // Absolute, because makeindex runs in the output directory.
            if (!ctx.readGuard().allows(*local))
                return;
            index.styleFile = *local;
            index.style = local->string();
            return;
        }
        // Not the document's own, so one from the TeX tree, by name only.
        if (!fs::path(style).has_parent_path())
            index.style = style;
    }

} // namespace

MakeindexTool::MakeindexTool(Index index)
    : m_index(std::move(index))
{
}

bool MakeindexTool::renamesOutput() const
{
    return !m_index.input.empty()
        && fs::path(m_index.input).replace_extension(".ind") != fs::path(m_index.output);
}

std::vector<std::string> MakeindexTool::buildArgs(const ToolInvocation& inv) const
{
    std::vector<std::string> args { "makeindex" };
    args.insert(args.end(), m_index.flags.begin(), m_index.flags.end());
    if (!m_index.style.empty())
        args.insert(args.end(), { "-s", m_index.style });
    if (m_index.input.empty()) {
        args.push_back(inv.jobName);
        return args;
    }
    // Named in full: the index package gives every index of a document the
    // same stem, so their default outputs and transcripts would collide.
    if (renamesOutput())
        args.insert(args.end(), { "-o", m_index.output, "-t", m_index.output + ".ilg" });
    args.push_back(m_index.input);
    return args;
}

std::vector<std::unique_ptr<ITool>> MakeindexTool::runs(const ToolContext& ctx) const
{
    const auto outputDir = fs::weakly_canonical(ctx.inv().outputDir);
    std::vector<std::string> written; // relative to outputDir
    for (const auto& file : ctx.fls().outputs) {
        auto name = file.lexically_relative(outputDir).generic_string();
        // makeindex would take a name starting with "-" for an option.
        if (!name.empty() && !name.starts_with("..") && !name.starts_with('-'))
            written.push_back(std::move(name));
    }
    if (std::ranges::none_of(written, [](const auto& name) { return name.ends_with(".idx"); }))
        return { };

    const auto declared = declaredIndexes(ctx);
    const auto jobIndex = ctx.inv().resolvedJobName() + ".idx";
    std::vector<std::unique_ptr<ITool>> runs;
    for (const auto& input : written) {
        auto decl = std::ranges::find(declared, input, &IndexDeclaration::input);
        const bool isDeclared = decl != declared.end();
        if (!isDeclared && !input.ends_with(".idx"))
            continue;

        const auto usualOutput = fs::path(input).replace_extension(".ind").generic_string();
        Index index { .name = "makeindex" };
        if (input != jobIndex)
            index.name += " " + (input.ends_with(".idx") ? input.substr(0, input.size() - 4) : input);
        if (input != jobIndex || (isDeclared && decl->output != usualOutput)) {
            index.input = input;
            index.output = isDeclared ? decl->output : usualOutput;
        }
        if (isDeclared) {
            index.flags = decl->flags;
            addStyle(index, decl->style, ctx);
        }
        runs.push_back(std::make_unique<MakeindexTool>(std::move(index)));
    }
    return runs;
}

bool MakeindexTool::applies(const ToolContext& ctx) const
{
    const auto& inv = ctx.inv();
    return ctx.wrote(m_index.input.empty() ? inv.jobFile(".idx") : inv.outputDir / m_index.input);
}

std::vector<ToolInput> MakeindexTool::inputs(const ToolContext& ctx) const
{
    const auto& inv = ctx.inv();
    std::vector<ToolInput> inputs;
    auto index = m_index.input.empty() ? inv.jobFile(".idx") : inv.outputDir / m_index.input;
    std::error_code ec;
    if (fs::exists(index, ec))
        inputs.push_back({ .path = std::move(index) });
    if (!m_index.styleFile.empty())
        inputs.push_back({ .path = m_index.styleFile });
    // Changed options change the index even when its entries do not.
    if (!m_index.flags.empty() || !m_index.style.empty()) {
        std::string options = m_index.style;
        for (const auto& flag : m_index.flags)
            options += '\n' + flag;
        auto key = inv.outputDir / (m_index.input.empty() ? inv.resolvedJobName() : m_index.input);
        key += "#makeindex-options";
        inputs.push_back({ .path = std::move(key), .content = std::move(options) });
    }
    return inputs;
}

std::vector<fs::path> MakeindexTool::outputs(const ToolContext& ctx) const
{
    const auto& inv = ctx.inv();
    return { m_index.output.empty() ? inv.jobFile(".ind") : inv.outputDir / m_index.output };
}

fs::path MakeindexTool::transcript(const ToolContext& ctx) const
{
    const auto& inv = ctx.inv();
    if (m_index.input.empty())
        return inv.jobFile(".ilg");
    if (renamesOutput())
        return inv.outputDir / (m_index.output + ".ilg");
    return (inv.outputDir / m_index.input).replace_extension(".ilg");
}

} // namespace maketex

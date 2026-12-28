#include "maketex/tools/HashTriggeredTool.h"

#include "maketex/EngineInvocation.h"

#include <filesystem>
#include <utility>

namespace maketex {

namespace fs = std::filesystem;

HashTriggeredTool::HashTriggeredTool(ToolRecipe recipe)
    : m_recipe(std::move(recipe))
{
}

namespace {

    void replaceAll(std::string& text, std::string_view from, std::string_view to)
    {
        if (from.empty())
            return;
        for (size_t pos = text.find(from); pos != std::string::npos;
            pos = text.find(from, pos + to.size())) {
            text.replace(pos, from.size(), to);
        }
    }

} // namespace

std::vector<std::string> HashTriggeredTool::buildArgs(const ToolInvocation& inv) const
{
    const std::string outDir = inv.outputDir.string();
    const std::string sourceDir = inv.sourceDir.empty()
        ? inv.workingDir.string()
        : inv.sourceDir.string();
    auto argv = m_recipe.argv;
    for (auto& a : argv) {
        replaceAll(a, "$job", inv.jobName);
        replaceAll(a, "$outdir", outDir);
        replaceAll(a, "$sourcedir", sourceDir);
    }
    return argv;
}

bool HashTriggeredTool::applies(const ToolContext& ctx) const
{
    for (const auto& ext : m_recipe.triggerExtensions)
        if (ctx.wrote(ctx.inv().jobFile(ext)))
            return true;
    return false;
}

std::vector<ToolInput> HashTriggeredTool::inputs(const ToolContext& ctx) const
{
    std::vector<ToolInput> inputs;
    for (const auto& ext : m_recipe.triggerExtensions) {
        auto trigger = ctx.inv().jobFile(ext);
        if (fs::exists(trigger))
            inputs.push_back({ .path = std::move(trigger) });
    }
    return inputs;
}

std::vector<fs::path> HashTriggeredTool::outputs(const ToolContext& ctx) const
{
    std::vector<fs::path> outputs;
    outputs.reserve(m_recipe.outputExtensions.size());
    for (const auto& ext : m_recipe.outputExtensions)
        outputs.push_back(ctx.inv().jobFile(ext));
    return outputs;
}

fs::path HashTriggeredTool::transcript(const ToolContext& ctx) const
{
    return m_recipe.transcriptExtension.empty() ? fs::path { } : ctx.inv().jobFile(m_recipe.transcriptExtension);
}

} // namespace maketex

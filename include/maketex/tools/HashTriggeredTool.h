#pragma once

#include "maketex/ITool.h"
#include "maketex/tools/ToolRecipe.h"

#include <string>
#include <vector>

namespace maketex {

// An auxiliary tool that turns engine-written trigger files into files the
// engine reads back: nomencl (.nlo → .nls), pythontex (.pytxcode → …), or a
// [[tool]] rule from the configuration.
//
// Applies when the latest engine pass wrote any trigger
// (<outputDir>/<jobName><ext>). Its inputs are the trigger files, so it
// reruns exactly when their content changes. Use "$job" as a placeholder in
// argv — it is replaced with the job name when buildArgs() is called.
class HashTriggeredTool final : public ITool {
public:
    explicit HashTriggeredTool(ToolRecipe recipe);

    std::string_view name() const override { return m_recipe.name; }
    InvokerKind invokerKind() const override { return m_recipe.kind; }
    ToolWorkingDir workingDirPreference() const override { return m_recipe.workingDir; }
    std::vector<std::string> buildArgs(const ToolInvocation& inv) const override;

    bool applies(const ToolContext& ctx) const override;
    std::vector<ToolInput> inputs(const ToolContext& ctx) const override;
    std::vector<std::filesystem::path> outputs(const ToolContext& ctx) const override;
    std::filesystem::path transcript(const ToolContext& ctx) const override;

private:
    ToolRecipe m_recipe;
};

} // namespace maketex

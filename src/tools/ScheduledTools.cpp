#include "maketex/tools/ScheduledTools.h"

#include <utility>

namespace maketex {

ScheduledTools scheduleTools(std::span<ITool* const> roster, const ToolContext& ctx)
{
    ScheduledTools scheduled;
    for (auto* tool : roster) {
        auto runs = tool->runs(ctx);
        if (runs.empty())
            scheduled.tools.push_back(tool);
        for (auto& run : runs) {
            scheduled.tools.push_back(run.get());
            scheduled.runs.push_back(std::move(run));
        }
    }
    return scheduled;
}

} // namespace maketex

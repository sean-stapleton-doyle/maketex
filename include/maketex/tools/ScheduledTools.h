#pragma once

#include "maketex/ITool.h"

#include <memory>
#include <span>
#include <vector>

namespace maketex {

// The tools a pass calls for, with each tool that runs several times (see
// ITool::runs) replaced by its runs, in roster order.
struct ScheduledTools {
    std::vector<ITool*> tools;
    std::vector<std::unique_ptr<ITool>> runs; // owns the runs in tools
};
ScheduledTools scheduleTools(std::span<ITool* const> roster, const ToolContext& ctx);

} // namespace maketex

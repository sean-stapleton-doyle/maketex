#pragma once

#include "maketex/InvokerKind.h"

#include <string>
#include <vector>

namespace maketex {

// Which directory an auxiliary tool prefers as its working directory.
enum class ToolWorkingDir {
    Output, // outputDir (default; required by bibtex openout_any=p)
    Source, // the document's directory (so relative ../ paths resolve)
};

// Describes an auxiliary tool by the files it turns into others: a [[tool]]
// rule of the configuration, or a built-in one. See HashTriggeredTool.
struct ToolRecipe {
    std::string name;
    InvokerKind kind = InvokerKind::Makeindex;
    std::vector<std::string> argv;
    std::vector<std::string> triggerExtensions;
    // Output extensions the engine reads back; empty when the outputs
    // are not known (see ITool::outputs).
    std::vector<std::string> outputExtensions;
    ToolWorkingDir workingDir = ToolWorkingDir::Output;
    std::string transcriptExtension; // see ITool::transcript
};

} // namespace maketex

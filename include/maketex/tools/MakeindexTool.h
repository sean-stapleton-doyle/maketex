#pragma once

#include "maketex/ITool.h"

#include <string>
#include <vector>

namespace maketex {

// makeindex, once for each index the document makes.
//
// Built with no arguments it is the roster entry: the job's own index
// (<job>.idx → <job>.ind), whose runs() finds every index the latest pass
// wrote, with the options and file names its sources declare (see
// parseIndexDeclarations).
class MakeindexTool final : public ITool {
public:
    struct Index {
        std::string name; // how the run is labelled, e.g. "makeindex people"
        std::string input; // relative to the output directory
        std::string output; // likewise
        std::vector<std::string> flags;
        std::string style; // the -s argument; empty if none
        // The style file, when it is the document's own rather than one
        // from the TeX tree: editing it must rerun makeindex.
        std::filesystem::path styleFile;
    };

    MakeindexTool() = default;
    explicit MakeindexTool(Index index);

    std::string_view name() const override { return m_index.name; }
    InvokerKind invokerKind() const override { return InvokerKind::Makeindex; }
    std::vector<std::string> buildArgs(const ToolInvocation& inv) const override;
    std::vector<std::unique_ptr<ITool>> runs(const ToolContext& ctx) const override;

    bool applies(const ToolContext& ctx) const override;
    std::vector<ToolInput> inputs(const ToolContext& ctx) const override;
    std::vector<std::filesystem::path> outputs(const ToolContext& ctx) const override;
    std::filesystem::path transcript(const ToolContext& ctx) const override;

private:
    // Whether the output has another name than makeindex would give it.
    bool renamesOutput() const;

    // An empty input stands for the job's own index.
    Index m_index { .name = "makeindex" };
};

} // namespace maketex

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace maketex {

// How a document declares one index. The engine's .fls says which index
// files a pass wrote; only the declaration says what makeindex needs to turn
// one into the file the engine reads back.
struct IndexDeclaration {
    std::string input; // the file the engine writes, e.g. "people.idx"
    std::string output; // the file it reads back, e.g. "people.ind"
    // makeindex flags that change the index without naming a file (-c, -g,
    // -l, -r, -p <page>). Anything else in the document's options, such as
    // -o or -t, could make makeindex write elsewhere and is dropped.
    std::vector<std::string> flags;
    std::string style; // the -s argument as written; empty if none
};

// The indexes that source (TeX code without comments) declares for job:
// - imakeidx's \makeindex[name=people,options=-s people.ist];
// - the index package's \newindex{people}{pdx}{pnd}{People}.
// A plain \makeindex says nothing beyond the defaults and is not listed.
std::vector<IndexDeclaration> parseIndexDeclarations(
    std::string_view source, std::string_view job);

} // namespace maketex

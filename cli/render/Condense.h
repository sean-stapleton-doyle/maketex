#pragma once

#include "maketex/Diagnostic.h"

#include <cstddef>
#include <string>
#include <vector>

namespace maketex::cli {

// Diagnostics as a person reads them.
struct CondensedDiagnostics {
    std::vector<Diagnostic> shown;
    std::size_t hiddenBoxes = 0; // box warnings left out of shown
};

// Merges repeats of one diagnostic ("… (×3)") and keeps only the first few
// overfull and underfull boxes of each kind. Errors are never left out.
CondensedDiagnostics condense(const std::vector<Diagnostic>& diagnostics);

// "145 more box warnings (list them with -v)"; empty when none are hidden.
std::string hiddenBoxesNote(const CondensedDiagnostics& condensed);

// "1 warning", "150 warnings"; empty when there are none.
std::string warningCount(const std::vector<Diagnostic>& diagnostics);

} // namespace maketex::cli

#pragma once

#include "maketex/Diagnostic.h"
#include "maketex/InvokerKind.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace maketex::diagnostics {

struct LinePattern {
    std::string_view token;
    bool prefixMatch; // starts_with vs. contains
    Diagnostic::Severity severity;
    bool messageAfterToken; // message = rest of line after token, else whole line
};

std::vector<Diagnostic> extractByLinePatterns(
    std::string_view output, std::span<const LinePattern> patterns);

std::vector<Diagnostic> extractBibtex(std::string_view output);

// The entries a makeindex transcript (.ilg) says were rejected or doubtful,
// as warnings: makeindex itself succeeds. index is the text of the .idx it
// read, to quote the entries from; it may be empty.
std::vector<Diagnostic> extractMakeindexTranscript(std::string_view transcript, std::string_view index);

std::vector<Diagnostic> extractToolOutput(InvokerKind kind, const std::string& output);

} // namespace maketex::diagnostics

#pragma once

#include <string>
#include <string_view>

namespace maketex::diagnostics {

// What is known about a kind of LaTeX error: its category, and the next step
// to suggest (empty when there is none to give).
struct ErrorKind {
    std::string_view category;
    std::string_view hint;
};

// Looks a message up, as cleanErrorMessage leaves it; both fields are empty
// for a kind that is not known.
ErrorKind classifyError(std::string_view msg);

std::string categorizeError(std::string_view msg);
std::string categorizeWarning(std::string_view msg);

// Strips engine boilerplate from an error message: the "LaTeX Error: "
// prefix and a trailing period.
std::string cleanErrorMessage(std::string message);

// Extracts the line number from a "... on input line N." suffix, or -1.
int extractInputLine(std::string_view msg);

// Strips an " on input line N" suffix or a bare trailing period.
void stripInputLineSuffix(std::string& msg);

} // namespace maketex::diagnostics

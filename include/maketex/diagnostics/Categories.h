#pragma once

#include <array>
#include <string_view>

namespace maketex::diagnostics {

// Every Diagnostic::category maketex sets, one per line. Add new ones here
// and to docs/ci.md: `fail-on` and `ignore` warn about a name not listed.
inline constexpr auto kKnownCategories = std::to_array<std::string_view>({
    "cancelled",
    "class",
    "crash",
    "duplicate-label",
    "environment",
    "extra-brace",
    "font",
    "index-entry",
    "install",
    "invalid-utf8",
    "lua",
    "math-mode",
    "mismatched-environment",
    "misplaced-alignment",
    "missing-begin-document",
    "missing-end-document",
    "missing-file",
    "missing-font",
    "missing-glyph",
    "missing-output",
    "missing-tool",
    "no-output",
    "not-converged",
    "option-clash",
    "overfull-hbox",
    "overfull-vbox",
    "package",
    "pdftex",
    "publish",
    "runaway-argument",
    "shell-escape-required",
    "timeout",
    "undefined-citation",
    "undefined-environment",
    "undefined-macro",
    "undefined-reference",
    "underfull-hbox",
    "underfull-vbox",
    "unreadable-file",
    "unsupported-character",
    "unsupported-graphics",
    "version-mismatch",
});

} // namespace maketex::diagnostics

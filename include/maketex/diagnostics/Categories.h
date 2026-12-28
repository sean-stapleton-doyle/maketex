#pragma once

#include <array>
#include <string_view>

namespace maketex::diagnostics {

// Every Diagnostic::category maketex sets, one per line. Add new ones here
// and to docs/ci.md: `fail-on` and `ignore` warn about a name not listed.
inline constexpr auto kKnownCategories = std::to_array<std::string_view>({
    "cancelled",
    "class",
    "duplicate-label",
    "environment",
    "font",
    "install",
    "missing-file",
    "missing-font",
    "missing-glyph",
    "missing-tool",
    "no-output",
    "overfull-hbox",
    "overfull-vbox",
    "package",
    "pdftex",
    "publish",
    "shell-escape-required",
    "timeout",
    "undefined-citation",
    "undefined-macro",
    "undefined-reference",
    "underfull-hbox",
    "underfull-vbox",
});

} // namespace maketex::diagnostics

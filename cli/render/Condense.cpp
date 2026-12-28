#include "render/Condense.h"

#include <algorithm>
#include <format>
#include <map>
#include <tuple>

namespace maketex::cli {

namespace {

    constexpr std::size_t kBoxesShown = 5; // of each category

    bool isBoxWarning(const Diagnostic& d)
    {
        return d.severity != Diagnostic::Severity::Error
            && (d.category.starts_with("overfull-") || d.category.starts_with("underfull-"));
    }

} // namespace

CondensedDiagnostics condense(const std::vector<Diagnostic>& diagnostics)
{
    using Key = std::tuple<Diagnostic::Severity, std::string, int, std::string, std::string>;
    std::map<Key, std::size_t> indexOf; // into result.shown
    std::vector<int> repeats;
    std::map<std::string, std::size_t> boxes;

    CondensedDiagnostics result;
    for (const auto& d : diagnostics) {
        Key key { d.severity, d.file, d.line, d.message, d.hint };
        if (auto seen = indexOf.find(key); seen != indexOf.end()) {
            ++repeats[seen->second];
            continue;
        }
        if (isBoxWarning(d)) {
            auto& count = boxes[d.category];
            ++count;
            if (count > kBoxesShown) {
                ++result.hiddenBoxes;
                continue;
            }
        }
        indexOf.emplace(std::move(key), result.shown.size());
        result.shown.push_back(d);
        repeats.push_back(1);
    }
    for (std::size_t i = 0; i < repeats.size(); ++i)
        if (repeats[i] > 1)
            result.shown[i].message += std::format(" (×{})", repeats[i]);
    return result;
}

std::string hiddenBoxesNote(const CondensedDiagnostics& condensed)
{
    if (condensed.hiddenBoxes == 0)
        return { };
    return std::format("{} more box warning{} (list them with -v)",
        condensed.hiddenBoxes, condensed.hiddenBoxes == 1 ? "" : "s");
}

std::string warningCount(const std::vector<Diagnostic>& diagnostics)
{
    const auto count = std::ranges::count(
        diagnostics, Diagnostic::Severity::Warning, &Diagnostic::severity);
    if (count == 0)
        return { };
    return std::format("{} warning{}", count, count == 1 ? "" : "s");
}

} // namespace maketex::cli

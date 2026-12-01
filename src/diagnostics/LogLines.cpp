#include "maketex/diagnostics/LogLines.h"

#include <charconv>

namespace maketex::diagnostics {

std::vector<std::string> splitLines(std::string_view output)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < output.size()) {
        auto nl = output.find('\n', start);
        auto line = output.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        // Windows tools (bibtex.exe, biber, tlmgr) end lines with \r\n.
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        lines.emplace_back(line);
        if (nl == std::string_view::npos)
            break;
        start = nl + 1;
    }
    return lines;
}

std::optional<int> tryParseInt(std::string_view sv)
{
    int value = 0;
    const auto* first = sv.data();
    const auto* last = sv.data() + sv.size();
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc { } || ptr != last)
        return std::nullopt;
    return value;
}

std::string quotedName(std::string_view message)
{
    auto open = message.find('`');
    auto close = message.find('\'', open == std::string_view::npos ? 0 : open);
    if (open == std::string_view::npos || close == std::string_view::npos)
        return { };
    return std::string(message.substr(open + 1, close - open - 1));
}

} // namespace maketex::diagnostics

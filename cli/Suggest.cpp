#include "Suggest.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <vector>

namespace maketex::cli {

namespace {

    std::string lowercase(std::string_view s)
    {
        std::string out(s);
        std::ranges::transform(out, out.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    }

    // Edits that turn a into b, a swap of two neighbouring letters being one.
    std::size_t editDistance(std::string_view a, std::string_view b)
    {
        std::vector<std::size_t> beforePrevious;
        std::vector<std::size_t> previous(b.size() + 1);
        std::vector<std::size_t> current(b.size() + 1);
        for (std::size_t j = 0; j <= b.size(); ++j)
            previous[j] = j;
        for (std::size_t i = 1; i <= a.size(); ++i) {
            current[0] = i;
            for (std::size_t j = 1; j <= b.size(); ++j) {
                const std::size_t replaced = previous[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
                current[j] = std::min({ previous[j] + 1, current[j - 1] + 1, replaced });
                if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1])
                    current[j] = std::min(current[j], beforePrevious[j - 2] + 1);
            }
            beforePrevious = previous;
            previous = current;
        }
        return previous[b.size()];
    }

} // namespace

std::optional<std::string_view> closestMatch(
    std::string_view word, std::span<const std::string_view> candidates)
{
    // Two slips in a short word leave too little to recognise it by.
    if (word.size() < 3)
        return std::nullopt;
    std::size_t best = word.size() < 6 ? 1 : 2;
    const auto typed = lowercase(word);
    std::optional<std::string_view> match;
    for (auto candidate : candidates) {
        if (candidate == word)
            return std::nullopt;
        const auto distance = editDistance(typed, lowercase(candidate));
        if (distance < best || (distance == best && !match)) {
            best = distance;
            match = candidate;
        }
    }
    return match;
}

std::string didYouMean(std::string_view word, std::span<const std::string_view> candidates)
{
    auto match = closestMatch(word, candidates);
    return match ? std::format("; did you mean `{}`?", *match) : std::string { };
}

} // namespace maketex::cli

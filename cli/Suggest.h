#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace maketex::cli {

// The candidate word is most likely a typing slip of: one or two letters
// missing, added, wrong or swapped, upper and lower case being the same.
// nullopt when none is that close, or word is one of them.
std::optional<std::string_view> closestMatch(
    std::string_view word, std::span<const std::string_view> candidates);

// "; did you mean `x`?" for the closest candidate, or nothing.
std::string didYouMean(std::string_view word, std::span<const std::string_view> candidates);

} // namespace maketex::cli

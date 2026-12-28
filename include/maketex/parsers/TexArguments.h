#pragma once

#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Reading the arguments of TeX commands out of source whose comments are
// already removed (see TexSource.h).

namespace maketex {

// text without the white space around it.
std::string_view trimTex(std::string_view text);

// Takes a group delimited by open and close off the front of rest, after
// any white space. A close inside braces does not end it. Leaves rest alone
// and returns nullopt when there is no such group.
std::optional<std::string_view> takeGroup(std::string_view& rest, char open, char close);

// The items of a comma-separated list, trimmed, without the empty ones. A
// comma inside braces separates nothing.
std::vector<std::string_view> listItems(std::string_view list);

// The value of key in a key=value list, without the braces around it; empty
// for a key given without a value, nullopt for one that is not there.
std::optional<std::string_view> valueOf(std::string_view list, std::string_view key);

// Calls fn with the text following each use of command ("\usepackage").
template <typename Fn>
void forEachUse(std::string_view source, std::string_view command, Fn&& fn)
{
    for (auto pos = source.find(command); pos != std::string_view::npos;
        pos = source.find(command, pos)) {
        pos += command.size();
        // \newindex must not match \newindexstyle.
        if (pos < source.size() && std::isalpha(static_cast<unsigned char>(source[pos])))
            continue;
        fn(source.substr(pos));
    }
}

// The {...} argument of each use of command, after an optional [...] one:
// "a,b" for \usepackage[x]{a,b}.
std::vector<std::string> argumentsOf(std::string_view source, std::string_view command);

} // namespace maketex

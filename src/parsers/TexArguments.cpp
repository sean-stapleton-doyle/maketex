#include "maketex/parsers/TexArguments.h"

#include <algorithm>

namespace maketex {

namespace {

    bool isSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

} // namespace

std::string_view trimTex(std::string_view text)
{
    while (!text.empty() && isSpace(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back()))
        text.remove_suffix(1);
    return text;
}

std::optional<std::string_view> takeGroup(std::string_view& rest, char open, char close)
{
    auto text = rest;
    while (!text.empty() && isSpace(text.front()))
        text.remove_prefix(1);
    if (!text.starts_with(open))
        return std::nullopt;
    int depth = 0;
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (depth == 0 && text[i] == close) {
            rest = text.substr(i + 1);
            return text.substr(1, i - 1);
        }
        if (text[i] == '{')
            ++depth;
        else if (text[i] == '}' && depth > 0)
            --depth;
    }
    return std::nullopt;
}

std::vector<std::string_view> listItems(std::string_view list)
{
    std::vector<std::string_view> items;
    while (!list.empty()) {
        int depth = 0;
        std::size_t end = 0;
        for (; end < list.size() && (depth > 0 || list[end] != ','); ++end) {
            if (list[end] == '{')
                ++depth;
            else if (list[end] == '}' && depth > 0)
                --depth;
        }
        if (auto item = trimTex(list.substr(0, end)); !item.empty())
            items.push_back(item);
        list.remove_prefix(std::min(end + 1, list.size()));
    }
    return items;
}

std::optional<std::string_view> valueOf(std::string_view list, std::string_view key)
{
    for (auto item : listItems(list)) {
        const auto equals = item.find('=');
        if (trimTex(item.substr(0, equals)) != key)
            continue;
        if (equals == std::string_view::npos)
            return std::string_view { };
        auto value = trimTex(item.substr(equals + 1));
        if (value.size() >= 2 && value.front() == '{' && value.back() == '}')
            value = trimTex(value.substr(1, value.size() - 2));
        return value;
    }
    return std::nullopt;
}

std::vector<std::string> argumentsOf(std::string_view source, std::string_view command)
{
    std::vector<std::string> arguments;
    forEachUse(source, command, [&](std::string_view rest) {
        takeGroup(rest, '[', ']');
        if (auto argument = takeGroup(rest, '{', '}'))
            arguments.emplace_back(*argument);
    });
    return arguments;
}

} // namespace maketex

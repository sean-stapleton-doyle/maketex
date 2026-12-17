#include "maketex/parsers/IndexDeclarations.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <utility>

namespace maketex {

namespace {

    bool isSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

    std::string_view trim(std::string_view s)
    {
        while (!s.empty() && isSpace(s.front()))
            s.remove_prefix(1);
        while (!s.empty() && isSpace(s.back()))
            s.remove_suffix(1);
        return s;
    }

    // Takes a group delimited by open and close off the front of rest,
    // after any white space. A close inside braces does not end it.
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

    // Calls fn with the text following each use of command in source.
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

    std::string expandJobName(std::string_view text, std::string_view job)
    {
        constexpr std::string_view kJobName = "\\jobname";
        std::string out(trim(text));
        for (auto pos = out.find(kJobName); pos != std::string::npos;
            pos = out.find(kJobName, pos + job.size()))
            out.replace(pos, kJobName.size(), job);
        return out;
    }

    // The value of key in a key=value list, without the braces around it.
    std::optional<std::string_view> valueOf(std::string_view list, std::string_view key)
    {
        while (!list.empty()) {
            int depth = 0;
            std::size_t end = 0;
            for (; end < list.size() && (depth > 0 || list[end] != ','); ++end) {
                if (list[end] == '{')
                    ++depth;
                else if (list[end] == '}' && depth > 0)
                    --depth;
            }
            auto item = list.substr(0, end);
            list.remove_prefix(std::min(end + 1, list.size()));

            auto equals = item.find('=');
            if (equals == std::string_view::npos || trim(item.substr(0, equals)) != key)
                continue;
            auto value = trim(item.substr(equals + 1));
            if (value.size() >= 2 && value.front() == '{' && value.back() == '}')
                value = trim(value.substr(1, value.size() - 2));
            return value;
        }
        return std::nullopt;
    }

    // Splits a command line at white space, keeping quoted text together.
    std::vector<std::string> splitWords(std::string_view text)
    {
        std::vector<std::string> words;
        std::string word;
        bool inWord = false;
        char quote = '\0';
        for (char c : text) {
            if (quote != '\0' ? c == quote : c == '"' || c == '\'') {
                quote = quote != '\0' ? '\0' : c;
                inWord = true;
            } else if (quote == '\0' && isSpace(c)) {
                if (inWord)
                    words.push_back(std::exchange(word, { }));
                inWord = false;
            } else {
                word += c;
                inWord = true;
            }
        }
        if (inWord)
            words.push_back(std::move(word));
        return words;
    }

    void readOptions(std::string_view options, IndexDeclaration& decl)
    {
        const auto words = splitWords(options);
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto& word = words[i];
            if (word.size() < 2 || word.front() != '-')
                continue;
            const auto letters = std::string_view(word).substr(1);
            if (letters.find_first_not_of("cglr") == std::string_view::npos) {
                decl.flags.push_back(word);
                continue;
            }
            // The rest take an argument: -s, -p, -o and -t.
            if (letters.size() != 1 || i + 1 == words.size())
                continue;
            const auto& argument = words[++i];
            if (letters == "s")
                decl.style = argument;
            else if (letters == "p")
                decl.flags.insert(decl.flags.end(), { word, argument });
        }
    }

} // namespace

std::vector<IndexDeclaration> parseIndexDeclarations(
    std::string_view source, std::string_view job)
{
    std::vector<IndexDeclaration> declarations;

    forEachUse(source, "\\makeindex", [&](std::string_view rest) {
        auto keys = takeGroup(rest, '[', ']');
        if (!keys)
            return;
        auto name = expandJobName(valueOf(*keys, "name").value_or(job), job);
        IndexDeclaration decl { .input = name + ".idx", .output = name + ".ind" };
        readOptions(valueOf(*keys, "options").value_or(""), decl);
        declarations.push_back(std::move(decl));
    });

    forEachUse(source, "\\newindex", [&](std::string_view rest) {
        auto tag = takeGroup(rest, '{', '}');
        auto written = tag ? takeGroup(rest, '{', '}') : std::nullopt;
        auto readBack = written ? takeGroup(rest, '{', '}') : std::nullopt;
        if (!readBack || trim(*written).empty() || trim(*readBack).empty())
            return;
        auto file = [&](std::string_view extension) {
            return std::string(job) + "." + std::string(trim(extension));
        };
        declarations.push_back({ .input = file(*written), .output = file(*readBack) });
    });
    return declarations;
}

} // namespace maketex

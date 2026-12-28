#include "maketex/parsers/IndexDeclarations.h"

#include "maketex/parsers/TexArguments.h"

#include <cctype>
#include <optional>
#include <utility>

namespace maketex {

namespace {

    bool isSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

    std::string expandJobName(std::string_view text, std::string_view job)
    {
        constexpr std::string_view kJobName = "\\jobname";
        std::string out(trimTex(text));
        for (auto pos = out.find(kJobName); pos != std::string::npos;
            pos = out.find(kJobName, pos + job.size()))
            out.replace(pos, kJobName.size(), job);
        return out;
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
        auto name = expandJobName(valueOf(*keys, "name").value_or(""), job);
        if (name.empty())
            name = job;
        IndexDeclaration decl { .input = name + ".idx", .output = name + ".ind" };
        readOptions(valueOf(*keys, "options").value_or(""), decl);
        declarations.push_back(std::move(decl));
    });

    forEachUse(source, "\\newindex", [&](std::string_view rest) {
        auto tag = takeGroup(rest, '{', '}');
        auto written = tag ? takeGroup(rest, '{', '}') : std::nullopt;
        auto readBack = written ? takeGroup(rest, '{', '}') : std::nullopt;
        if (!readBack || trimTex(*written).empty() || trimTex(*readBack).empty())
            return;
        auto file = [&](std::string_view extension) {
            return std::string(job) + "." + std::string(trimTex(extension));
        };
        declarations.push_back({ .input = file(*written), .output = file(*readBack) });
    });
    return declarations;
}

} // namespace maketex

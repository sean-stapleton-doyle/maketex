#include "maketex/diagnostics/Categorize.h"

#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace maketex::diagnostics {

namespace {

    // Matches a message that starts with `start` and contains both others;
    // an empty pattern matches anything.
    struct ErrorRow {
        std::string_view start;
        std::string_view first;
        std::string_view second;
        ErrorKind kind;
    };

    constexpr ErrorKind kMissingFont { "missing-font", "" };
    constexpr ErrorKind kShellEscape { "shell-escape-required",
        "rebuild with --shell-escape (or set `shell-escape = true` in maketex.toml) — this lets "
        "the document run programs, so only for documents you trust" };
    constexpr ErrorKind kPackage { "package", "" };
    constexpr ErrorKind kRunaway { "runaway-argument",
        "a { or an environment such as verbatim is probably never closed" };
    constexpr ErrorKind kExtraBrace { "extra-brace", "remove the extra }, or add the { it should close" };
    constexpr ErrorKind kMisplacedAlignment { "misplaced-alignment",
        "& separates columns only inside a table or an alignment; write \\& for a literal ampersand" };
    constexpr ErrorKind kInvalidUtf8 { "invalid-utf8",
        "the file is not saved as UTF-8: convert it in your editor, or with pdflatex name its "
        "encoding, as in \\usepackage[latin1]{inputenc}" };

    // The first row that matches wins, so the narrow ones come first.
    constexpr auto kErrorRows = std::to_array<ErrorRow>({
        { "Undefined control sequence", "", "",
            { "undefined-macro", "check the spelling, or load the package that defines it" } },
        { "", "font", "cannot be found", kMissingFont },
        { "", "font", "cannot be loaded", kMissingFont },
        { "", "font", "not loadable", kMissingFont },
        { "", "Font", "cannot be found", kMissingFont },
        { "", "Font", "cannot be loaded", kMissingFont },
        { "", "Font", "not loadable", kMissingFont },
        { "File `", "not found", "", { "missing-file", "" } },
        { "I can't find file", "", "", { "missing-file", "" } },
        { "", "-shell-escape", "", kShellEscape },
        { "", "shell escape", "", kShellEscape },
        { "", "\\write18", "", kShellEscape },
        { "Fatal Package fontspec Error: ", "requires either XeTeX or", "",
            { "package", "build with --engine lualatex or --engine xelatex" } },
        { "Package ", "", "", kPackage },
        { "Fatal Package ", "", "", kPackage },
        { "Critical Package ", "", "", kPackage },
        { "Class ", " Error: ", "", { "class", "" } },
        { "File ended while scanning use of", "", "", kRunaway },
        { "Paragraph ended before ", " was complete", "", kRunaway },
        { "Unicode character ", "not set up for use with LaTeX", "",
            { "unsupported-character",
                "build with --engine lualatex or --engine xelatex and a font that has this "
                "character, or define it with \\DeclareUnicodeCharacter" } },
        { "Invalid UTF-8 byte sequence", "", "", kInvalidUtf8 },
        { "String contains an invalid utf-8 sequence", "", "", kInvalidUtf8 },
        { "Missing $ inserted", "", "",
            { "math-mode",
                "_ and ^ and math commands work only in math mode: write $...$ around the "
                "formula, or \\_ for a literal underscore" } },
        { "Misplaced alignment tab character &", "", "", kMisplacedAlignment },
        { "Extra alignment tab has been changed to \\cr", "", "",
            { "misplaced-alignment",
                "this row has more columns than the table declares: add a column, or end the row "
                "before it with \\\\" } },
        { "Too many }'s", "", "", kExtraBrace },
        { "Extra }, or forgotten ", "", "", kExtraBrace },
        { "Option clash for package ", "", "",
            { "option-clash",
                "the package was already loaded with other options: put them all where it is "
                "loaded first, or use \\PassOptionsToPackage before \\documentclass" } },
        { "Environment ", " undefined", "",
            { "undefined-environment", "check the spelling, or load the package that defines it" } },
        { "Missing \\begin{document}", "", "",
            { "missing-begin-document",
                "there is text or a stray character before \\begin{document}: move or remove it" } },
        { "\\begin{", " ended by \\end{", "",
            { "mismatched-environment", "close each environment with its own \\end, innermost first" } },
        { "Unknown graphics extension: ", "", "",
            { "unsupported-graphics", "convert the image to PDF, PNG or JPG" } },
    });

} // namespace

ErrorKind classifyError(std::string_view msg)
{
    const auto row = std::ranges::find_if(kErrorRows, [&](const ErrorRow& r) {
        return msg.starts_with(r.start) && msg.contains(r.first) && msg.contains(r.second);
    });
    return row != kErrorRows.end() ? row->kind : ErrorKind { };
}

std::string categorizeError(std::string_view msg)
{
    return std::string(classifyError(msg).category);
}

std::string categorizeWarning(std::string_view msg)
{
    if (msg.find("Citation") != std::string_view::npos
        && msg.find("undefined") != std::string_view::npos)
        return "undefined-citation";
    if (msg.find("Reference") != std::string_view::npos
        && msg.find("undefined") != std::string_view::npos)
        return "undefined-reference";
    if (msg.find("multiply defined") != std::string_view::npos)
        return "duplicate-label";
    return { };
}

std::string cleanErrorMessage(std::string message)
{
    if (message.starts_with("LaTeX Error: "))
        message = message.substr(13);
    if (!message.empty() && message.back() == '.')
        message.pop_back();
    // "... scanning use of \textbf ." has a space there too.
    while (message.ends_with(' '))
        message.pop_back();
    return message;
}

int extractInputLine(std::string_view msg)
{
    auto pos = msg.rfind("on input line ");
    if (pos == std::string_view::npos)
        return -1;
    auto start = pos + 14;
    auto end = start;
    while (end < msg.size() && std::isdigit(static_cast<unsigned char>(msg[end])))
        ++end;
    if (end == start)
        return -1;
    return tryParseInt(msg.substr(start, end - start)).value_or(-1);
}

void stripInputLineSuffix(std::string& msg)
{
    auto lineTagPos = msg.rfind(" on input line ");
    if (lineTagPos != std::string::npos)
        msg.erase(lineTagPos);
    else if (!msg.empty() && msg.back() == '.')
        msg.pop_back();
}

} // namespace maketex::diagnostics

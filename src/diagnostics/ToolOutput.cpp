#include "maketex/diagnostics/ToolOutput.h"

#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <array>
#include <format>
#include <regex>

namespace maketex::diagnostics {

namespace {

    constexpr auto kError = Diagnostic::Severity::Error;
    constexpr auto kWarning = Diagnostic::Severity::Warning;

    constexpr std::array<LinePattern, 2> kBiberPatterns { {
        { "ERROR - ", false, kError, true },
        { "WARN - ", false, kWarning, true },
    } };

    // makeindex writes errors prefixed with "!! " and warnings prefixed with "## ".
    constexpr std::array<LinePattern, 2> kMakeindexPatterns { {
        { "!! ", true, kError, true },
        { "## ", true, kWarning, true },
    } };

    // makeglossaries delegates to makeindex/xindy plus its own "Error:" reports.
    constexpr std::array<LinePattern, 5> kMakeglossariesPatterns { {
        { "!! ", true, kError, true },
        { "## ", true, kWarning, true },
        { "*** ", true, kError, true },
        { "Error: ", false, kError, false },
        { "Warning: ", false, kWarning, false },
    } };

    constexpr std::array<LinePattern, 4> kBib2glsPatterns { {
        { "Error: ", false, kError, false },
        { "ERROR: ", false, kError, false },
        { "Warning: ", false, kWarning, false },
        { "WARNING: ", false, kWarning, false },
    } };

    constexpr std::array<LinePattern, 2> kPythontexPatterns { {
        { "PythonTeX error", false, kError, false },
        { "PythonTeX warning", false, kWarning, false },
    } };

    constexpr std::array<LinePattern, 4> kXdvipdfmxPatterns { {
        { "xdvipdfmx:fatal:", false, kError, true },
        { "xdvipdfmx:warning:", false, kWarning, true },
        { "** ERROR **", false, kError, true },
        { "** WARNING **", false, kWarning, true },
    } };

    constexpr std::array<LinePattern, 8> kCustomToolPatterns { {
        { "ERROR: ", false, kError, true },
        { "Error: ", false, kError, true },
        { "error: ", false, kError, true },
        { "!! ", true, kError, true },
        { "WARNING: ", false, kWarning, true },
        { "Warning: ", false, kWarning, true },
        { "warning: ", false, kWarning, true },
        { "## ", true, kWarning, true },
    } };

    struct ToolPatternEntry {
        InvokerKind kind;
        std::span<const LinePattern> patterns;
    };

    constexpr std::array<ToolPatternEntry, 7> kToolPatternTable { {
        { InvokerKind::Biber, kBiberPatterns },
        { InvokerKind::Makeindex, kMakeindexPatterns },
        { InvokerKind::Makeglossaries, kMakeglossariesPatterns },
        { InvokerKind::Bib2gls, kBib2glsPatterns },
        { InvokerKind::Pythontex, kPythontexPatterns },
        { InvokerKind::Xdvipdfmx, kXdvipdfmxPatterns },
        { InvokerKind::Custom, kCustomToolPatterns },
    } };

    struct EntryHint {
        std::string_view problem;
        std::string_view hint;
    };

    constexpr auto kEntryHints = std::to_array<EntryHint>({
        { "Extra `!'", "an entry has at most three levels; write \"! for a literal !" },
        { "Extra `@'", "a level has at most one @; write \"@ for a literal @" },
        { "Extra `|'", "an entry has at most one |; write \"| for a literal |" },
        { "Illegal null field", "a level of the entry is empty, as in \\index{!word}" },
        { "Incomplete first argument", "check the braces of the entry, and write \"\" for a literal \"" },
        { "Unmatched range opening", "end the range with the same entry and |)" },
        { "Unmatched range closing", "start the range with the same entry and |(" },
        { "Conflicting entries", "the same page is indexed twice with different page styles" },
    });

    // The text of an index entry: "a!b" in "\indexentry{a!b}{12}".
    std::string_view entryText(std::string_view line)
    {
        const auto open = line.find('{');
        if (open == std::string_view::npos)
            return { };
        return line.substr(open + 1, std::min(line.rfind("}{"), line.size()) - open - 1);
    }

    bool isBibtexChatter(std::string_view line)
    {
        return line.starts_with("This is BibTeX")
            || line.starts_with("The top-level auxiliary file")
            || line.starts_with("The style file")
            || line.starts_with("Database file #")
            || line.starts_with("(There w")
            || line.starts_with("I'm skipping whatever remains")
            || line.starts_with(" : ")
            || line.empty();
    }

    // Lines that belong to the message above them. Returns whether line is one.
    bool addBibtexDetail(std::string_view line, std::vector<Diagnostic>& diags)
    {
        // "--line 3 of file refs.bib" under a warning
        static const std::regex kWarningWhere { R"(^--line (\d+) of file (.+)$)" };
        std::match_results<std::string_view::const_iterator> where;
        const bool located = std::regex_match(line.begin(), line.end(), where, kWarningWhere);
        const bool previousLine = line.starts_with("(Error may have been on previous line)");
        if (!located && !previousLine)
            return false;
        if (diags.empty())
            return true;
        auto& d = diags.back();
        d.rawContext += "\n" + std::string(line);
        if (previousLine) {
            d.hint = "the mistake may be on the line before";
        } else if (d.line < 0) {
            d.file = where[2].str();
            d.line = tryParseInt(where[1].str()).value_or(-1);
        }
        return true;
    }

    Diagnostic parseBibtexError(std::span<const std::string> lines, std::size_t& i)
    {
        static const std::regex kWhere { R"(---line (\d+) of file (.+)$)" };

        const auto& line = lines[i];
        Diagnostic d {
            .severity = Diagnostic::Severity::Error,
            .rawContext = line,
        };
        std::string message = line;
        std::smatch where;
        const std::string* whereLine = nullptr;
        if (std::regex_search(line, where, kWhere)) {
            message = line.substr(0, static_cast<std::size_t>(where.position(0)));
            whereLine = &line;
        } else if (i + 1 < lines.size() && lines[i + 1].starts_with("---line ")) {
            ++i;
            d.rawContext += "\n" + lines[i];
            whereLine = &lines[i];
        }
        if (whereLine && std::regex_search(*whereLine, where, kWhere)) {
            d.file = where[2].str();
            d.line = tryParseInt(where[1].str()).value_or(-1);
        }
        while (i + 1 < lines.size() && lines[i + 1].starts_with(" : "))
            d.rawContext += "\n" + lines[++i];

        constexpr std::string_view kCouldntOpen = "I couldn't open ";
        if (message.starts_with(kCouldntOpen)) {
            d.category = "missing-file";
            // "… database file refs.bib" / "… file name `main.aux'"
            auto quoted = quotedName(message);
            d.missingFile = !quoted.empty()
                ? quoted
                : message.substr(message.rfind(' ') + 1);
            // The .aux location is where bibtex read the name; the useful
            // location is the missing file itself.
            d.file = d.missingFile;
            d.line = -1;
        }
        d.message = std::move(message);
        return d;
    }

    bool isMissingDatabase(const Diagnostic& d)
    {
        return d.category == "missing-file" && d.missingFile.ends_with(".bib");
    }

    enum class BibCommand { Bibliography,
        AddBibResource };

    // A missing .bib makes every citation in it "not found". Those warnings
    // are consequences, not separate problems: fold them into the error's
    // hint so the cause is what the user sees.
    void foldMissingDatabase(std::vector<Diagnostic>& diags, BibCommand command)
    {
        auto missing = std::ranges::find_if(diags, isMissingDatabase);
        if (missing == diags.end())
            return;
        auto unresolved = std::erase_if(diags, [](const Diagnostic& d) {
            return d.category == "undefined-citation";
        });
        missing = std::ranges::find_if(diags, isMissingDatabase);
        const auto& file = missing->missingFile;
        auto source = command == BibCommand::Bibliography
            ? std::format("\\bibliography{{{}}}", file.substr(0, file.size() - 4))
            : std::format("\\addbibresource{{{}}}", file);
        missing->hint = std::format(
            "{} names a file that does not exist: add {} beside your .tex file, "
            "or correct the name",
            source, file);
        if (unresolved == 1)
            missing->hint += " (1 citation is unresolved until then)";
        else if (unresolved > 1)
            missing->hint += std::format(" ({} citations are unresolved until then)", unresolved);
    }

    // biber: "Cannot find 'refs.bib'!" / "Cannot find file 'refs.bib'".
    void tagBiberMissingDatabase(Diagnostic& d)
    {
        static const std::regex kCannotFind { R"(^Cannot find (?:file )?'([^']+\.bib)')" };
        std::smatch m;
        if (!std::regex_search(d.message, m, kCannotFind))
            return;
        d.category = "missing-file";
        d.missingFile = m[1].str();
        d.file = d.missingFile;
    }

    // "Found biblatex control file version 3.10, expected version 3.11." says
    // which programs disagree only on its next line.
    void explainBiberVersions(std::vector<Diagnostic>& diags, std::string_view output)
    {
        const auto mismatch = std::ranges::find_if(diags, [](const Diagnostic& d) {
            return d.message.contains("Found biblatex control file version");
        });
        if (mismatch == diags.end())
            return;
        const auto lines = splitLines(output);
        auto next = std::ranges::find(lines, mismatch->rawContext);
        if (next != lines.end())
            ++next;
        if (next != lines.end() && next->starts_with("This means")) {
            mismatch->message += " " + *next;
            mismatch->rawContext += "\n" + *next;
        }
        mismatch->category = "version-mismatch";
        mismatch->hint = "update biber and biblatex together: each biber works with one biblatex version";
    }

    // "Index style file nope.ist not found."
    void tagMissingIndexStyle(std::vector<Diagnostic>& diags, std::string_view output)
    {
        static const std::regex kNotFound { R"(^Index style file (.+) not found\.$)" };
        for (const auto& line : splitLines(output)) {
            std::smatch m;
            if (!std::regex_match(line, m, kNotFound))
                continue;
            diags.push_back(Diagnostic {
                .severity = kError,
                .message = line.substr(0, line.size() - 1),
                .category = "missing-file",
                .rawContext = line,
                .missingFile = m[1].str(),
                .hint = "correct the name, or add the file beside your .tex file",
            });
        }
    }

} // namespace

std::vector<Diagnostic> extractByLinePatterns(
    std::string_view output, std::span<const LinePattern> patterns)
{
    std::vector<Diagnostic> diags;
    for (const auto& line : splitLines(output)) {
        for (const auto& p : patterns) {
            auto pos = p.prefixMatch
                ? (line.starts_with(p.token) ? std::size_t { 0 } : std::string::npos)
                : line.find(p.token);
            if (pos == std::string::npos)
                continue;
            diags.push_back(Diagnostic {
                .severity = p.severity,
                .message = p.messageAfterToken ? line.substr(pos + p.token.size()) : line,
                .rawContext = line,
            });
            break; // first matching pattern wins
        }
    }
    return diags;
}

std::vector<Diagnostic> extractBibtex(std::string_view output)
{
    const auto lines = splitLines(output);
    std::vector<Diagnostic> diags;

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        if (line.starts_with("Warning--")) {
            std::string msg = line.substr(9);
            std::string category;
            if (msg.find("didn't find a database entry") != std::string::npos)
                category = "undefined-citation";
            diags.push_back(Diagnostic {
                .severity = Diagnostic::Severity::Warning,
                .message = std::move(msg),
                .category = std::move(category),
                .rawContext = line,
            });
            continue;
        }
        if (addBibtexDetail(line, diags) || isBibtexChatter(line) || line.starts_with("---"))
            continue;

        diags.push_back(parseBibtexError(lines, i));
    }

    // "I found no database files" only restates a missing database.
    bool missingDatabase = std::ranges::any_of(diags,
        [](const Diagnostic& d) { return d.category == "missing-file"; });
    if (missingDatabase)
        std::erase_if(diags, [](const Diagnostic& d) {
            return d.message.starts_with("I found no database files");
        });
    // As "I found no style file" does a missing style.
    if (std::ranges::any_of(diags, [](const Diagnostic& d) { return d.missingFile.ends_with(".bst"); }))
        std::erase_if(diags, [](const Diagnostic& d) {
            return d.message.starts_with("I found no style file");
        });
    foldMissingDatabase(diags, BibCommand::Bibliography);
    return diags;
}

std::vector<Diagnostic> extractMakeindexTranscript(std::string_view transcript, std::string_view index)
{
    // "!! Input index error (file = main.idx, line = 2):"
    // "## Warning (input = main.idx, line = 5; output = main.ind, line = 7):"
    static const std::regex kWhere { R"(^(!!|##) .*\((?:file|input) = (.+?), line = (\d+)[;)])" };
    constexpr std::string_view kDetail = "   -- ";

    const auto lines = splitLines(transcript);
    const auto entries = splitLines(index);
    std::vector<Diagnostic> diags;
    for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
        std::smatch where;
        if (!std::regex_search(lines[i], where, kWhere) || !lines[i + 1].starts_with(kDetail))
            continue;
        const int line = tryParseInt(where[3].str()).value_or(-1);
        auto problem = lines[i + 1].substr(kDetail.size());
        if (problem.ends_with('.'))
            problem.pop_back();

        std::string entry = "index entry";
        if (line > 0 && static_cast<std::size_t>(line) <= entries.size())
            entry += std::format(" \"{}\"", entryText(entries[static_cast<std::size_t>(line) - 1]));
        const auto known = std::ranges::find_if(kEntryHints,
            [&](const EntryHint& h) { return problem.starts_with(h.problem); });
        diags.push_back(Diagnostic {
            .severity = kWarning,
            .file = where[2].str(),
            .line = line,
            .message = std::format("{}{}: {}", entry, where[1] == "!!" ? " was left out" : "", problem),
            .category = "index-entry",
            .rawContext = lines[i] + "\n" + lines[i + 1],
            .hint = known != kEntryHints.end() ? std::string(known->hint) : std::string { },
        });
    }
    return diags;
}

std::vector<Diagnostic> extractToolOutput(InvokerKind kind, const std::string& output)
{
    if (kind == InvokerKind::Bibtex)
        return extractBibtex(output);

    for (const auto& entry : kToolPatternTable) {
        if (entry.kind != kind)
            continue;
        auto diags = extractByLinePatterns(output, entry.patterns);
        // "I didn't find a database entry for 'key'" — keep key, tag category.
        if (kind == InvokerKind::Biber) {
            for (auto& d : diags) {
                if (d.message.find("didn't find a database entry") != std::string::npos)
                    d.category = "undefined-citation";
                tagBiberMissingDatabase(d);
            }
            explainBiberVersions(diags, output);
            foldMissingDatabase(diags, BibCommand::AddBibResource);
        }
        if (kind == InvokerKind::Makeindex)
            tagMissingIndexStyle(diags, output);
        return diags;
    }
    return { };
}

} // namespace maketex::diagnostics

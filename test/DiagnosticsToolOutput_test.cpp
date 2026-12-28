#include "maketex/DiagnosticExtractor.h"
#include "maketex/diagnostics/ToolOutput.h"

#include <gtest/gtest.h>

#include <csignal>
#include <string>
#include <vector>

using namespace maketex;
using namespace maketex::diagnostics;

TEST(DiagnosticsToolOutput, extractByLinePatternsPrefixContainsAndPrecedence)
{
    const std::vector<LinePattern> patterns {
        { "!! ", true, Diagnostic::Severity::Error, true },
        { "ERR:", false, Diagnostic::Severity::Error, false },
        { "WARN:", false, Diagnostic::Severity::Warning, true },
    };

    const std::string output = "normal line\n"
                               "  !! not at start so ignored\n"
                               "!! prefix error with WARN: inside\n"
                               "prefix ERR: whole line kept\n"
                               "prefix WARN: trimmed\n";

    auto diags = extractByLinePatterns(output, patterns);
    ASSERT_EQ(diags.size(), 3u);

    // First matching pattern wins even though WARN: also appears on the line.
    EXPECT_EQ(diags[0].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(diags[0].message, "prefix error with WARN: inside");

    EXPECT_EQ(diags[1].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(diags[1].message, "prefix ERR: whole line kept");

    EXPECT_EQ(diags[2].severity, Diagnostic::Severity::Warning);
    EXPECT_EQ(diags[2].message, " trimmed");
}

TEST(DiagnosticsToolOutput, extractBibtexSameLineNextLineAndChatter)
{
    const std::string output = "This is BibTeX, Version 0.99e\n"
                               "The top-level auxiliary file: main.aux\n"
                               "The style file: plain.bst\n"
                               "Database file #1: refs.bib\n"
                               "---orphan separator line\n"
                               "I was expecting a `,'---line 12 of file refs.bib\n"
                               " : @article{a\n"
                               " :           author={X}}\n"
                               "I'm skipping whatever remains of this entry\n"
                               "Repeated entry\n"
                               "---line 44 of file refs.bib\n"
                               " : @article{a,\n"
                               "Unlocated bibtex error\n"
                               "Warning--empty journal in a\n"
                               "Warning--I didn't find a database entry for \"ghost\"\n"
                               "(There were 3 error messages)\n";

    auto diags = extractBibtex(output);
    ASSERT_EQ(diags.size(), 5u);

    // Same-line location.
    EXPECT_EQ(diags[0].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(diags[0].message, "I was expecting a `,'");
    EXPECT_EQ(diags[0].file, "refs.bib");
    EXPECT_EQ(diags[0].line, 12);
    EXPECT_NE(diags[0].rawContext.find("@article{a"), std::string::npos);

    // Next-line location.
    EXPECT_EQ(diags[1].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(diags[1].message, "Repeated entry");
    EXPECT_EQ(diags[1].file, "refs.bib");
    EXPECT_EQ(diags[1].line, 44);

    // No location.
    EXPECT_EQ(diags[2].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(diags[2].message, "Unlocated bibtex error");
    EXPECT_TRUE(diags[2].file.empty());
    EXPECT_EQ(diags[2].line, -1);

    // Warnings.
    EXPECT_EQ(diags[3].severity, Diagnostic::Severity::Warning);
    EXPECT_EQ(diags[3].category, "");
    EXPECT_EQ(diags[3].message, "empty journal in a");

    EXPECT_EQ(diags[4].severity, Diagnostic::Severity::Warning);
    EXPECT_EQ(diags[4].category, "undefined-citation");
}

TEST(DiagnosticsToolOutput, extractToolOutputTableCoversEveryTool)
{
    struct Case {
        InvokerKind kind;
        std::string output;
        std::size_t expectedCount;
        Diagnostic::Severity firstSeverity;
        std::string firstMessage;
        std::string firstCategory;
    };

    const std::vector<Case> cases {
        { InvokerKind::Bibtex, "Warning--I didn't find a database entry for \"k\"\n",
            1, Diagnostic::Severity::Warning, "I didn't find a database entry for \"k\"",
            "undefined-citation" },
        { InvokerKind::Biber, "WARN - I didn't find a database entry for 'k'\n",
            1, Diagnostic::Severity::Warning, "I didn't find a database entry for 'k'",
            "undefined-citation" },
        { InvokerKind::Makeindex, "!! bad key\n## skipped entry\n",
            2, Diagnostic::Severity::Error, "bad key", "" },
        { InvokerKind::Makeglossaries, "*** failed to run xindy\n",
            1, Diagnostic::Severity::Error, "failed to run xindy", "" },
        { InvokerKind::Bib2gls, "ERROR: missing bib\nWARNING: unused\n",
            2, Diagnostic::Severity::Error, "ERROR: missing bib", "" },
        { InvokerKind::Pythontex, "PythonTeX error: ZeroDivisionError\n",
            1, Diagnostic::Severity::Error, "PythonTeX error: ZeroDivisionError", "" },
        { InvokerKind::Xdvipdfmx, "** ERROR ** invalid xdv\n",
            1, Diagnostic::Severity::Error, " invalid xdv", "" },
        { InvokerKind::Custom, "error: bad flag\n## notice\n",
            2, Diagnostic::Severity::Error, "bad flag", "" },
    };

    for (const auto& c : cases) {
        auto diags = extractToolOutput(c.kind, c.output);
        ASSERT_EQ(diags.size(), c.expectedCount);
        EXPECT_EQ(diags[0].severity, c.firstSeverity);
        EXPECT_EQ(diags[0].message, c.firstMessage);
        EXPECT_EQ(diags[0].category, c.firstCategory);
    }

    EXPECT_TRUE(extractToolOutput(InvokerKind::PdfLaTeX, "ERROR: ignored\n").empty());
}

TEST(DiagnosticsToolOutput, toolDispatchMergesStreamsAndAppliesFallbackPolicy)
{
    // Empty stdout + non-empty stderr on failure.
    RunResult<ToolInvocation> stderrOnly {
        .invocation = ToolInvocation { .jobName = "main" },
        .kind = InvokerKind::Makeindex,
        .exitCode = 1,
        .stdoutOutput = "",
        .stderrOutput = "!! failed on stderr\n",
    };
    auto d1 = diagnostics::extract(stderrOnly);
    ASSERT_EQ(d1.size(), 1u);
    EXPECT_EQ(d1[0].message, "failed on stderr");

    // Stdout already ends with newline + stderr merged cleanly.
    RunResult<ToolInvocation> withNewline {
        .invocation = ToolInvocation { .jobName = "main" },
        .kind = InvokerKind::Makeindex,
        .exitCode = 0,
        .stdoutOutput = "!! ignored on success\n",
        .stderrOutput = "## kept warning\n",
    };
    auto d2 = diagnostics::extract(withNewline);
    ASSERT_EQ(d2.size(), 1u);
    EXPECT_EQ(d2[0].severity, Diagnostic::Severity::Warning);
    EXPECT_EQ(d2[0].message, "kept warning");

    // Failed run with no structured errors gets fallback Error.
    RunResult<ToolInvocation> unparsedFail {
        .invocation = ToolInvocation { .jobName = "main" },
        .kind = InvokerKind::Custom,
        .exitCode = 1,
        .stdoutOutput = "mysterious crash\n",
    };
    auto d3 = diagnostics::extract(unparsedFail);
    ASSERT_EQ(d3.size(), 1u);
    EXPECT_EQ(d3[0].severity, Diagnostic::Severity::Error);
    EXPECT_EQ(d3[0].rawContext, "mysterious crash\n");
}

TEST(DiagnosticsToolOutput, bibtexFollowUpLinesBelongToTheirMessage)
{
    // BibTeX 0.99e, TeX Live 2026.
    auto diags = extractBibtex("Database file #1: r.bib\n"
                               "I was expecting a `,' or a `}'---line 3 of file r.bib\n"
                               " :   \n"
                               " :   author = {Y},\n"
                               "(Error may have been on previous line)\n"
                               "I'm skipping whatever remains of this entry\n"
                               "Warning--string name \"foo\" is undefined\n"
                               "--line 1 of file r.bib\n"
                               "Warning--empty year in a\n"
                               "(There was 1 error message)\n");
    ASSERT_EQ(diags.size(), 3u);
    EXPECT_EQ(diags[0].line, 3);
    EXPECT_EQ(diags[0].hint, "the mistake may be on the line before");
    EXPECT_EQ(diags[1].message, "string name \"foo\" is undefined");
    EXPECT_EQ(diags[1].file, "r.bib");
    EXPECT_EQ(diags[1].line, 1);
    EXPECT_EQ(diags[2].line, -1);
}

TEST(DiagnosticsToolOutput, missingBibtexStyleIsOneError)
{
    auto diags = extractBibtex("The top-level auxiliary file: n.aux\n"
                               "I couldn't open style file nosuch.bst\n"
                               "---line 3 of file n.aux\n"
                               " : \\bibstyle{nosuch\n"
                               " :                 }\n"
                               "I'm skipping whatever remains of this command\n"
                               "I found no style file---while reading file n.aux\n"
                               "(There were 2 error messages)\n");
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].missingFile, "nosuch.bst");
}

TEST(DiagnosticsToolOutput, biberVersionMismatchIsExplained)
{
    // Written by hand after biber's source: biber was not at hand to run.
    auto diags = extractToolOutput(InvokerKind::Biber,
        "INFO - This is Biber 2.19\n"
        "ERROR - Error: Found biblatex control file version 3.11, expected version 3.10.\n"
        "This means that your biber (2.19) and biblatex (3.20) versions are incompatible.\n"
        "See compat matrix in biblatex or biber PDF documentation.\n"
        "INFO - ERRORS: 1\n");
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].category, "version-mismatch");
    EXPECT_TRUE(diags[0].message.contains("biber (2.19) and biblatex (3.20) versions are incompatible"))
        << diags[0].message;
    EXPECT_TRUE(diags[0].hint.contains("together"));
}

TEST(DiagnosticsToolOutput, makeindexTranscriptNamesTheEntries)
{
    // makeindex 2.18, TeX Live 2026.
    const std::string transcript = R"(This is makeindex, version 2.18 [TeX Live 2026] (kpathsea + Thai support).
Scanning input file m.idx....
!! Input index error (file = m.idx, line = 2):
   -- Extra `!' at position 6 of first argument.
!! Input index error (file = m.idx, line = 3):
   -- Illegal null field.

done (2 entries accepted, 2 rejected).
Sorting entries....done (2 comparisons).
Generating output file m.ind....
## Warning (input = m.idx, line = 4; output = m.ind, line = 7):
   -- Unmatched range opening operator (.
done (9 lines written, 1 warning).
Output written in m.ind.
Transcript written in m.ilg.
)";
    const std::string index = "\\indexentry{good}{1}\n\\indexentry{a!b!c!d}{1}\n"
                              "\\indexentry{!z}{3}\n\\indexentry{open|(}{4}\n";
    auto diags = extractMakeindexTranscript(transcript, index);
    ASSERT_EQ(diags.size(), 3u);
    for (const auto& d : diags) {
        EXPECT_EQ(d.severity, Diagnostic::Severity::Warning);
        EXPECT_EQ(d.category, "index-entry");
        EXPECT_EQ(d.file, "m.idx");
        EXPECT_FALSE(d.hint.empty());
    }
    EXPECT_EQ(diags[0].message,
        "index entry \"a!b!c!d\" was left out: Extra `!' at position 6 of first argument");
    EXPECT_EQ(diags[0].line, 2);
    EXPECT_EQ(diags[1].message, "index entry \"!z\" was left out: Illegal null field");
    EXPECT_EQ(diags[2].message, "index entry \"open|(\": Unmatched range opening operator (");

    // Without the .idx, the line number has to do.
    auto unnamed = extractMakeindexTranscript(transcript, "");
    ASSERT_EQ(unnamed.size(), 3u);
    EXPECT_TRUE(unnamed[0].message.starts_with("index entry was left out: Extra"));
    EXPECT_TRUE(extractMakeindexTranscript("", "").empty());
}

TEST(DiagnosticsToolOutput, missingIndexStyleIsNamed)
{
    RunResult<ToolInvocation> run {
        .kind = InvokerKind::Makeindex,
        .exitCode = 1,
        .stderrOutput = "Index style file nope.ist not found.\n"
                        "Usage: makeindex [-ilqrcgLT] [-s sty] [-o ind] [-t log] [-p num] [idx0 idx1 ...]\n",
    };
    auto diags = diagnostics::extract(run);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].message, "Index style file nope.ist not found");
    EXPECT_EQ(diags[0].missingFile, "nope.ist");
}

TEST(DiagnosticsToolOutput, aCrashIsReportedAsOne)
{
    RunResult<ToolInvocation> tool {
        .kind = InvokerKind::Bibtex,
        .exitCode = -1,
        .termSignal = SIGSEGV,
        .stdoutOutput = "Warning--empty year in a\n",
        .program = "bibtex",
    };
    auto diags = diagnostics::extract(tool);
    ASSERT_EQ(diags.size(), 2u);
    EXPECT_EQ(diags[0].message, "bibtex crashed (segmentation fault)");
    EXPECT_EQ(diags[0].category, "crash");

    // The last line of what an engine printed is not why it crashed.
    RunResult<EngineInvocation> engine {
        .invocation = { .texFile = "main.tex" },
        .kind = InvokerKind::PdfLaTeX,
        .exitCode = -1,
        .termSignal = SIGSEGV,
        .stdoutOutput = "(./main.tex\nLaTeX Font Warning: Size substitutions.\n[1] [2\n",
        .program = "pdflatex",
    };
    auto crashed = diagnostics::extract(engine);
    ASSERT_EQ(crashed.size(), 2u);
    EXPECT_EQ(crashed[0].message, "pdflatex crashed (segmentation fault)");
    EXPECT_EQ(crashed[0].category, "crash");
}

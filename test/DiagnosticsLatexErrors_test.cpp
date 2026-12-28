#include "maketex/DiagnosticExtractor.h"
#include "maketex/diagnostics/LatexErrors.h"

#include "FakeSourceResolver.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

using namespace maketex;
using namespace maketex::diagnostics;
using maketex::test_utils::FakeSourceResolver;
namespace fs = std::filesystem;

TEST(DiagnosticsLatexErrors, parseFileLineErrorValidAndProseFalsePositives)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/my file.tex");
    resolver.addFile("/project/custom.dat");

    const fs::path workDir = "/project";

    // Valid TeX extension even when absent on disk.
    auto m1 = parseFileLineError("./chap.tex:12: Undefined control sequence.", workDir, resolver);
    ASSERT_TRUE(m1.has_value());
    EXPECT_EQ(m1->fileToken, "./chap.tex");
    EXPECT_EQ(m1->line, 12);
    EXPECT_EQ(m1->message, "Undefined control sequence.");

    // Existing file with spaces (quoted) and existing non-TeX extension.
    auto m2 = parseFileLineError("\"./my file.tex\":7: Bad macro.", workDir, resolver);
    ASSERT_TRUE(m2.has_value());
    EXPECT_EQ(m2->fileToken, "./my file.tex");
    EXPECT_EQ(m2->line, 7);

    auto m3 = parseFileLineError("custom.dat:4: Unexpected token.", workDir, resolver);
    ASSERT_TRUE(m3.has_value());
    EXPECT_EQ(m3->fileToken, "custom.dat");

    // False positives and malformed markers must return nullopt.
    for (const char* nonError : {
             "Error at absent.tex:3: prose with spaces",
             "some note: 12: space before digits",
             "unknown.xyz:12: non-tex extension not on disk",
             ":12: empty file token",
             "\"\":12: empty quoted token",
             "./main.tex:12:no-space-after-colon",
             "./main.tex:abc: non-numeric line",
             "./main.tex:99999999999999999999: integer overflow",
             "./main.tex:5:  ==> Fatal error occurred",
             "no colons at all",
         }) {
        EXPECT_FALSE(parseFileLineError(nonError, workDir, resolver).has_value())
            << "line=[" << nonError << "]";
    }
}

TEST(DiagnosticsLatexErrors, gatherContextLookAheadCollisionAndBoundaries)
{
    FakeSourceResolver resolver;
    const fs::path workDir = "/project";

    // Look-ahead collides with next `! ` and next `file:line:` errors.
    const std::vector<std::string> lines {
        "b0",
        "b1",
        "b2",
        "b3",
        "b4",
        "b5",
        "b6",
        "b7", // 8 lines before index 8
        "! First error.",
        "detail 1",
        "! Second error.",
        "l.25", // no trailing space after line number
        "./ch.tex:30: Third error.",
        "detail 2",
        "./ch.tex:40: Fourth error.",
        "l.99999999999999999999 overflow",
    };

    auto c1 = gatherContext(lines, 8, workDir, resolver);
    EXPECT_EQ(c1.line, -1);
    EXPECT_EQ(c1.rawCtx.find("b0\n"), std::string::npos); // capped at 7 before
    EXPECT_NE(c1.rawCtx.find("b1\n"), std::string::npos);
    EXPECT_NE(c1.rawCtx.find("detail 1\n"), std::string::npos);
    EXPECT_EQ(c1.rawCtx.find("Second error"), std::string::npos);

    auto c2 = gatherContext(lines, 10, workDir, resolver);
    EXPECT_EQ(c2.line, 25);

    auto c3 = gatherContext(lines, 12, workDir, resolver);
    EXPECT_EQ(c3.line, -1);
    EXPECT_EQ(c3.rawCtx.find("Fourth error"), std::string::npos);

    auto c4 = gatherContext(lines, 14, workDir, resolver);
    EXPECT_EQ(c4.line, -1);

    auto oob = gatherContext(lines, lines.size(), workDir, resolver);
    EXPECT_TRUE(oob.rawCtx.empty());
    EXPECT_EQ(oob.line, -1);
}

TEST(DiagnosticsLatexErrors, foldContinuationCases)
{
    const std::vector<std::string> lines {
        "header",
        "(fontspec)   First line",
        "(fontspec)   ",
        "(fontspec)   second line.",
        "Not a continuation",
        "(fontspec)   unreachable",
    };

    EXPECT_EQ(foldContinuation("Package fontspec Error: ", lines, 1),
        "Package fontspec Error: First line second line.");
    EXPECT_EQ(foldContinuation("No trailing space", lines, 1),
        "No trailing space First line second line.");
    EXPECT_EQ(foldContinuation("", lines, 1), "First line second line.");
    EXPECT_EQ(foldContinuation("Unchanged", lines, 4), "Unchanged");
    EXPECT_EQ(foldContinuation("At end", lines, lines.size()), "At end");
}

TEST(DiagnosticsLatexErrors, loadingLineTable)
{
    const std::string doc = "\\documentclass[12pt]{myclass}\n"
                            "% \\usepackage{commented}\n"
                            "\\usepackage{amsmath, biblatex , csquotes}\n"
                            "\\RequirePackage[utf8]{inputenc, fontenc}\n"
                            "\\usepackage no_brace\n"
                            "\\input{chapters/intro}\n"
                            "\\include{chapters/results.tex}\n"
                            "\\usepackage{unclosed\n";

    struct Case {
        const char* missing;
        int expectedLine;
    };
    const std::vector<Case> cases {
        { "myclass.cls", 1 },
        { "commented.sty", -1 },
        { "amsmath.sty", 3 },
        { "biblatex.sty", 3 },
        { "csquotes.sty", 3 },
        { "bib.sty", -1 }, // partial stem must not match biblatex
        { "fontenc.sty", 4 },
        { "chapters/intro.tex", 6 },
        { "chapters/intro", 6 },
        { "chapters/results.tex", 7 },
        { "unclosed.sty", 8 },
        { "absent.sty", -1 },
    };

    for (const auto& c : cases)
        EXPECT_EQ(loadingLine(doc, c.missing), c.expectedLine) << c.missing;
}

TEST(DiagnosticsLatexErrors, refineErrorsRelocationAndFallbackWithFakeResolver)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex",
        "\\documentclass{article}\n"
        "\\usepackage{foo, missingpkg}\n");
    resolver.addFile("/project/chapters/ch1.tex",
        "\\input{chapters/sub}\n");
    resolver.addUnreadableFile("/project/unreadable.tex");

    // Empty sourcePath falls back to texFile and populates sourcePath + file.
    std::vector<Diagnostic> d1 {
        Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .line = 99,
            .message = "File `missingpkg.sty' not found",
            .category = "missing-file",
        },
        Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .message = "Emergency stop",
        },
    };
    refineErrors(d1, "/project/main.tex", resolver);
    ASSERT_EQ(d1.size(), 1u);
    EXPECT_EQ(d1[0].line, 2);
    EXPECT_EQ(d1[0].file, "main.tex");
    EXPECT_EQ(d1[0].sourcePath, fs::path("/project/main.tex"));
    EXPECT_EQ(d1[0].missingFile, "missingpkg.sty");

    // Existing sourcePath searches that child file, not main.tex.
    std::vector<Diagnostic> d2 {
        Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .file = "chapters/ch1.tex",
            .sourcePath = "/project/chapters/ch1.tex",
            .line = 50,
            .message = "I can't find file `chapters/sub.tex'",
            .category = "missing-file",
        },
    };
    refineErrors(d2, "/project/main.tex", resolver);
    EXPECT_EQ(d2[0].line, 1);

    // Unreadable file and unquoted missing-file message leave line unchanged.
    std::vector<Diagnostic> d3 {
        Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .sourcePath = "/project/unreadable.tex",
            .line = 12,
            .message = "File `missingpkg.sty' not found",
            .category = "missing-file",
        },
        Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .line = 13,
            .message = "I can't find file without quotes",
            .category = "missing-file",
        },
    };
    refineErrors(d3, "/project/main.tex", resolver);
    EXPECT_EQ(d3[0].line, 12);
    EXPECT_EQ(d3[1].line, 13);
}

TEST(DiagnosticsLatexErrors, extractOverloadUsesInjectedSourceResolver)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex",
        "\\documentclass{article}\n"
        "\\usepackage{alpha, nope}\n");
    resolver.addFile("/project/my chapter.tex", "\\bad\n");

    RunResult<EngineInvocation> res {
        .invocation = EngineInvocation { .texFile = "/project/main.tex" },
        .kind = InvokerKind::PdfLaTeX,
        .exitCode = 1,
        .stdoutOutput = "(./main.tex (\"./my chapter.tex\"\n"
                        "! Undefined control sequence.\n"
                        "l.1 see (paren)\n"
                        "               \\bad\n"
                        "! LaTeX Error: File `nope.sty' not found.\n"
                        "l.2 \\foo\n",
    };

    auto diags = diagnostics::extract(res, resolver);
    ASSERT_EQ(diags.size(), 2u);
    EXPECT_EQ(diags[0].file, "my chapter.tex");
    EXPECT_EQ(diags[0].sourcePath, fs::path("/project/my chapter.tex"));
    EXPECT_EQ(diags[0].line, 1);
    EXPECT_EQ(diags[1].file, "my chapter.tex");
    EXPECT_EQ(diags[1].missingFile, "nope.sty");
    EXPECT_EQ(diags[1].line, 2);
}

// ── Output captured from TeX Live 2026, with the environment maketex sets ────

namespace {

std::vector<Diagnostic> errorsOf(const std::string& log, const FakeSourceResolver& resolver)
{
    return extractLatexErrors(log, "/project/main.tex", resolver);
}

} // namespace

TEST(DiagnosticsLatexErrors, undefinedCommandCases)
{
    EXPECT_EQ(undefinedCommand("l.4 Hello \\foobar"), "\\foobar");
    EXPECT_EQ(undefinedCommand("\\myouter #1->a \\innerbad "), "\\innerbad");
    EXPECT_EQ(undefinedCommand("<recently read> \\badtwo "), "\\badtwo");
    EXPECT_EQ(undefinedCommand("<argument> A \\my@cmd "), "\\my@cmd");
    EXPECT_EQ(undefinedCommand("l.4 a\\,"), "\\,");
    EXPECT_EQ(undefinedCommand("l.4 \\emph {x} ~"), "");
    EXPECT_EQ(undefinedCommand("l.4 no command"), "");
    EXPECT_EQ(undefinedCommand(""), "");
}

TEST(DiagnosticsLatexErrors, undefinedControlSequenceNamesTheCommand)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    auto diags = errorsOf(R"((./main.tex
./main.tex:5: Undefined control sequence.
\myouter #1->a \innerbad 
                         {#1} b
l.5 \wrap{x}
            
./main.tex:7: Undefined control sequence.
l.7 Text $x + \mathbad
                       y$
)",
        resolver);
    ASSERT_EQ(diags.size(), 2u);
    EXPECT_EQ(diags[0].message, "Undefined control sequence \\innerbad");
    EXPECT_EQ(diags[0].category, "undefined-macro");
    EXPECT_FALSE(diags[0].hint.empty());
    EXPECT_EQ(diags[1].message, "Undefined control sequence \\mathbad");
}

TEST(DiagnosticsLatexErrors, unclosedBraceIsFoundInTheFileThatHasIt)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex", "\\documentclass{article}\n\\begin{document}\n\\input{part}\n\\end{document}\n");
    resolver.addFile("/project/part.tex", "First \\textbf{ok} line\n\n\\textbf{oops\n\nmore\n");
    auto diags = errorsOf(R"((./main.tex
(./part.tex)
Runaway argument?
{oops \par more 
./main.tex:3: File ended while scanning use of \textbf .
<inserted text> 
                \par 
l.3 \input{part}
                
)",
        resolver);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].message, "File ended while scanning use of \\textbf");
    EXPECT_EQ(diags[0].category, "runaway-argument");
    EXPECT_EQ(diags[0].hint, "a { is never closed; the argument starts \"{oops ...\"");
    EXPECT_EQ(diags[0].file, "part.tex");
    EXPECT_EQ(diags[0].sourcePath, fs::path("/project/part.tex"));
    EXPECT_EQ(diags[0].line, 3);
}

TEST(DiagnosticsLatexErrors, unclosedBraceWithoutALineOrWithoutASinglePlace)
{
    // \makebox reads its argument with \mbox, and TeX has no line to give.
    const std::string log = R"((./main.tex
)
Runaway argument?
{never closed \par more text \end {document} 
! File ended while scanning use of \mbox .
<inserted text> 
                \par 
<*> main
        
! Emergency stop.
<*> main
        
!  ==> Fatal error occurred, no output PDF file produced!
)";
    FakeSourceResolver once;
    once.addFile("/project/main.tex", "a\n\n\\makebox{never\nclosed\n\nmore text\n");
    auto found = errorsOf(log, once);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].line, 3);

    FakeSourceResolver twice;
    twice.addFile("/project/main.tex", "\\makebox{never closed} \\makebox{never closed\n");
    auto unsure = errorsOf(log, twice);
    ASSERT_EQ(unsure.size(), 1u);
    EXPECT_EQ(unsure[0].line, -1);
    EXPECT_TRUE(unsure[0].hint.contains("{never closed ...")) << unsure[0].hint;
}

TEST(DiagnosticsLatexErrors, aLongArgumentIsNotCutInsideACharacter)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    std::string word; // 3 bytes each, so 30 falls inside one after "{"
    for (int i = 0; i < 20; ++i)
        word += "\xe4\xbd\xa0";
    auto diags = errorsOf("(./main.tex\nRunaway argument?\n{" + word + " \n! Paragraph ended before \\x was complete.\n", resolver);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_TRUE(diags[0].hint.contains("\"{" + word.substr(0, 27) + " ...\"")) << diags[0].hint;
}

TEST(DiagnosticsLatexErrors, runawayTextOpensNoFiles)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    resolver.addFile("/project/ch1.tex");
    auto diags = errorsOf("(./main.tex (./ch1.tex\nRunaway argument?\n{see figure 2) \n"
                          "! Paragraph ended before \\textbf was complete.\nl.3 \n",
        resolver);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].file, "ch1.tex");
    EXPECT_EQ(diags[0].line, 3);
}

TEST(DiagnosticsLatexErrors, fileThatEndsTooEarlyIsNotAnEmergencyStop)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    auto diags = errorsOf("(./main.tex\n)\n! Emergency stop.\n<*> main\n         \n"
                          "!  ==> Fatal error occurred, no output PDF file produced!\n",
        resolver);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].message, "the file ended before \\end{document}");
    EXPECT_EQ(diags[0].category, "missing-end-document");
}

TEST(DiagnosticsLatexErrors, luaErrorsPointAtTheDocument)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    resolver.addFile("/project/my.lua");
    auto diags = errorsOf("(./main.tex\n"
                          "[\\directlua]:1: attempt to index a nil value (local 'x')\n"
                          "stack traceback:\n"
                          "\t[\\directlua]:1: in main chunk.\n"
                          "l.3 x \\directlua{local x = nil; tex.print(x.y)}\n"
                          "                                                y\n"
                          "my.lua:3: attempt to index a nil value (local 't')\n"
                          "stack traceback:\n"
                          "\tmy.lua:3: in main chunk\n"
                          "\t[C]: in function 'dofile'\n"
                          "\t[\\directlua]:1: in main chunk.\n"
                          "l.4 \\directlua{dofile(\"my.lua\")}\n"
                          "                                \n"
                          "/usr/tree/pkg.lua:9: boom\n"
                          "l.5 \\pkg\n"
                          "./main.tex:5:  ==> Fatal error occurred, no output PDF file produced!\n",
        resolver);
    ASSERT_EQ(diags.size(), 3u);
    EXPECT_EQ(diags[0].message, "Lua error: attempt to index a nil value (local 'x')");
    EXPECT_EQ(diags[0].category, "lua");
    EXPECT_EQ(diags[0].file, "main.tex");
    EXPECT_EQ(diags[0].line, 3);
    // A script of the project is the place to look.
    EXPECT_EQ(diags[1].file, "my.lua");
    EXPECT_EQ(diags[1].line, 3);
    EXPECT_EQ(diags[1].hint, "reached from main.tex, line 4");
    EXPECT_EQ(diags[2].file, "main.tex");
    EXPECT_EQ(diags[2].line, 5);
    EXPECT_EQ(diags[2].hint, "raised in pkg.lua, line 9");

    for (const char* other : { "luaotfload | db : x.lua:3: note", "\tmy.lua:3: in main chunk",
             "my.lua:x: no number", "see my.lua: it", "[\\directlua]: no line" })
        EXPECT_FALSE(parseLuaError(other).has_value()) << other;
}

TEST(DiagnosticsLatexErrors, unicodeErrorsKeepTheirExplanation)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex");
    auto diags = errorsOf("(./main.tex\n\n"
                          "./main.tex:3: LaTeX Error: Unicode character \xe4\xbd\xa0 (U+4F60)\n"
                          "               not set up for use with LaTeX.\n\n"
                          "See the LaTeX manual or LaTeX Companion for explanation.\n"
                          "./main.tex:4: LaTeX Error: Invalid UTF-8 byte sequence (\xe9x\\end).\n\n"
                          "./main.tex:5: LaTeX Error: Command \\outer already defined.\n"
                          "               Or name \\end... illegal, see p.192 of the manual.\n\n",
        resolver);
    ASSERT_EQ(diags.size(), 3u);
    EXPECT_EQ(diags[0].message, "Unicode character \xe4\xbd\xa0 (U+4F60) not set up for use with LaTeX");
    EXPECT_EQ(diags[0].category, "unsupported-character");
    EXPECT_TRUE(diags[0].hint.contains("lualatex"));
    EXPECT_EQ(diags[1].message, "Invalid UTF-8 byte sequence");
    EXPECT_TRUE(diags[1].hint.contains("UTF-8"));
    // A message that is complete takes no more.
    EXPECT_EQ(diags[2].message, "Command \\outer already defined");
}

TEST(DiagnosticsLatexErrors, packageErrorsPointAtTheLineThatLoadsThePackage)
{
    FakeSourceResolver resolver;
    const std::string babel = "/usr/local/texlive/texmf-dist/tex/generic/babel/babel.sty";
    const std::string outer = "/usr/local/texlive/texmf-dist/tex/latex/outer/outer.sty";
    resolver.addFile(babel);
    resolver.addFile(outer);
    resolver.addFile("/project/main.tex",
        "\\documentclass{article}\n\\usepackage[klingon]{babel}\n\\usepackage{outer}\n");
    const std::string error = babel + ":4333: Package babel Error: Unknown option 'klingon'.\n"
                                      "(babel)                Suggested actions:\n\n"
                                      "l.4333 \\bbl@exp\n               {%\n";

    auto direct = errorsOf("(./main.tex\n(" + babel + "\n\n" + error, resolver);
    ASSERT_EQ(direct.size(), 1u);
    EXPECT_EQ(direct[0].file, "main.tex");
    EXPECT_EQ(direct[0].sourcePath, fs::path("/project/main.tex"));
    EXPECT_EQ(direct[0].line, 2);
    EXPECT_EQ(direct[0].category, "package");
    EXPECT_EQ(direct[0].hint, "raised in babel.sty, line 4333");
    EXPECT_TRUE(direct[0].rawContext.contains(babel + ":4333"));

    // Loaded by another package: the line that loads that one.
    auto nested = errorsOf("(./main.tex\n(" + outer + " (" + babel + "\n\n" + error, resolver);
    ASSERT_EQ(nested.size(), 1u);
    EXPECT_EQ(nested[0].line, 3);
    EXPECT_EQ(nested[0].hint, "raised in babel.sty, line 4333, while loading outer.sty");

    // No line loads it: the location TeX gave stays.
    resolver.addFile("/project/main.tex", "\\documentclass{article}\n");
    auto unknown = errorsOf("(./main.tex\n(" + babel + "\n\n" + error, resolver);
    ASSERT_EQ(unknown.size(), 1u);
    EXPECT_EQ(unknown[0].file, babel);
    EXPECT_EQ(unknown[0].line, 4333);
}

TEST(DiagnosticsLatexErrors, aProjectsOwnPackageKeepsItsLocation)
{
    FakeSourceResolver resolver;
    resolver.addFile("/project/main.tex", "\\usepackage{mine}\n");
    resolver.addFile("/project/mine.sty");
    auto diags = errorsOf("(./main.tex (./mine.sty\n./mine.sty:7: Undefined control sequence.\nl.7 \\oops\n", resolver);
    ASSERT_EQ(diags.size(), 1u);
    EXPECT_EQ(diags[0].file, "mine.sty");
    EXPECT_EQ(diags[0].line, 7);
}

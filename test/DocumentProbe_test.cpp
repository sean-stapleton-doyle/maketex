#include "maketex/DocumentProbe.h"

#include "test_utils.h"

#include <gtest/gtest.h>

using maketex::detectEngine;
using maketex::EngineKind;
using maketex::readMagicComments;
namespace fs = std::filesystem;

namespace {

class DocumentProbeTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_probe_test"; }
};

} // namespace

TEST_F(DocumentProbeTest, plainDocumentIsPdflatex)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage{amsmath}\n\\begin{document}x\\end{document}\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::PdfLaTeX);
    EXPECT_TRUE(choice.reason.empty());
}

TEST_F(DocumentProbeTest, fontspecSelectsLualatex)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage[no-math]{fontspec}\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::LuaLaTeX);
    EXPECT_EQ(choice.reason, "loads fontspec");
}

TEST_F(DocumentProbeTest, packageListsAreSplit)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage{amsmath, unicode-math}\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::LuaLaTeX);
}

TEST_F(DocumentProbeTest, xetexOnlyPackageSelectsXelatex)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage{fontspec}\n\\usepackage{xeCJK}\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::XeLaTeX);
}

TEST_F(DocumentProbeTest, directluaSelectsLualatex)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\directlua{tex.print('hi')}\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::LuaLaTeX);
}

TEST_F(DocumentProbeTest, commentedAndBodyPackagesAreIgnored)
{
    auto tex = writeFile("main.tex",
        "\\documentclass{article}\n% \\usepackage{fontspec}\n\\begin{document}\n"
        "\\verb|\\usepackage{fontspec}|\n\\end{document}\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::PdfLaTeX);
}

TEST_F(DocumentProbeTest, packagesInAnInputPreambleCount)
{
    writeFile("preamble.tex", "\\usepackage{luacode}\n");
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\input{preamble}\n\\begin{document}\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::LuaLaTeX);
}

TEST_F(DocumentProbeTest, programMagicCommentWins)
{
    auto tex = writeFile("main.tex", "% !TeX program = xelatex\n\\documentclass{article}\n\\usepackage{luacode}\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::XeLaTeX);
    EXPECT_EQ(choice.reason, "% !TeX program");
}

TEST_F(DocumentProbeTest, texstudioCompileCommandNamesTheEngine)
{
    struct Case {
        const char* comment;
        EngineKind engine;
    };
    for (auto [comment, engine] : {
             Case { "% !TeX TXS-program:compile = txs:///xelatex", EngineKind::XeLaTeX },
             Case { "% !TeX TXS-program:compile = txs:///lualatex/[--shell-escape]", EngineKind::LuaLaTeX },
             Case { "% !TeX TXS-program:compile = txs:///pdflatex", EngineKind::PdfLaTeX },
             // SJTUThesis: TeXstudio's latexmk command with latexmk's flags.
             Case { "% !TeX TXS-program:compile = txs:///latexmk/{-pdf} -xelatex", EngineKind::XeLaTeX },
             Case { "% !TeX TXS-program:quick = txs:///latexmk/{} -pdflua", EngineKind::LuaLaTeX },
             Case { "% !TeX TXS-program:compile = txs:///latexmk/{-pdfxe}", EngineKind::XeLaTeX },
         }) {
        auto tex = writeFile("main.tex", std::string(comment) + "\n\\documentclass{article}\n");
        auto choice = detectEngine(tex);
        EXPECT_EQ(choice.kind, engine) << comment;
        EXPECT_EQ(choice.reason, "% !TeX TXS-program") << comment;
    }
}

TEST_F(DocumentProbeTest, texstudioCommandsThatNameNoEngineAreIgnored)
{
    // A bibliography command, and a compile command with no engine in it.
    auto tex = writeFile("main.tex",
        "% !TeX TXS-program:bibliography = txs:///biber\n"
        "% !TeX TXS-program:compile = txs:///latexmk/{-pdf}\n"
        "\\documentclass{article}\n\\usepackage{fontspec}\n");
    EXPECT_FALSE(readMagicComments(tex).program.has_value());
    EXPECT_EQ(detectEngine(tex).reason, "loads fontspec");
}

TEST_F(DocumentProbeTest, programMagicCommentBeatsTexstudioCommand)
{
    auto tex = writeFile("main.tex",
        "% !TeX TXS-program:compile = txs:///xelatex\n% !TeX program = lualatex\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::LuaLaTeX);
    EXPECT_EQ(choice.reason, "% !TeX program");
}

TEST_F(DocumentProbeTest, packagesInsideEngineConditionalsDoNotPickTheEngine)
{
    // kaobook: polyglossia only when the engine already supports it.
    auto kaobook = writeFile("kaobook.tex",
        "\\documentclass{book}\n"
        "\\ifxetexorluatex\n\t\\usepackage{polyglossia}\n\t\\setmainlanguage{english}\n"
        "\\else\n\t\\usepackage[english]{babel}\n\\fi\n");
    EXPECT_EQ(detectEngine(kaobook).kind, EngineKind::PdfLaTeX);

    for (const char* test : { "\\iftutex", "\\ifxetex", "\\ifluatex", "\\ifXeTeX", "\\ifLuaTeX" }) {
        auto tex = writeFile("main.tex", std::string("\\documentclass{article}\n") + test + "\\usepackage{fontspec}\\else\\usepackage[T1]{fontenc}\\fi\n");
        EXPECT_EQ(detectEngine(tex).kind, EngineKind::PdfLaTeX) << test;
    }
    auto pdftex = writeFile("pdftex.tex",
        "\\documentclass{article}\n\\ifPDFTeX\\usepackage[T1]{fontenc}\\else\\usepackage{luacode}\\fi\n");
    EXPECT_EQ(detectEngine(pdftex).kind, EngineKind::PdfLaTeX);
}

TEST_F(DocumentProbeTest, engineConditionalsSkipNestedIfsAndKeepWhatFollows)
{
    auto tex = writeFile("main.tex",
        "\\documentclass{article}\n"
        "\\ifxetex\n\\ifdefined\\foo\\usepackage{luacode}\\fi\n\\usepackage{xeCJK}\n\\fi\n"
        "\\usepackage{fontspec}\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::LuaLaTeX);
    EXPECT_EQ(choice.reason, "loads fontspec");
}

TEST_F(DocumentProbeTest, similarlyNamedConditionalsStillCount)
{
    // \ifxetexfoo is not an engine test; what it guards still counts.
    auto tex = writeFile("main.tex",
        "\\documentclass{article}\n\\newif\\ifxetexfoo\n\\ifxetexfoo\\usepackage{luacode}\\fi\n");
    EXPECT_EQ(detectEngine(tex).kind, EngineKind::LuaLaTeX);
}

TEST_F(DocumentProbeTest, magicCommentsTolerateSpellings)
{
    auto tex = writeFile("main.tex",
        "%%%%\n%\n%  !TEX TS-program = LuaLaTeX\n% !tex root=../book.tex\n");
    auto magic = readMagicComments(tex);
    EXPECT_EQ(magic.program, EngineKind::LuaLaTeX);
    ASSERT_TRUE(magic.root.has_value());
    EXPECT_EQ(magic.root->filename(), "book.tex");
}

TEST_F(DocumentProbeTest, rootCycleStopsAtTheStart)
{
    auto a = writeFile("a.tex", "% !TEX root = b.tex\n");
    writeFile("b.tex", "% !TEX root = a.tex\n");
    EXPECT_EQ(maketex::resolveRootDocument(a), a);
}

TEST_F(DocumentProbeTest, requirementsListToolsAndShellEscape)
{
    writeFile("chapter.tex", "\\printindex\n\\bibliography{refs}\n");
    auto tex = writeFile("main.tex",
        "\\documentclass{book}\n"
        "\\usepackage{biblatex, minted}\n\\usepackage{makeidx}\n\\makeindex\n"
        "\\begin{document}\n\\include{chapter}\n\\end{document}\n");
    auto req = maketex::analyzeRequirements(tex);
    EXPECT_EQ(req.documentClass, "book");
    EXPECT_EQ(req.packages, (std::vector<std::string> { "biblatex", "makeidx", "minted" }));
    std::vector<std::string> programs;
    for (const auto& [program, why] : req.programs)
        programs.push_back(program);
    // \bibliography lives in the \include'd chapter.
    EXPECT_EQ(programs, (std::vector<std::string> { "biber", "bibtex", "makeindex", "pygmentize" }));
    EXPECT_TRUE(req.needsShellEscape);
}

TEST_F(DocumentProbeTest, biblatexWithBibtexBackendNeedsBibtex)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage[backend=bibtex]{biblatex}\n");
    auto req = maketex::analyzeRequirements(tex);
    ASSERT_EQ(req.programs.size(), 1u);
    EXPECT_EQ(req.programs[0].first, "bibtex");
}

TEST_F(DocumentProbeTest, subfilesChaptersAreNotRootDocuments)
{
    writeFile("thesis.tex", "\\documentclass{book}\n\\usepackage{subfiles}\n\\begin{document}\\end{document}\n");
    writeFile("ch1.tex", "\\documentclass[thesis.tex]{subfiles}\n\\begin{document}Ch 1\\end{document}\n");
    auto roots = maketex::findRootDocuments(m_dir);
    ASSERT_EQ(roots.size(), 1u);
    EXPECT_EQ(roots[0].filename(), "thesis.tex");
}

TEST_F(DocumentProbeTest, tikzGraphdrawingSelectsLualatex)
{
    auto tex = writeFile("main.tex",
        "\\documentclass{article}\n\\usepackage{tikz}\n"
        "\\usetikzlibrary{arrows, graphdrawing}\n\\begin{document}\\end{document}\n");
    auto choice = detectEngine(tex);
    EXPECT_EQ(choice.kind, EngineKind::LuaLaTeX);
    EXPECT_NE(choice.reason.find("graphdrawing"), std::string::npos);
}

TEST_F(DocumentProbeTest, detectsTikzExternalizeSvgNomenclAndBib2gls)
{
    auto tikz = writeFile("tikz.tex",
        "\\documentclass{article}\n\\usepackage{tikz}\n"
        "\\usetikzlibrary{external}\n\\tikzexternalize\n\\begin{document}\\end{document}\n");
    EXPECT_TRUE(maketex::analyzeRequirements(tikz).needsShellEscape);

    auto svg = writeFile("svg.tex",
        "\\documentclass{article}\n\\usepackage{svg}\n\\begin{document}\\end{document}\n");
    auto svgReq = maketex::analyzeRequirements(svg);
    EXPECT_TRUE(svgReq.needsShellEscape);
    ASSERT_EQ(svgReq.programs.size(), 1u);
    EXPECT_EQ(svgReq.programs[0].first, "inkscape");

    auto nom = writeFile("nom.tex",
        "\\documentclass{article}\n\\usepackage{nomencl}\n\\makenomenclature\n");
    auto nomReq = maketex::analyzeRequirements(nom);
    ASSERT_EQ(nomReq.programs.size(), 1u);
    EXPECT_EQ(nomReq.programs[0].first, "makeindex");

    auto b2g = writeFile("b2g.tex",
        "\\documentclass{article}\n\\usepackage[record]{glossaries-extra}\n"
        "\\GlsXtrLoadResources[src={terms}]\n");
    auto b2gReq = maketex::analyzeRequirements(b2g);
    ASSERT_EQ(b2gReq.programs.size(), 1u);
    EXPECT_EQ(b2gReq.programs[0].first, "bib2gls");
}

TEST_F(DocumentProbeTest, aByteOrderMarkHidesNothing)
{
    auto commented = writeFile("commented.tex", "\xEF\xBB\xBF% !TeX program = xelatex\n\\documentclass{article}\n");
    EXPECT_EQ(readMagicComments(commented).program, EngineKind::XeLaTeX);
    writeFile("plain.tex", "\xEF\xBB\xBF\\documentclass{article}\n");
    EXPECT_EQ(maketex::findRootDocuments(m_dir).size(), 2u);
}

TEST_F(DocumentProbeTest, magicCommentProblemsNameFileAndLine)
{
    using Kind = maketex::MagicCommentProblem::Kind;
    auto chapter = writeFile("chapter.tex", "% a comment\n% !TeX root = root.tex\n");
    auto root = writeFile("root.tex", "% !TeX program = xelatx\n\\documentclass{article}\n");
    auto problems = maketex::magicCommentProblems(chapter);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].kind, Kind::UnknownProgram);
    EXPECT_EQ(problems[0].file, root);
    EXPECT_EQ(problems[0].line, 1);
    EXPECT_EQ(problems[0].value, "xelatx");

    fs::remove(root);
    problems = maketex::magicCommentProblems(chapter);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].kind, Kind::MissingRoot);
    EXPECT_EQ(problems[0].line, 2);
    EXPECT_EQ(problems[0].value, "root.tex");

    writeFile("root.tex", "% !TeX root = chapter.tex\n");
    problems = maketex::magicCommentProblems(chapter);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].kind, Kind::RootCycle);
}

TEST_F(DocumentProbeTest, aRootThatNamesItselfIsTheRoot)
{
    auto chapter = writeFile("chapter.tex", "% !TeX root = root.tex\n");
    auto root = writeFile("root.tex", "% !TeX root = root.tex\n\\documentclass{article}\n");
    EXPECT_EQ(maketex::resolveRootDocument(chapter), root);
    EXPECT_TRUE(maketex::magicCommentProblems(chapter).empty());
}

// The options are read as LaTeX reads them, not searched for a piece of text.
TEST_F(DocumentProbeTest, readsPackageOptionsAsAList)
{
    auto programFor = [this](const std::string& load) {
        auto tex = writeFile("main.tex", "\\documentclass{article}\n" + load + "\n");
        auto programs = maketex::analyzeRequirements(tex).programs;
        return programs.empty() ? std::string { } : programs.front().first;
    };
    EXPECT_EQ(programFor("\\usepackage[style=numeric, backend = bibtex]{biblatex}"), "bibtex");
    EXPECT_EQ(programFor("\\usepackage\n  [backend=bibtex8]\n  {biblatex}"), "bibtex");
    EXPECT_EQ(programFor("\\usepackage[backend={bibtex}]{csquotes, biblatex}"), "bibtex");
    EXPECT_EQ(programFor("\\usepackage[note={[a], b}, backend=bibtex]{biblatex}"), "bibtex");
    EXPECT_EQ(programFor("\\usepackage[backend=biber]{biblatex}"), "biber");
    // Another package's options are not biblatex's.
    EXPECT_EQ(programFor("\\usepackage[backend=bibtex]{biblatex-helper}\\usepackage{biblatex}"), "biber");
    EXPECT_EQ(programFor("\\usepackage[record=only]{glossaries-extra}"), "bib2gls");
    EXPECT_EQ(programFor("\\usepackage[record=off]{glossaries-extra}"), "makeglossaries");
}

TEST_F(DocumentProbeTest, bracketsInOptionsDoNotHideAPackage)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\usepackage[label={[1]}]{fontspec}\n");
    EXPECT_EQ(maketex::detectEngine(tex).kind, maketex::EngineKind::LuaLaTeX);
}

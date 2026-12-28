#include "maketex/Build.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
using maketex::BuildOptions;
using maketex::scanBuildFiles;

namespace {

class BuildFileSetsTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_buildfilesets_test"; }

    BuildOptions makeOptions() const
    {
        return BuildOptions { .texFile = m_dir / "main.tex" };
    }
};

bool contains(const std::vector<fs::path>& haystack, const fs::path& needle)
{
    return std::ranges::find(haystack, fs::weakly_canonical(needle))
        != haystack.end();
}

} // namespace

TEST_F(BuildFileSetsTest, returnsNulloptWithoutFls)
{
    EXPECT_FALSE(scanBuildFiles(makeOptions()).has_value());
}

TEST_F(BuildFileSetsTest, separatesSourcesFromGenerated)
{
    // Default output mode: the .fls lives in the hidden .maketex directory.
    fs::create_directories(m_dir / ".maketex");
    writeFile(".maketex/main.fls",
        "PWD " + m_dir.string() + "\n"
            + "INPUT main.tex\n"
            + "INPUT chapter.tex\n"
            + "OUTPUT main.aux\n"
            + "INPUT main.aux\n"
            + "OUTPUT main.pdf\n");

    auto sets = scanBuildFiles(makeOptions());
    ASSERT_TRUE(sets.has_value());

    EXPECT_TRUE(contains(sets->sources, m_dir / "main.tex"));
    EXPECT_TRUE(contains(sets->sources, m_dir / "chapter.tex"));
    // Read-back files like .aux are generated, not sources — watching them
    // would make every build retrigger itself.
    EXPECT_FALSE(contains(sets->sources, m_dir / "main.aux"));
    EXPECT_TRUE(contains(sets->generated, m_dir / "main.aux"));
    EXPECT_TRUE(contains(sets->generated, m_dir / "main.pdf"));
}

TEST_F(BuildFileSetsTest, honorsOutputDir)
{
    fs::path outDir = m_dir / "out";
    fs::create_directories(outDir);
    writeFile("out/main.fls",
        "PWD " + m_dir.string() + "\n"
            + "INPUT main.tex\n"
            + "OUTPUT out/main.pdf\n");

    BuildOptions options { .texFile = m_dir / "main.tex", .outputDir = outDir };
    auto sets = scanBuildFiles(options);
    ASSERT_TRUE(sets.has_value());
    EXPECT_TRUE(contains(sets->sources, m_dir / "main.tex"));
    EXPECT_TRUE(contains(sets->generated, outDir / "main.pdf"));
}

TEST_F(BuildFileSetsTest, includesBibtexInputsAsSources)
{
    fs::create_directories(m_dir / ".maketex");
    writeFile("main.tex", "\\documentclass{article}\\begin{document}Hi\\end{document}\n");
    writeFile("refs.bib", "@book{a, title={A}}\n");
    writeFile("local.bst", "% local style\n");
    writeFile(".maketex/main.aux",
        "\\relax\n\\bibstyle{local}\n\\bibdata{refs}\n\\citation{a}\n");
    writeFile(".maketex/main.fls",
        "PWD " + m_dir.string() + "\n"
            + "INPUT main.tex\n"
            + "OUTPUT .maketex/main.aux\n"
            + "INPUT .maketex/main.aux\n"
            + "OUTPUT .maketex/main.pdf\n");

    auto sets = scanBuildFiles(makeOptions());
    ASSERT_TRUE(sets.has_value());
    EXPECT_TRUE(contains(sets->sources, m_dir / "main.tex"));
    EXPECT_TRUE(contains(sets->sources, m_dir / "refs.bib"));
    EXPECT_TRUE(contains(sets->sources, m_dir / "local.bst"));
    EXPECT_FALSE(contains(sets->sources, m_dir / ".maketex/main.aux"));
}

TEST_F(BuildFileSetsTest, includesBiberInputsAsSources)
{
    fs::create_directories(m_dir / ".maketex");
    writeFile("main.tex", "\\documentclass{article}\\begin{document}Hi\\end{document}\n");
    writeFile("refs.bib", "@book{a, title={A}}\n");
    writeFile(".maketex/main.bcf",
        "<bcf:controlfile>\n"
        "  <bcf:datasource type=\"file\" datatype=\"bibtex\">refs.bib</bcf:datasource>\n"
        "</bcf:controlfile>\n");
    writeFile(".maketex/main.fls",
        "PWD " + m_dir.string() + "\n"
            + "INPUT main.tex\n"
            + "OUTPUT .maketex/main.bcf\n"
            + "OUTPUT .maketex/main.pdf\n");

    auto sets = scanBuildFiles(makeOptions());
    ASSERT_TRUE(sets.has_value());
    EXPECT_TRUE(contains(sets->sources, m_dir / "refs.bib"));
    // The .bcf trigger is generated and must not be watched as a source.
    EXPECT_FALSE(contains(sets->sources, m_dir / ".maketex/main.bcf"));
}

TEST_F(BuildFileSetsTest, suppliedTexSystemRootsAreUsedInsteadOfKpsewhich)
{
    // A server knows where TeX Live sits inside its sandbox; files there
    // are the distribution's, not the document's.
    fs::create_directories(m_dir / ".maketex");
    writeFile(".maketex/main.fls",
        "PWD " + m_dir.string() + "\n"
            + "INPUT main.tex\n"
            + "INPUT " + (m_dir / "texmf" / "article.cls").string() + "\n");

    auto unaware = scanBuildFiles(makeOptions());
    ASSERT_TRUE(unaware.has_value());
    EXPECT_TRUE(contains(unaware->sources, m_dir / "texmf" / "article.cls"));

    auto options = makeOptions();
    options.texSystemRoots = std::vector<fs::path> { m_dir / "texmf" };
    auto told = scanBuildFiles(options);
    ASSERT_TRUE(told.has_value());
    EXPECT_TRUE(contains(told->sources, m_dir / "main.tex"));
    EXPECT_FALSE(contains(told->sources, m_dir / "texmf" / "article.cls"));
}

// scanBuildFiles reads the .fls, and the .aux for tools' inputs, itself:
// linked out of the project, neither is read when the build is confined.
TEST_F(BuildFileSetsTest, aRecorderFileLinkedOutOfTheProjectNamesNoSources)
{
    auto project = m_dir / "project";
    fs::create_directories(project / ".maketex");
    fs::create_directories(m_dir / "other");
    auto evil = writeFile("other/evil.fls", "PWD " + project.string() + "\nINPUT main.tex\nINPUT chapter.tex\n");
    std::error_code ec;
    fs::create_symlink(evil, project / ".maketex" / "main.fls", ec);
    if (ec)
        GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    BuildOptions options { .texFile = project / "main.tex" };
    options.texSystemRoots = std::vector<fs::path> { };

    auto unconfined = scanBuildFiles(options);
    ASSERT_TRUE(unconfined.has_value());
    EXPECT_TRUE(contains(unconfined->sources, project / "chapter.tex"));

    options.projectRoot = project;
    auto confined = scanBuildFiles(options);
    EXPECT_FALSE(confined.has_value() && contains(confined->sources, project / "chapter.tex"));
}

TEST_F(BuildFileSetsTest, anAuxLinkedOutOfTheProjectNamesNoSources)
{
    auto project = m_dir / "project";
    fs::create_directories(project / ".maketex");
    fs::create_directories(m_dir / "other");
    writeFile("project/refs.bib", "@book{k, title={K}}\n");
    writeFile("project/.maketex/main.fls", "PWD " + project.string() + "\nINPUT main.tex\n");
    auto evil = writeFile("other/evil.aux", "\\citation{k}\n\\bibdata{refs}\n");
    std::error_code ec;
    fs::create_symlink(evil, project / ".maketex" / "main.aux", ec);
    if (ec)
        GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    BuildOptions options { .texFile = project / "main.tex" };
    options.texSystemRoots = std::vector<fs::path> { };

    auto unconfined = scanBuildFiles(options);
    ASSERT_TRUE(unconfined.has_value());
    EXPECT_TRUE(contains(unconfined->sources, project / "refs.bib"));

    options.projectRoot = project;
    auto confined = scanBuildFiles(options);
    ASSERT_TRUE(confined.has_value());
    EXPECT_FALSE(contains(confined->sources, project / "refs.bib"));
}

// A server's runner puts programs in a sandbox: the lookups of a scan must
// go through it too, without maketex's own environment.
TEST_F(BuildFileSetsTest, lookupsGoThroughTheCallersRunner)
{
    fs::create_directories(m_dir / ".maketex");
    writeFile(".maketex/main.aux", "\\bibstyle{elsewhere}\n\\bibdata{refs}\n\\citation{a}\n");
    writeFile(".maketex/main.fls",
        "PWD " + m_dir.string() + "\nINPUT main.tex\nOUTPUT .maketex/main.aux\n");

    auto options = makeOptions();
    options.texSystemRoots.emplace();
    options.inheritEnvironment = false;
    std::vector<maketex::ProcessLaunchSpec> launched;
    options.processRunner = [&](const maketex::ProcessLaunchSpec& spec) {
        launched.push_back(spec);
        return maketex::ProcessResult { .exitCode = 1 };
    };
    ASSERT_TRUE(scanBuildFiles(options).has_value());
    ASSERT_FALSE(launched.empty());
    for (const auto& spec : launched) {
        EXPECT_EQ(spec.argv.front(), "kpsewhich");
        EXPECT_FALSE(spec.inheritEnvironment);
    }
}

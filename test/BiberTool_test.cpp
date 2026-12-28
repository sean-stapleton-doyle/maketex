#include "maketex/ToolFactory.h"
#include "maketex/tools/BiberTool.h"
#include "maketex/tools/HashTriggeredTool.h"
#include "maketex/tools/InputLocator.h"

#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/ReadGuard.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/FlsParser.h"
#include "maketex/parsers/LogParser.h"
#include "maketex/tools/ToolRecipe.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <system_error>
#include <utility>

using maketex::AuxRecord;
using maketex::BiberTool;
using maketex::createTool;
using maketex::EngineInvocation;
using maketex::FlsRecord;
using maketex::HashTriggeredTool;
using maketex::LogRecord;
using maketex::ToolContext;
using maketex::ToolInvocation;
using maketex::ToolKind;
using maketex::ToolRecipe;
using maketex::ToolWorkingDir;
namespace fs = std::filesystem;

namespace {

class BiberToolTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_biber_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        fs::create_directories(m_dir / "paper" / ".maketex");
        m_inv = EngineInvocation {
            .texFile = m_dir / "paper" / "main.tex",
            .outputDir = m_dir / "paper" / ".maketex",
        };
    }

    BiberTool m_tool;
    EngineInvocation m_inv;
};

} // namespace

TEST_F(BiberToolTest, prefersSourceWorkingDirectoryAndPassesOutputDirs)
{
    EXPECT_EQ(m_tool.workingDirPreference(), ToolWorkingDir::Source);

    ToolInvocation separated {
        .workingDir = "/proj/paper",
        .jobName = "thesis",
        .outputDir = "/proj/paper/.maketex",
        .sourceDir = "/proj/paper",
    };
    EXPECT_EQ(m_tool.buildArgs(separated),
        (std::vector<std::string> {
            "biber",
            "--input-directory=/proj/paper/.maketex",
            "--output-directory=/proj/paper/.maketex",
            "thesis",
        }));

    ToolInvocation inPlace {
        .workingDir = "/proj/paper",
        .jobName = "thesis",
        .outputDir = "/proj/paper",
        .sourceDir = "/proj/paper",
    };
    EXPECT_EQ(m_tool.buildArgs(inPlace), (std::vector<std::string> { "biber", "thesis" }));
}

TEST_F(BiberToolTest, inputsTrackBcfAndParentRelativeBibFile)
{
    fs::create_directories(m_dir / "shared");
    writeFile("shared/refs.bib", "@book{k, title={K}}\n");
    writeFile("paper/.maketex/main.bcf",
        "<bcf:controlfile>\n"
        "  <bcf:datasource type=\"file\" datatype=\"bibtex\">../shared/refs.bib</bcf:datasource>\n"
        "</bcf:controlfile>\n");

    FlsRecord fls;
    fls.outputs.push_back(fs::weakly_canonical(m_inv.jobFile(".bcf")));
    ToolContext ctx(
        m_inv,
        [] { return LogRecord { }; },
        [] { return AuxRecord { }; },
        [fls] { return fls; });

    EXPECT_TRUE(m_tool.applies(ctx));
    auto inputs = m_tool.inputs(ctx);
    ASSERT_EQ(inputs.size(), 2u);
    EXPECT_EQ(inputs[0].path, m_inv.jobFile(".bcf"));
    EXPECT_EQ(fs::weakly_canonical(inputs[1].path), fs::weakly_canonical(m_dir / "shared/refs.bib"));
}

TEST(HashTriggeredToolPlaceholders, expandsJobOutdirAndSourcedir)
{
    HashTriggeredTool tool(ToolRecipe {
        .name = "custom",
        .argv = { "mytool", "--out=$outdir", "--src=$sourcedir", "$job.in" },
        .triggerExtensions = { ".in" },
        .outputExtensions = { ".out" },
    });
    ToolInvocation inv {
        .workingDir = "/proj/.maketex",
        .jobName = "paper",
        .outputDir = "/proj/.maketex",
        .sourceDir = "/proj",
    };
    EXPECT_EQ(tool.buildArgs(inv),
        (std::vector<std::string> {
            "mytool",
            "--out=/proj/.maketex",
            "--src=/proj",
            "paper.in",
        }));
}

TEST(PythontexRecipe, invokesPythontexWithJobName)
{
    auto tool = createTool(ToolKind::Pythontex);
    ToolInvocation inv {
        .workingDir = "/proj/.maketex",
        .jobName = "main",
        .outputDir = "/proj/.maketex",
        .sourceDir = "/proj",
    };
    EXPECT_EQ(tool->buildArgs(inv),
        (std::vector<std::string> { "pythontex", "main" }));
}

// The .bcf names the .bib files to track; one linked out of the project is
// not read through a confined guard.
TEST_F(BiberToolTest, aBcfLinkedOutOfTheProjectNamesNoInputs)
{
    writeFile("paper/refs.bib", "@book{k, title={K}}\n");
    fs::create_directories(m_dir / "other");
    auto evil = writeFile("other/evil.bcf",
        "<bcf:controlfile>\n"
        "  <bcf:datasource type=\"file\" datatype=\"bibtex\">refs.bib</bcf:datasource>\n"
        "</bcf:controlfile>\n");
    std::error_code ec;
    fs::create_symlink(evil, m_inv.jobFile(".bcf"), ec);
    if (ec)
        GTEST_SKIP() << "cannot create symlinks here: " << ec.message();

    auto inputs = [&](maketex::ReadGuard guard) {
        ToolContext ctx(
            m_inv,
            [] { return LogRecord { }; },
            [] { return AuxRecord { }; },
            [] { return FlsRecord { }; },
            { },
            std::move(guard));
        return m_tool.inputs(ctx).size();
    };

    // Only the .bcf itself, none of what it names.
    EXPECT_EQ(inputs(maketex::ReadGuard({ m_dir / "paper" })), 1u);
    // The control: unconfined, refs.bib is tracked too.
    EXPECT_EQ(inputs({ }), 2u);
}

TEST_F(BiberToolTest, inputsTrackEachFileAPatternNames)
{
    fs::create_directories(m_dir / "paper" / "bib");
    auto a = writeFile("paper/bib/a.bib", "@book{a}\n");
    auto b = writeFile("paper/bib/b.bib", "@book{b}\n");
    writeFile("paper/bib/notes.txt", "x");
    writeFile("paper/.maketex/main.bcf",
        "<bcf:datasource type=\"file\" datatype=\"bibtex\" glob=\"true\">bib/*.bib</bcf:datasource>\n");
    ToolContext ctx(
        m_inv,
        [] { return LogRecord { }; },
        [] { return AuxRecord { }; },
        [] { return FlsRecord { }; });

    auto inputs = m_tool.inputs(ctx);
    ASSERT_EQ(inputs.size(), 3u);
    EXPECT_EQ(inputs[1].path, a);
    EXPECT_EQ(inputs[2].path, b);
}

TEST_F(BiberToolTest, globFilesMatchesAsAShellDoes)
{
    fs::create_directories(m_dir / "x1");
    fs::create_directories(m_dir / "x2");
    auto one = writeFile("x1/a+b.bib", "");
    auto two = writeFile("x2/c.bib", "");
    writeFile("x2/.hidden.bib", "");
    using Paths = std::vector<fs::path>;

    EXPECT_EQ(maketex::globFiles("x?/*.bib", m_dir), (Paths { one, two }));
    EXPECT_EQ(maketex::globFiles("x[!1]/*.bib", m_dir), (Paths { two }));
    EXPECT_EQ(maketex::globFiles("x{1/a+*,2/c}.bib", m_dir), (Paths { one, two }));
    EXPECT_EQ(maketex::globFiles((m_dir / "x1" / "*").string(), "elsewhere"), (Paths { one }));
    EXPECT_TRUE(maketex::globFiles("x[z-a]/*", m_dir).empty());
    EXPECT_TRUE(maketex::globFiles("none/*.bib", m_dir).empty());
}

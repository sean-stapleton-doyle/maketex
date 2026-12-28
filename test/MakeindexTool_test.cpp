#include "maketex/EngineInvocation.h"
#include "maketex/ITool.h"
#include "maketex/ReadGuard.h"
#include "maketex/ToolFactory.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/FlsParser.h"
#include "maketex/parsers/LogParser.h"
#include "maketex/tools/MakeindexTool.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <algorithm>

using maketex::AuxRecord;
using maketex::EngineInvocation;
using maketex::FlsRecord;
using maketex::ITool;
using maketex::LogRecord;
using maketex::MakeindexTool;
using maketex::ReadGuard;
using maketex::ToolContext;
using maketex::ToolInvocation;
namespace fs = std::filesystem;

using Strings = std::vector<std::string>;

namespace {

class MakeindexToolTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_makeindex_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        fs::create_directories(m_dir / "doc" / "out");
        m_inv = EngineInvocation {
            .texFile = m_dir / "doc" / "main.tex",
            .outputDir = m_dir / "doc" / "out",
        };
    }

    // The context of a pass that wrote each of files (in the output
    // directory) and read main.tex.
    ToolContext passThatWrote(const Strings& files, ReadGuard guard = { })
    {
        FlsRecord fls;
        fls.inputs.push_back(fs::weakly_canonical(m_inv.texFile));
        for (const auto& file : files) {
            writeFile("doc/out/" + file, "\\indexentry{a}{1}\n");
            fls.outputs.push_back(fs::weakly_canonical(m_inv.outputDir / file));
        }
        return ToolContext(
            m_inv, [] { return LogRecord { }; }, [] { return AuxRecord { }; },
            [fls] { return fls; }, { }, std::move(guard));
    }

    Strings argsOf(const ITool& tool) const
    {
        return tool.buildArgs(ToolInvocation {
            .workingDir = m_inv.outputDir,
            .jobName = "main",
            .outputDir = m_inv.outputDir,
            .sourceDir = m_inv.texFile.parent_path(),
        });
    }

    EngineInvocation m_inv;
};

} // namespace

TEST_F(MakeindexToolTest, aSingleIndexKeepsItsNameAndCommand)
{
    writeFile("doc/main.tex", "\\makeindex\n");
    auto ctx = passThatWrote({ "main.idx", "main.aux" });

    auto runs = createTool(maketex::ToolKind::Makeindex)->runs(ctx);

    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0]->name(), "makeindex");
    EXPECT_EQ(argsOf(*runs[0]), (Strings { "makeindex", "main" }));
    EXPECT_EQ(runs[0]->outputs(ctx), (std::vector { m_inv.jobFile(".ind") }));
}

TEST_F(MakeindexToolTest, everyIndexThePassWroteGetsItsOwnRun)
{
    writeFile("doc/main.tex",
        "\\makeindex\n"
        "\\makeindex[name=people,options=-s people.ist]\n"
        "% \\makeindex[name=places,options=-c]\n");
    auto style = writeFile("doc/people.ist", "headings_flag 1\n");
    auto ctx = passThatWrote({ "main.idx", "people.idx", "places.idx" });

    auto runs = MakeindexTool { }.runs(ctx);

    ASSERT_EQ(runs.size(), 3u);
    EXPECT_EQ(argsOf(*runs[0]), (Strings { "makeindex", "main" }));
    EXPECT_EQ(runs[1]->name(), "makeindex people");
    EXPECT_EQ(argsOf(*runs[1]),
        (Strings { "makeindex", "-s", style.string(), "people.idx" }));
    EXPECT_TRUE(runs[1]->applies(ctx));
    EXPECT_EQ(runs[1]->outputs(ctx), (std::vector { m_inv.outputDir / "people.ind" }));
    auto inputs = runs[1]->inputs(ctx);
    EXPECT_TRUE(std::ranges::any_of(inputs, [&](const auto& i) { return i.path == style; }));
    // The declaration of places is commented out: no options apply.
    EXPECT_EQ(argsOf(*runs[2]), (Strings { "makeindex", "places.idx" }));
}

TEST_F(MakeindexToolTest, indexPackageFilesAreNamedInFull)
{
    writeFile("doc/main.tex", "\\makeindex\\newindex{aut}{adx}{and}{Names}\n");
    auto ctx = passThatWrote({ "main.idx", "main.adx" });

    auto runs = MakeindexTool { }.runs(ctx);

    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(argsOf(*runs[1]),
        (Strings { "makeindex", "-o", "main.and", "-t", "main.and.ilg", "main.adx" }));
    EXPECT_EQ(runs[1]->outputs(ctx), (std::vector { m_inv.outputDir / "main.and" }));
    // The transcript is where the command puts it.
    EXPECT_EQ(runs[0]->transcript(ctx), m_inv.outputDir / "main.ilg");
    EXPECT_EQ(runs[1]->transcript(ctx), m_inv.outputDir / "main.and.ilg");
}

TEST_F(MakeindexToolTest, changedOptionsChangeTheInputs)
{
    auto optionsKey = [&](const std::string& declaration) {
        writeFile("doc/main.tex", declaration);
        auto ctx = passThatWrote({ "people.idx" });
        auto runs = MakeindexTool { }.runs(ctx);
        std::string content;
        for (const auto& input : runs.at(0)->inputs(ctx))
            content += input.content.value_or("");
        return content;
    };
    EXPECT_NE(optionsKey("\\makeindex[name=people,options=-l]"),
        optionsKey("\\makeindex[name=people,options=-c]"));
}

TEST_F(MakeindexToolTest, aConfinedBuildIgnoresAStyleOutsideItsRoots)
{
    auto outside = writeFile("secret.ist", "secret\n");
    writeFile("doc/main.tex",
        "\\makeindex[name=a,options=-s " + outside.generic_string() + "]\n"
                                                                      "\\makeindex[name=b,options=-s ../secret.ist]\n");
    auto ctx = passThatWrote({ "a.idx", "b.idx" }, ReadGuard { { m_dir / "doc" } });

    auto runs = MakeindexTool { }.runs(ctx);

    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(argsOf(*runs[0]), (Strings { "makeindex", "a.idx" }));
    EXPECT_EQ(argsOf(*runs[1]), (Strings { "makeindex", "b.idx" }));
}

TEST_F(MakeindexToolTest, noIndexMeansNoRuns)
{
    writeFile("doc/main.tex", "\\makeindex\n");
    auto ctx = passThatWrote({ "main.aux" });
    EXPECT_TRUE(MakeindexTool { }.runs(ctx).empty());
    EXPECT_FALSE(MakeindexTool { }.applies(ctx));
}

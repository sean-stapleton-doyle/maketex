// Nothing maketex writes in a project goes through a link left at its name,
// so a project can't make maketex write a file elsewhere. Each test plants
// a link where maketex writes and checks that what it leads to is
// untouched.

#include "maketex/Blake3Hasher.h"
#include "maketex/Build.h"
#include "maketex/ReadGuard.h"
#include "maketex/StateDatabase.h"
#include "maketex/build/BuildLock.h"
#include "maketex/build/EngineMemory.h"
#include "maketex/build/OutputDir.h"
#include "maketex/build/PreambleFormat.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <vector>

using maketex::ReadGuard;
namespace fs = std::filesystem;

namespace {

class WriteThroughLinksTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_write_through_links_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        m_outDir = m_project / ".maketex";
        m_other = m_dir / "other";
        fs::create_directories(m_outDir);
        fs::create_directories(m_other);
        m_guard = ReadGuard({ m_project });
    }

    fs::path m_project;
    fs::path m_outDir;
    fs::path m_other;
    ReadGuard m_guard;
};

} // namespace

// ── Publishing the PDF beside the document ──

TEST_F(WriteThroughLinksTest, aPdfLinkedOutOfTheProjectIsNotPublished)
{
    auto secret = writeBinaryFile("other/secret.txt", "s3cret\n");
    symlinkOrSkip(secret, m_outDir / "main.pdf");
    if (IsSkipped())
        return;

    EXPECT_TRUE(maketex::publishArtifacts(m_outDir, m_project, "main", m_guard).empty());
    EXPECT_FALSE(fs::exists(m_project / "main.pdf"));
    // The control: unconfined, the linked PDF is what gets published.
    EXPECT_EQ(maketex::publishArtifacts(m_outDir, m_project, "main").size(), 1u);
    EXPECT_EQ(readBytes(m_project / "main.pdf"), "s3cret\n");
}

TEST_F(WriteThroughLinksTest, publishingNeverWritesThroughALinkAtTheTempName)
{
    writeBinaryFile("project/.maketex/main.pdf", "%PDF-1.5 new\n");
    auto victim = writeBinaryFile("other/victim.txt", "untouched\n");
    auto tmp = m_project / ("main.pdf.maketex-tmp-" + std::to_string(maketex::test_utils::processId()));
    symlinkOrSkip(victim, tmp);
    if (IsSkipped())
        return;

    EXPECT_EQ(maketex::publishArtifacts(m_outDir, m_project, "main").size(), 1u);

    EXPECT_EQ(readBytes(victim), "untouched\n");
    EXPECT_EQ(readBytes(m_project / "main.pdf"), "%PDF-1.5 new\n");
    EXPECT_FALSE(fs::exists(fs::symlink_status(tmp)));
}

TEST_F(WriteThroughLinksTest, publishingReplacesALinkAtThePublishedName)
{
    writeBinaryFile("project/.maketex/main.pdf", "%PDF-1.5 new\n");
    auto victim = writeBinaryFile("other/victim.txt", "untouched\n");
    symlinkOrSkip(victim, m_project / "main.pdf");
    if (IsSkipped())
        return;

    EXPECT_EQ(maketex::publishArtifacts(m_outDir, m_project, "main", m_guard).size(), 1u);

    EXPECT_EQ(readBytes(victim), "untouched\n");
    EXPECT_FALSE(fs::is_symlink(m_project / "main.pdf"));
    EXPECT_EQ(readBytes(m_project / "main.pdf"), "%PDF-1.5 new\n");
}

// ── The output directory ──

TEST_F(WriteThroughLinksTest, theGitignoreIsNeverMadeThroughADanglingLink)
{
    auto planted = m_other / "planted";
    symlinkOrSkip(planted, m_outDir / ".gitignore");
    if (IsSkipped())
        return;

    maketex::build::ignoreInVersionControl(m_outDir);

    EXPECT_FALSE(fs::exists(planted));
}

TEST_F(WriteThroughLinksTest, mirroringNeverMakesDirectoriesThroughALink)
{
    fs::create_directories(m_project / "chapters" / "sub");
    fs::create_directories(m_project / "notes" / "sub");
    writeBinaryFile("project/chapters/sub/one.tex", "x\n");
    writeBinaryFile("project/notes/sub/two.tex", "x\n");
    symlinkOrSkip(m_other, m_outDir / "chapters");
    if (IsSkipped())
        return;

    maketex::build::mirrorSourceDirectories(m_project, m_outDir);

    EXPECT_FALSE(fs::exists(m_other / "sub"));
    // The control: the directory beside it, with no link, is mirrored.
    EXPECT_TRUE(fs::is_directory(m_outDir / "notes" / "sub"));
}

TEST_F(WriteThroughLinksTest, theBuildLockIsNeverMadeThroughALink)
{
    auto planted = m_other / "planted.lock";
    symlinkOrSkip(planted, m_outDir / ".main.lock");
    if (IsSkipped())
        return;

    {
        maketex::build::BuildLock lock(m_outDir / ".main.lock");
    }

    EXPECT_FALSE(fs::exists(planted));
}

// ── The state database ──

TEST_F(WriteThroughLinksTest, theStateDatabaseIsNeverOpenedThroughALink)
{
    auto victim = writeBinaryFile("other/victim.db", "untouched\n");
    auto planted = m_other / "planted-journal";
    symlinkOrSkip(victim, m_outDir / ".maketex.db");
    if (IsSkipped())
        return;
    symlinkOrSkip(planted, m_outDir / ".maketex.db-journal");

    {
        maketex::StateDatabase db(maketex::openDatabaseFile(
            m_outDir / ".maketex.db", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE));
        db.setJobMeta("main", "probe", "1");
    }

    EXPECT_EQ(readBytes(victim), "untouched\n");
    EXPECT_FALSE(fs::exists(planted));
    EXPECT_FALSE(fs::is_symlink(m_outDir / ".maketex.db"));
    EXPECT_TRUE(fs::is_regular_file(m_outDir / ".maketex.db"));
}

TEST_F(WriteThroughLinksTest, withoutCreateALinkedStateDatabaseIsRefused)
{
    auto victim = writeBinaryFile("other/victim.db", "untouched\n");
    symlinkOrSkip(victim, m_outDir / ".maketex.db");
    if (IsSkipped())
        return;

    EXPECT_THROW(maketex::openDatabaseFile(m_outDir / ".maketex.db", SQLite::OPEN_READWRITE), SQLite::Exception);
    EXPECT_EQ(readBytes(victim), "untouched\n");
    EXPECT_TRUE(fs::is_symlink(m_outDir / ".maketex.db"));
}

// ── The preamble format ──

TEST_F(WriteThroughLinksTest, thePreambleIsNeverWrittenThroughALink)
{
    auto tex = writeBinaryFile("project/main.tex", "\\documentclass{article}\n\\begin{document}Hi\\end{document}\n");
    auto victim = writeBinaryFile("other/victim.txt", "untouched\n");
    symlinkOrSkip(victim, m_outDir / "maketex-main-preamble.tex");
    if (IsSkipped())
        return;

    maketex::BuildOptions options { .texFile = tex, .preambleCache = true };
    options.projectRoot = m_project;
    options.texSystemRoots = std::vector<fs::path> { };
    maketex::StateDatabase stateDb(maketex::test_utils::makeMemoryDb());
    maketex::Blake3Hasher hasher;
    const std::vector<fs::path> noSystemRoots;
    std::string dumped;
    maketex::ProcessRunner fakeIni = [&](const maketex::ProcessLaunchSpec&) {
        dumped = readBytes(m_outDir / "maketex-main-preamble.tex");
        return maketex::ProcessResult { .exitCode = 1 };
    };

    (void)maketex::build::preparePreambleFormat(options, { }, m_outDir, "main", { }, stateDb, hasher, fakeIni,
        std::span<const fs::path>(noSystemRoots));

    EXPECT_EQ(readBytes(victim), "untouched\n");
    // The format was still dumped, from a file of maketex's own.
    EXPECT_NE(dumped.find("\\dump"), std::string::npos);
}

TEST_F(WriteThroughLinksTest, theEngineMemoryIsNeverWrittenThroughALink)
{
    auto victim = writeBinaryFile("other/victim.db", "untouched\n");
    symlinkOrSkip(victim, m_outDir / ".maketex.db");
    if (IsSkipped())
        return;
    maketex::BuildOptions options { .texFile = m_project / "main.tex" };

    maketex::build::saveDetectedEngine(options, maketex::EngineKind::LuaLaTeX);

    EXPECT_EQ(readBytes(victim), "untouched\n");
    EXPECT_EQ(maketex::build::loadDetectedEngine(options), maketex::EngineKind::LuaLaTeX);
}

// ── A whole build ──

// Links at every name a build writes: the state database, the lock, the
// .gitignore and the published PDF. The build succeeds, and nothing they
// lead to is touched.
TEST_F(WriteThroughLinksTest, aBuildWritesNothingThroughLinksAtItsNames)
{
    auto tex = writeBinaryFile("project/main.tex", "\\documentclass{article}\n\\begin{document}x\\end{document}\n");
    auto victimDb = writeBinaryFile("other/victim.db", "untouched\n");
    auto victimPdf = writeBinaryFile("other/victim.pdf", "untouched\n");
    symlinkOrSkip(victimDb, m_outDir / ".maketex.db");
    if (IsSkipped())
        return;
    symlinkOrSkip(victimPdf, m_project / "main.pdf");
    symlinkOrSkip(m_other / "planted.lock", m_outDir / ".main.lock");
    symlinkOrSkip(m_other / "planted.gitignore", m_outDir / ".gitignore");

    maketex::BuildOptions options;
    options.texFile = tex;
    options.engine = maketex::EngineKind::PdfLaTeX;
    options.texSystemRoots = std::vector<fs::path> { };
    options.processRunner = [&](const maketex::ProcessLaunchSpec& spec) {
        if (spec.argv.empty() || fs::path(spec.argv.front()).filename() != "pdflatex")
            return maketex::ProcessResult { .exitCode = 0 };
        std::ofstream(m_outDir / "main.fls") << "PWD " << fs::weakly_canonical(m_project).string() << "\nINPUT "
                                             << fs::weakly_canonical(tex).string() << "\n";
        std::ofstream(m_outDir / "main.aux") << "\\relax\n";
        std::ofstream(m_outDir / "main.log") << "This is pdfTeX\n";
        std::ofstream(m_outDir / "main.pdf", std::ios::binary) << "%PDF-1.5\n";
        return maketex::ProcessResult { .exitCode = 0 };
    };

    auto result = maketex::runBuild(options);

    ASSERT_TRUE(result.success) << result.lastError;
    EXPECT_EQ(readBytes(victimDb), "untouched\n");
    EXPECT_EQ(readBytes(victimPdf), "untouched\n");
    EXPECT_FALSE(fs::exists(m_other / "planted.lock"));
    EXPECT_FALSE(fs::exists(m_other / "planted.gitignore"));
    EXPECT_EQ(readBytes(m_project / "main.pdf"), "%PDF-1.5\n");
}

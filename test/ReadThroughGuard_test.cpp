// Every reader of build files goes through RegularFile with the build's
// guard. Each refusal here has a control: the same reader, unconfined,
// reads the same file, so the refusal is the guard's doing.

#include "maketex/Blake3Hasher.h"
#include "maketex/ReadGuard.h"
#include "maketex/diagnostics/SourceResolver.h"
#include "maketex/parsers/AuxParser.h"
#include "maketex/parsers/BcfParser.h"
#include "maketex/parsers/FlsParser.h"
#include "maketex/parsers/LogParser.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <regex>
#include <string>
#include <system_error>
#include <vector>

using maketex::ReadGuard;
namespace fs = std::filesystem;

namespace {

class ReadThroughGuardTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_read_through_guard_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        fs::create_directories(m_project);
        fs::create_directories(m_dir / "other");
        m_guard = ReadGuard({ m_project });
    }

    // A build file in the project that is really a file outside it, as a
    // link left in the output directory would make it. Skips the test where
    // symlinks cannot be made (Windows without the privilege).
    fs::path linkedOut(const std::string& name, const std::string& content)
    {
        auto outside = writeFile("other/" + name, content);
        std::error_code ec;
        fs::create_symlink(outside, m_project / name, ec);
        if (ec) {
            skip(ec);
            return { };
        }
        return m_project / name;
    }

    void skip(const std::error_code& ec) { GTEST_SKIP() << "cannot create symlinks here: " << ec.message(); }

    fs::path m_project;
    ReadGuard m_guard;
};

} // namespace

TEST_F(ReadThroughGuardTest, theHasher)
{
    auto path = linkedOut("main.pdf", "%PDF-1.5\n");
    if (IsSkipped())
        return;
    auto refused = maketex::Blake3Hasher { m_guard }.hashFile(path);
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), std::errc::permission_denied);
    EXPECT_TRUE(maketex::Blake3Hasher { }.hashFile(path).has_value());
}

TEST_F(ReadThroughGuardTest, theHasherInTextMode)
{
    auto path = linkedOut("fig.eps", "%%CreationDate: today\nshape\n");
    if (IsSkipped())
        return;
    std::regex stamp { "^%%CreationDate" };
    EXPECT_FALSE(maketex::Blake3Hasher { m_guard }.hashFile(path, stamp).has_value());
    EXPECT_TRUE(maketex::Blake3Hasher { }.hashFile(path, stamp).has_value());
}

TEST_F(ReadThroughGuardTest, theLogParser)
{
    auto path = linkedOut("main.log", "LaTeX Warning: Label(s) may have changed. Rerun to get cross-references right.\n");
    if (IsSkipped())
        return;
    EXPECT_FALSE(maketex::LogParser { m_guard }.parse(path).has_value());
    EXPECT_TRUE(maketex::LogParser { }.parse(path).has_value());
}

TEST_F(ReadThroughGuardTest, theFlsParser)
{
    auto path = linkedOut("main.fls", "PWD /\nINPUT /etc/hostname\n");
    if (IsSkipped())
        return;
    std::vector<fs::path> noRoots;
    EXPECT_FALSE(maketex::projectFlsParser(m_project, noRoots, m_guard).parse(path).has_value());
    EXPECT_TRUE(maketex::projectFlsParser(m_project, noRoots).parse(path).has_value());
}

TEST_F(ReadThroughGuardTest, theBcfParser)
{
    auto path = linkedOut("main.bcf", "<bcf:datasource type=\"file\">refs.bib</bcf:datasource>\n");
    if (IsSkipped())
        return;
    EXPECT_FALSE(maketex::BcfParser { m_guard }.parse(path).has_value());
    EXPECT_TRUE(maketex::BcfParser { }.parse(path).has_value());
}

// The .aux maketex names itself, not only the children it \@inputs.
TEST_F(ReadThroughGuardTest, theAuxParsersRoot)
{
    auto path = linkedOut("main.aux", "\\bibdata{refs}\n");
    if (IsSkipped())
        return;
    EXPECT_FALSE(maketex::AuxParser { m_guard }.parse(path).has_value());
    EXPECT_TRUE(maketex::AuxParser { }.parse(path).has_value());
}

TEST_F(ReadThroughGuardTest, theDiagnosticsNeitherNameNorReadAFileOutside)
{
    auto outside = writeFile("other/secret.tex", "\\usepackage{missing}\n");
    auto inside = writeFile("project/main.tex", "\\usepackage{missing}\n");
    maketex::diagnostics::FilesystemSourceResolver confined { m_guard };
    maketex::diagnostics::FilesystemSourceResolver unconfined;

    EXPECT_TRUE(confined.isFile(inside));
    EXPECT_FALSE(confined.isFile(outside));
    EXPECT_FALSE(confined.readText(outside).has_value());
    EXPECT_TRUE(unconfined.isFile(outside));
    EXPECT_EQ(unconfined.readText(outside), "\\usepackage{missing}\n");
}

#ifndef _WIN32
TEST_F(ReadThroughGuardTest, theDiagnosticsNeverOpenAFifo)
{
    maketex::test_utils::WaitingFifo fifo(m_project / "pipe.tex", "fifo content\n");
    EXPECT_FALSE(maketex::diagnostics::FilesystemSourceResolver { }.readText(fifo.path()).has_value());
    EXPECT_FALSE(fifo.openedWithin(std::chrono::milliseconds(100)));
}
#endif

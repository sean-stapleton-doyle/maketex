#include "maketex/Build.h"
#include "maketex/ReadGuard.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <system_error>

using maketex::ReadGuard;
namespace fs = std::filesystem;

namespace {

class ReadGuardTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_read_guard_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        m_tex = m_dir / "texlive";
        fs::create_directories(m_project);
        fs::create_directories(m_tex / "latex");
        fs::create_directories(m_dir / "other");
    }

    // Symlinks need a privilege on Windows that tests may not have.
    void linkOrSkip(const fs::path& target, const fs::path& link)
    {
        std::error_code ec;
        fs::create_symlink(target, link, ec);
        if (ec)
            GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    }

    fs::path m_project;
    fs::path m_tex;
};

} // namespace

TEST_F(ReadGuardTest, unconfinedAllowsAnyPath)
{
    ReadGuard guard;
    EXPECT_FALSE(guard.confined());
    EXPECT_TRUE(guard.allows(m_dir / "other" / "secret.txt"));
}

TEST_F(ReadGuardTest, confinedAllowsOnlyItsRoots)
{
    ReadGuard guard({ m_project, m_tex });

    EXPECT_TRUE(guard.confined());
    EXPECT_TRUE(guard.allows(m_project));
    EXPECT_TRUE(guard.allows(m_project / "chapters" / "one.tex")); // need not exist
    EXPECT_TRUE(guard.allows(m_tex / "latex" / "article.cls"));
    EXPECT_FALSE(guard.allows(m_dir / "other" / "secret.txt"));
    EXPECT_FALSE(guard.allows(m_project / ".." / "other" / "secret.txt"));
    EXPECT_FALSE(guard.allows(m_dir / "project2" / "main.tex")); // a shared prefix is not inside
    EXPECT_FALSE(guard.allows(m_dir));
}

TEST_F(ReadGuardTest, aLinkLeadingOutOfARootIsRefused)
{
    auto secret = m_dir / "other" / "secret.txt";
    writeFile("other/secret.txt", "s3cret\n");
    linkOrSkip(secret, m_project / "evil.tex");

    EXPECT_FALSE(ReadGuard({ m_project }).allows(m_project / "evil.tex"));
}

TEST_F(ReadGuardTest, aLinkStayingInsideARootIsAllowed)
{
    auto chapter = writeFile("project/one.tex", "One.\n");
    linkOrSkip(chapter, m_project / "link.tex");

    EXPECT_TRUE(ReadGuard({ m_project }).allows(m_project / "link.tex"));
}

TEST_F(ReadGuardTest, aBuildIsConfinedOnlyWhenItHasAProjectRoot)
{
    maketex::BuildOptions options;
    options.texFile = m_project / "main.tex";
    options.texSystemRoots = std::vector<fs::path> { m_tex };

    EXPECT_FALSE(maketex::readGuardFor(options).confined());

    options.projectRoot = m_project;
    auto guard = maketex::readGuardFor(options);
    EXPECT_TRUE(guard.allows(m_project / "main.tex"));
    EXPECT_TRUE(guard.allows(m_tex / "latex" / "article.cls"));
    EXPECT_FALSE(guard.allows(m_dir / "other" / "secret.txt"));
}

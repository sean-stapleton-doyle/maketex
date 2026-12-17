#include "CtanMirror.h"
#include "PackageTree.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>

using namespace maketex::cli;
namespace fs = std::filesystem;

TEST(PackageTree, parsesTheInstallTargets)
{
    EXPECT_EQ(parseInstallTarget("project"), InstallTarget::Project);
    EXPECT_EQ(parseInstallTarget("user"), InstallTarget::User);
    EXPECT_EQ(parseInstallTarget("system"), InstallTarget::System);
    EXPECT_EQ(parseInstallTarget("Project"), std::nullopt);
}

TEST(PackageTree, auxTreesKeepTheTreesAlreadyListed)
{
    // TeX Live pastes the value in front of the next tree, so it must end
    // with a comma. "{}" is its default.
    EXPECT_EQ(auxTreesWith("/p/texmf", ""), "/p/texmf,");
    EXPECT_EQ(auxTreesWith("/p/texmf", "{}"), "/p/texmf,");
    EXPECT_EQ(auxTreesWith("/p/texmf", "/a,/b,"), "/p/texmf,/a,/b,");
    EXPECT_EQ(auxTreesWith("/p/texmf", "/a"), "/p/texmf,/a,");
}

TEST(PackageTree, takesTheFirstOfSeveralUserTrees)
{
    EXPECT_EQ(firstTree("/home/a/texmf"), fs::path("/home/a/texmf"));
    EXPECT_EQ(firstTree("{/home/a/texmf,/shared}"), fs::path("/home/a/texmf"));
    EXPECT_TRUE(firstTree("").empty());
}

TEST(PackageTree, pathsKpathseaCannotListAreRefused)
{
    EXPECT_TRUE(isSearchablePath("/home/a/my thesis/.maketex/texmf"));
    EXPECT_FALSE(isSearchablePath("/home/a/draft, final/.maketex/texmf"));
    EXPECT_FALSE(isSearchablePath("/home/a/{x}/.maketex/texmf"));
    EXPECT_FALSE(isSearchablePath("/home/$a/.maketex/texmf"));
}

class RepositoryTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_repository_test"; }
};

TEST_F(RepositoryTest, readsTheRepositoryATreeUses)
{
    fs::create_directories(m_dir / "tlpkg");
    writeFile("tlpkg/texlive.tlpdb",
        "name 00texlive.config\r\ncategory TLCore\r\n\r\n"
        "name 00texlive.installation\r\ndepend opt_location:https://mirror.ctan.org/systems/texlive/tlnet\r\n");
    auto repository = configuredRepository(m_dir);
    EXPECT_EQ(repository, "https://mirror.ctan.org/systems/texlive/tlnet");
    EXPECT_TRUE(isCtanRedirector(repository));
    EXPECT_FALSE(isCtanRedirector("https://mirrors.example.edu/texlive/tlnet"));
    EXPECT_TRUE(configuredRepository(m_dir / "none").empty());
}

#ifndef _WIN32
// Stand-ins for TeX Live's programs, first on PATH.
class StubbedProgramsTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_stubs_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        const char* path = std::getenv("PATH");
        m_savedPath = path ? path : "";
        maketex::test_utils::setEnv("PATH", (m_dir / "bin").string() + ":" + m_savedPath);
        m_destination = { .target = InstallTarget::Project, .projectTree = m_dir / "project" };
    }

    void TearDown() override
    {
        maketex::test_utils::setEnv("PATH", m_savedPath);
        TempDirFixture::TearDown();
    }

    void stub(const std::string& name, const std::string& body)
    {
        fs::create_directories(m_dir / "bin");
        std::ofstream(m_dir / "bin" / name) << "#!/bin/sh\n"
                                            << body << "\n";
        fs::permissions(m_dir / "bin" / name, fs::perms::owner_all);
    }

    std::string calls() const
    {
        std::ifstream in(m_dir / "calls");
        return { std::istreambuf_iterator<char>(in), { } };
    }

    std::string record(const std::string& what) const
    {
        return "echo \"" + what + "\" >> '" + (m_dir / "calls").string() + "'";
    }

    std::string m_savedPath;
    InstallDestination m_destination;
    std::ostringstream m_log;
};

class FontMapTest : public StubbedProgramsTest {
protected:
    void SetUp() override
    {
        StubbedProgramsTest::SetUp();
        stub("updmap-user", record("$TEXMFVAR|$TEXMFAUXTREES"));
        stub("kpsewhich", "echo /home/a/config");
    }

    fs::path mapOf(const std::string& tree)
    {
        fs::create_directories(m_dir / tree / "fonts/map/pdftex/updmap");
        return writeFile(tree + "/fonts/map/pdftex/updmap/pdftex.map", "cmr10 CMR10 <cmr10.pfb\n");
    }
};

TEST_F(FontMapTest, aNewerSystemMapRebuildsTheProjectsOnce)
{
    auto project = mapOf("project");
    auto system = mapOf("system");
    fs::last_write_time(project, fs::last_write_time(system) - std::chrono::hours(1));

    refreshFontMaps(m_destination, { m_dir / "system", m_dir / "project" }, m_log);
    refreshFontMaps(m_destination, { m_dir / "system", m_dir / "project" }, m_log);

    // Written into the project, with the user's own settings still read.
    const auto tree = (m_dir / "project").string();
    EXPECT_EQ(calls(), tree + "|" + tree + ",/home/a/config,\n");
}

TEST_F(FontMapTest, aProjectWithoutFontsHasNothingToRebuild)
{
    mapOf("system");
    refreshFontMaps(m_destination, { m_dir / "system" }, m_log);
    EXPECT_TRUE(calls().empty());
}

TEST_F(FontMapTest, saysWhenTheMapCannotBeRebuilt)
{
    auto project = mapOf("project");
    fs::last_write_time(project, fs::last_write_time(mapOf("system")) - std::chrono::hours(1));
    stub("updmap-user", "echo broken map; exit 1");
    refreshFontMaps(m_destination, { m_dir / "system" }, m_log);
    EXPECT_NE(m_log.str().find("broken map"), std::string::npos) << m_log.str();
    EXPECT_NE(m_log.str().find("could not refresh"), std::string::npos) << m_log.str();
}

class InstallIntoTreeTest : public StubbedProgramsTest {
protected:
    void SetUp() override
    {
        StubbedProgramsTest::SetUp();
        stub("kpsewhich", "exit 1"); // no repository to look up
        m_tree = m_dir / ".maketex" / "texmf";
    }

    fs::path m_tree;
};

TEST_F(InstallIntoTreeTest, showsWhatTlmgrSaidWhenItFails)
{
    stub("tlmgr", "echo cannot set up; exit 1");
    EXPECT_FALSE(installIntoTree({ "a" }, m_tree, { }, m_log).succeeded);
    EXPECT_NE(m_log.str().find("cannot set up"), std::string::npos) << m_log.str();

    fs::create_directories(m_tree / "tlpkg");
    writeFile(".maketex/texmf/tlpkg/texlive.tlpdb", "name 00texlive.installation\n");
    stub("tlmgr", "echo no such package; exit 1");
    EXPECT_FALSE(installIntoTree({ "a" }, m_tree, { }, m_log).succeeded);
    EXPECT_NE(m_log.str().find("no such package"), std::string::npos) << m_log.str();
}

TEST_F(InstallIntoTreeTest, neverWritesThroughALinkThatCameWithTheProject)
{
    stub("tlmgr", record("$*"));
    fs::create_directories(m_tree); // not even set up as a tree yet
    fs::create_directories(m_dir / "elsewhere");
    fs::create_directory_symlink(m_dir / "elsewhere", m_tree / "tex");

    EXPECT_FALSE(installIntoTree({ "a" }, m_tree, { }, m_log).succeeded);
    EXPECT_NE(m_log.str().find("tex links outside the project"), std::string::npos) << m_log.str();
    EXPECT_TRUE(calls().empty());
}

TEST_F(InstallIntoTreeTest, saysWhenTlmgrCannotRun)
{
    maketex::test_utils::setEnv("PATH", (m_dir / "bin").string());
    EXPECT_FALSE(installIntoTree({ "a" }, m_tree, { }, m_log).succeeded);
    EXPECT_NE(m_log.str().find("cannot run tlmgr"), std::string::npos) << m_log.str();
}

class MirrorTest : public StubbedProgramsTest {
protected:
    void SetUp() override
    {
        StubbedProgramsTest::SetUp();
        stub("kpsewhich", "echo '" + m_dir.string() + "'");
        fs::create_directories(m_dir / "tlpkg");
    }

    void useRepository(const std::string& url)
    {
        writeFile("tlpkg/texlive.tlpdb", "name 00texlive.installation\ndepend opt_location:" + url + "\n");
    }
};

TEST_F(MirrorTest, asksAgainUntilAMirrorAnswers)
{
    stub("curl", record("try") + "; [ $(wc -l < '" + (m_dir / "calls").string() + "') -ge 3 ] || exit 28\n"
                                                                                  "printf https://mirror.example/tlnet/tlpkg/texlive.tlpdb.sha512");
    useRepository("https://mirror.ctan.org/systems/texlive/tlnet");
    EXPECT_EQ(repositoryArguments(),
        (std::vector<std::string> { "--repository", "https://mirror.example/tlnet" }));
    EXPECT_EQ(calls(), "try\ntry\ntry\n");
}

TEST_F(MirrorTest, leavesItToTlmgrWhenNothingAnswers)
{
    stub("curl", "exit 6");
    EXPECT_FALSE(findMirror());
    maketex::test_utils::setEnv("PATH", (m_dir / "none").string());
    EXPECT_FALSE(findMirror()); // no curl
}

TEST_F(MirrorTest, aChosenRepositoryIsKept)
{
    stub("curl", record("try"));
    useRepository("https://texlive.example.edu/tlnet");
    EXPECT_TRUE(repositoryArguments().empty()); // tlmgr reads it itself
    EXPECT_EQ(repositoryArguments(/*forUserTree=*/true),
        (std::vector<std::string> { "--repository", "https://texlive.example.edu/tlnet" }));

    useRepository("https://a.example/tlnet#main https://b.example/extra#extra");
    EXPECT_TRUE(repositoryArguments(/*forUserTree=*/true).empty());
    useRepository("");
    EXPECT_TRUE(repositoryArguments(/*forUserTree=*/true).empty());
    EXPECT_TRUE(calls().empty());
}
#endif

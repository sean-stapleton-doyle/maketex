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
// updmap-user and kpsewhich stand-ins on PATH; updmap-user records its calls.
class FontMapTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_fontmap_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        stub("updmap-user", "echo \"$TEXMFVAR|$TEXMFAUXTREES\" >> '" + (m_dir / "calls").string() + "'");
        stub("kpsewhich", "echo /home/a/config");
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

    fs::path mapOf(const std::string& tree)
    {
        fs::create_directories(m_dir / tree / "fonts/map/pdftex/updmap");
        return writeFile(tree + "/fonts/map/pdftex/updmap/pdftex.map", "cmr10 CMR10 <cmr10.pfb\n");
    }

    std::string calls() const
    {
        std::ifstream in(m_dir / "calls");
        return { std::istreambuf_iterator<char>(in), { } };
    }

    std::string m_savedPath;
    InstallDestination m_destination;
    std::ostringstream m_log;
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
#endif

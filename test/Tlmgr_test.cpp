#include "PackageHints.h"
#include "Tlmgr.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

using namespace maketex::cli;
using namespace std::chrono_literals;
using maketex::Diagnostic;
namespace fs = std::filesystem;
using Kind = TlmgrFailure::Kind;

// The messages below are tlmgr.pl's own (TeX Live 2026).

TEST(TlmgrFailureTest, readsTheYearsOfARepositoryForAnotherRelease)
{
    auto older = tlmgrFailure("tlmgr: Local TeX Live (2025) is older than remote repository (2026).\n"
                              "Cross release updates are only supported with\n");
    EXPECT_EQ(older.kind, Kind::OtherRelease);
    EXPECT_EQ(older.localYear, 2025);
    EXPECT_EQ(older.repositoryYear, 2026);
    EXPECT_EQ(older.detail, "this TeX Live (2025) is older than its package repository (2026)");

    auto outOfRange = tlmgrFailure("tlmgr: The TeX Live versions supported by the repository\r\nhttps://x.example/tlnet\r\n"
                                   "  (2025--2026)\r\ndo not include the version of the local installation\r\n  (2023).\r\n");
    EXPECT_EQ(outOfRange.kind, Kind::OtherRelease);
    EXPECT_EQ(outOfRange.localYear, 2023);
    EXPECT_EQ(outOfRange.repositoryYear, 2026);

    auto stale = tlmgrFailure("The TeX Live versions of the local installation\nand the repository are not compatible:\n"
                              "      local: 2026\n repository: 2025 (https://x.example/tlnet)\n");
    EXPECT_EQ(stale.kind, Kind::OtherRelease);
    EXPECT_EQ(stale.detail, "this TeX Live (2026) is newer than its package repository (2025)");
    EXPECT_NE(repositoryHint(stale).find("tlmgr option repository ctan"), std::string::npos);
}

TEST(TlmgrFailureTest, tellsAnUnreachableRepositoryFromOtherFailures)
{
    EXPECT_EQ(tlmgrFailure("Cannot load TeX Live database from https://x.example/tlnet\n").kind, Kind::Unreachable);

    auto other = tlmgrFailure("tlmgr: package repository https://x.example (verified)\n"
                              "You don't have permission: tlpkg/ is not writable.\n"
                              "tlmgr: An error has occurred. See above messages. Exiting.\n");
    EXPECT_EQ(other.kind, Kind::Failed);
    EXPECT_EQ(other.detail, "You don't have permission: tlpkg/ is not writable.");
    EXPECT_EQ(tlmgrFailure("").detail, "tlmgr failed without saying why");
}

TEST(TlmgrFailureTest, keepsTheLastLinesForTheReport)
{
    std::string output;
    for (int i = 1; i <= 30; ++i)
        output += "line " + std::to_string(i) + "\n";
    auto kept = lastLines(output);
    EXPECT_TRUE(kept.starts_with("line 11\n")) << kept;
    EXPECT_TRUE(kept.ends_with("line 30")) << kept;
    EXPECT_EQ(lastLines("one\ntwo\n"), "one\ntwo");
    EXPECT_EQ(lastLines(""), "");
}

#ifndef _WIN32
namespace {

class TlmgrTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_tlmgr_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        fs::create_directories(m_dir / "bin");
        stub("kpsewhich", "case \"$1\" in *TEXMFROOT) echo /opt/fake-texlive ;; *) exit 1 ;; esac");
        m_path.emplace("PATH", (m_dir / "bin").string() + ":/usr/bin:/bin");
        // Where addInstallHints keeps its cache.
        m_cache.emplace("XDG_CACHE_HOME", (m_dir / "cache").string());
        forgetFailedLookups();
    }

    void TearDown() override
    {
        m_cache.reset();
        m_path.reset();
        TempDirFixture::TearDown();
    }

    void stub(const std::string& name, const std::string& body)
    {
        std::ofstream(m_dir / "bin" / name) << "#!/bin/sh\necho x >> '" << (m_dir / name).string() << ".calls'\n"
                                            << body << "\n";
        fs::permissions(m_dir / "bin" / name, fs::perms::owner_all);
    }

    int tlmgrCalls() const
    {
        std::ifstream in(m_dir / "tlmgr.calls");
        int count = 0;
        for (std::string line; std::getline(in, line);)
            ++count;
        return count;
    }

    std::optional<maketex::test_utils::ScopedEnv> m_path;
    std::optional<maketex::test_utils::ScopedEnv> m_cache;
};

} // namespace

TEST_F(TlmgrTest, aTimeoutIsReportedAsOne)
{
    stub("tlmgr", "echo started; sleep 60");
    auto run = runTlmgr({ "install", "a" }, { .timeout = 1s });
    ASSERT_FALSE(run.has_value());
    EXPECT_EQ(run.error().kind, Kind::TimedOut);
    EXPECT_TRUE(run.error().interrupted);
    EXPECT_EQ(run.error().detail, "tlmgr did not finish within 1 second, so maketex stopped it");
}

TEST_F(TlmgrTest, aFailedLookupIsTriedAgainLater)
{
    stub("tlmgr", "echo 'Cannot load TeX Live database from https://x.example' >&2; exit 1");
    int failures = 0;
    auto onFailure = [&](const TlmgrFailure& failure) {
        EXPECT_EQ(failure.kind, Kind::Unreachable);
        ++failures;
    };
    auto lookup = tlmgrLookup(m_dir / "lookups", { .onFailure = onFailure });
    EXPECT_EQ(lookup("foo.sty"), std::nullopt);
    EXPECT_EQ(lookup("foo.sty"), std::nullopt);
    EXPECT_EQ(tlmgrCalls(), 1); // not once per use
    EXPECT_EQ(failures, 2);

    // Back online.
    stub("tlmgr", "echo 'foo:'");
    EXPECT_EQ(lookup("foo.sty"), std::nullopt);
    EXPECT_EQ(tlmgrLookup(m_dir / "lookups", { .retryAfter = 0ms })("foo.sty"), "foo");
}

TEST_F(TlmgrTest, forgettingFailedLookupsTriesThemAtOnce)
{
    stub("tlmgr", "exit 1");
    auto lookup = tlmgrLookup(m_dir / "lookups");
    EXPECT_EQ(lookup("foo.sty"), std::nullopt);
    stub("tlmgr", "echo 'foo:'");
    forgetFailedLookups();
    EXPECT_EQ(lookup("foo.sty"), "foo");
}

TEST_F(TlmgrTest, aStoppedLookupDoesNotCountAsFailed)
{
    stub("tlmgr", "echo 'foo:'");
    std::stop_source source;
    source.request_stop();
    EXPECT_EQ(tlmgrLookup(m_dir / "lookups", { .stop = source.get_token() })("foo.sty"), std::nullopt);
    EXPECT_EQ(tlmgrCalls(), 0);
    EXPECT_EQ(tlmgrLookup(m_dir / "lookups")("foo.sty"), "foo");
}

TEST_F(TlmgrTest, theHintSaysWhyAPackageCouldNotBeLookedUp)
{
    stub("tlmgr", "echo 'Local TeX Live (2025) is older than remote repository (2026).' >&2; exit 1");
    std::vector<Diagnostic> diagnostics { { .category = "missing-file", .missingFile = "maketexobscure.sty" } };
    addInstallHints(diagnostics);
    EXPECT_NE(diagnostics[0].hint.find("this TeX Live (2025) is older than its package repository (2026)"),
        std::string::npos)
        << diagnostics[0].hint;
    EXPECT_NE(diagnostics[0].hint.find("/2025/tlnet-final"), std::string::npos) << diagnostics[0].hint;
}
#endif

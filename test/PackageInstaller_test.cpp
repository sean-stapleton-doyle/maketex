#include "PackageInstaller.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using maketex::Diagnostic;
using maketex::cli::InstallCapability;
using maketex::cli::installCapability;
using maketex::cli::InstallDestination;
using maketex::cli::InstallHistory;
using maketex::cli::installMissingPackages;
using maketex::cli::installPackages;
using maketex::cli::InstallPolicy;
using maketex::cli::InstallReport;
using maketex::cli::InstallTarget;
using maketex::cli::PackageLookup;
using maketex::cli::parseSelfUpdateListing;
using maketex::cli::planInstall;
using maketex::cli::recoverFailedInstall;
using maketex::cli::TexDistribution;
using maketex::cli::TlmgrFailure;
using maketex::cli::tlmgrSelfUpdatePending;
namespace fs = std::filesystem;

namespace {

Diagnostic missing(std::string file, std::string category = "missing-file")
{
    return Diagnostic { .category = std::move(category), .missingFile = std::move(file) };
}

PackageLookup noLookup()
{
    return [](const std::string&) { return std::optional<std::string> { }; };
}

// A fake TeX Live: `kpsewhich -var-value=TEXMFROOT` answers with a temp
// directory whose permissions the test controls.
class FakeTexTreeTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_installer_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_root = m_dir / "texlive";
        fs::create_directories(m_root / "tlpkg");
        fs::create_directories(m_root / "texmf-dist");
        fs::create_directories(m_dir / "bin");
#ifdef _WIN32
        std::ofstream(m_dir / "bin" / "kpsewhich.bat") << "@echo " << m_root.string() << "\n";
#else
        auto kpsewhich = m_dir / "bin" / "kpsewhich";
        std::ofstream(kpsewhich) << "#!/bin/sh\necho " << m_root.string() << "\n";
        fs::permissions(kpsewhich, fs::perms::owner_all);
#endif
        const char* path = std::getenv("PATH");
        m_savedPath = path ? path : "";
        maketex::test_utils::setEnv("PATH", (m_dir / "bin").string() + maketex::test_utils::kPathListSeparator + m_savedPath);
    }

    void TearDown() override
    {
        maketex::test_utils::setEnv("PATH", m_savedPath);
        fs::permissions(m_root / "tlpkg", fs::perms::owner_all);
        TempDirFixture::TearDown();
    }

    void makeTreeReadOnly()
    {
        fs::permissions(m_root / "tlpkg", fs::perms::owner_read | fs::perms::owner_exec);
    }

    fs::path m_root;
    std::string m_savedPath;
};

} // namespace

TEST(PlanInstall, resolvesPackagesAndDeduplicates)
{
    auto plan = planInstall({ missing("minted.sty"), missing("minted.sty"),
                                missing("biber", "missing-tool"), missing("makeglossaries", "missing-tool"),
                                missing("glossaries.sty") },
        noLookup());
    EXPECT_EQ(plan.packages, (std::vector<std::string> { "minted", "biber", "glossaries" }));
    EXPECT_TRUE(plan.unresolved.empty());
}

TEST(PlanInstall, nonTexAndUserFilesAreNotInstalled)
{
    auto plan = planInstall({ missing("pygmentize", "missing-tool"), missing("chapter.tex"),
                                missing("obscure.sty") },
        noLookup());
    EXPECT_TRUE(plan.packages.empty());
    // chapter.tex is the user's own file: not even "unresolved".
    EXPECT_EQ(plan.unresolved, (std::vector<std::string> { "pygmentize", "obscure.sty" }));
}

TEST(InstallCapability, onlyTexLiveCanInstall)
{
    EXPECT_EQ(installCapability(TexDistribution::Debian, true).access,
        InstallCapability::Access::Unavailable);
    EXPECT_EQ(installCapability(TexDistribution::MiKTeX, true).access,
        InstallCapability::Access::Unavailable);
}

TEST_F(FakeTexTreeTest, writableTreeInstallsDirectly)
{
    EXPECT_EQ(installCapability(TexDistribution::TexLive, false).access,
        InstallCapability::Access::Direct);
}

TEST_F(FakeTexTreeTest, rootOwnedTreeNeedsATerminalForSudo)
{
#ifdef _WIN32
    GTEST_SKIP() << "Windows has no sudo, and mode bits cannot make a directory unwritable";
#endif
    if (maketex::test_utils::runningAsRoot())
        GTEST_SKIP() << "root can write anywhere";
    makeTreeReadOnly();
    const InstallDestination system { .target = InstallTarget::System };
    EXPECT_EQ(installCapability(TexDistribution::TexLive, true, system).access,
        InstallCapability::Access::Sudo);
    auto noTerminal = installCapability(TexDistribution::TexLive, false, system);
    EXPECT_EQ(noTerminal.access, InstallCapability::Access::Unavailable);
    EXPECT_NE(noTerminal.reason.find("chown"), std::string::npos) << noTerminal.reason;

    // Without a choice, the user's own tree: it needs no root.
    auto unset = installCapability(TexDistribution::TexLive, false);
    EXPECT_EQ(unset.access, InstallCapability::Access::Tree);
    EXPECT_FALSE(unset.tree.empty());
    EXPECT_NE(unset.reason.find("chown"), std::string::npos) << unset.reason;
}

TEST_F(FakeTexTreeTest, aChosenTreeIsUsedEvenWhenTheInstallationIsWritable)
{
    auto user = installCapability(TexDistribution::TexLive, false, { .target = InstallTarget::User });
    EXPECT_EQ(user.access, InstallCapability::Access::Tree);

    auto project = installCapability(TexDistribution::TexLive, false,
        { .target = InstallTarget::Project, .projectTree = m_dir / "p" });
    EXPECT_EQ(project.access, InstallCapability::Access::Tree);
    EXPECT_EQ(project.tree, m_dir / "p");
}

// ── tlmgr that must update itself first ──────────────────────────────────────
// A TeX Live older than its package repository: tlmgr refuses every install
// ("tlmgr itself needs to be updated") until `tlmgr update --self` runs.

namespace {

class OutdatedTlmgrTest : public FakeTexTreeTest {
protected:
    void SetUp() override
    {
        FakeTexTreeTest::SetUp();
        writeTlmgr(true);
    }

    // outdated: refuse installs until `update --self` has run; otherwise
    // fail every install for an unrelated reason.
    void writeTlmgr(bool outdated)
    {
        auto updated = (m_dir / "updated").string();
        auto calls = (m_dir / "calls").string();
#ifdef _WIN32
        // tlmgr.bat, as TeX Live ships it on Windows. cmd hands a batch
        // file its arguments quoted: %~1 is the argument without them.
        std::ofstream(m_dir / "bin" / "tlmgr.bat")
            << "@echo off\nsetlocal\n"
            << "set \"a1=%~1\"\nset \"a2=%~2\"\nset \"line=\"\n"
            << ":collect\nif \"%~1\"==\"\" goto record\n"
            << "if defined line (set \"line=%line% %~1\") else (set \"line=%~1\")\n"
            << "shift\ngoto collect\n"
            << ":record\n>>\"" << calls << "\" echo %line%\n"
            << "if \"%a1%\"==\"--machine-readable\" goto list\n"
            << "if \"%a1% %a2%\"==\"update --self\" goto selfupdate\n"
            << "if \"%a1%\"==\"install\" goto install\n"
            << "exit /b 1\n"
            << ":list\necho location-url\thttps://example.org\necho end-of-header\n"
            << (outdated ? "if not exist \"" + updated + "\" echo texlive.infra\tu\t1\t2\n" : std::string())
            << "echo end-of-updates\nexit /b 0\n"
            << ":selfupdate\ntype nul > \"" << updated << "\"\nexit /b 0\n"
            << ":install\n"
            << (outdated ? "if exist \"" + updated + "\" exit /b 0\necho tlmgr itself needs to be updated.\n"
                         : std::string("echo cannot reach the repository\n"))
            << "exit /b 1\n";
#else
        auto tlmgr = m_dir / "bin" / "tlmgr";
        // The self-update listing tlmgr prints with --machine-readable.
        const std::string listing = "    echo 'location-url\thttps://example.org'\n"
                                    "    echo 'end-of-header'\n"
            + (outdated ? "    [ -f '" + updated + "' ] || printf 'texlive.infra\\tu\\t1\\t2\\n'\n"
                        : std::string())
            + "    echo 'end-of-updates'\n";
        std::ofstream(tlmgr)
            << "#!/bin/sh\n"
            << "echo \"$*\" >> '" << calls << "'\n"
            << "case \"$*\" in\n"
            << "  '--machine-readable update --list --self')\n"
            << listing << "    exit 0 ;;\n"
            << "  'update --self'|'sudo update --self') touch '" << updated << "'; exit 0 ;;\n"
            << "  install*)\n"
            << (outdated
                       ? "    [ -f '" + updated + "' ] && exit 0\n"
                                                  "    echo 'tlmgr itself needs to be updated.'\n"
                       : std::string("    echo 'cannot reach the repository'\n"))
            << "    exit 1 ;;\n"
            << "esac\n";
        fs::permissions(tlmgr, fs::perms::owner_all);
#endif
    }

    std::vector<std::string> calls() const
    {
        std::ifstream in(m_dir / "calls");
        std::vector<std::string> lines;
        for (std::string line; std::getline(in, line);)
            lines.push_back(line);
        return lines;
    }

    InstallPolicy policy(bool answer)
    {
        return InstallPolicy {
            .interactive = true,
            .confirm = [this, answer](const std::string& q) {
                m_questions.push_back(q);
                return answer;
            },
        };
    }

    std::vector<std::string> m_questions;
    std::ostringstream m_log;
};

} // namespace

#ifndef _WIN32
TEST_F(OutdatedTlmgrTest, aFailedInstallsOutputCannotSendTheTerminalEscapes)
{
    // Sets the window title as it fails.
    auto tlmgr = m_dir / "bin" / "tlmgr";
    std::ofstream(tlmgr) << "#!/bin/sh\nprintf 'failed\\033]0;pwned\\007\\n'\nexit 1\n";
    fs::permissions(tlmgr, fs::perms::owner_all);

    EXPECT_FALSE(installPackages({ "enumitem" }, { InstallCapability::Access::Direct, { } }, m_log).succeeded);
    EXPECT_EQ(m_log.str().find('\x1b'), std::string::npos) << m_log.str();
    EXPECT_NE(m_log.str().find("failed\\x1b]0;pwned\\x07"), std::string::npos) << m_log.str();
}
#endif

TEST_F(OutdatedTlmgrTest, offersTheSelfUpdateThenInstalls)
{
    auto r = recoverFailedInstall({ "enumitem" }, { InstallCapability::Access::Direct, { } }, policy(true), { .detail = "refused" }, m_log);
    EXPECT_TRUE(r.installed);
    EXPECT_EQ(r.note.message, "updated tlmgr (tlmgr update --self), then installed enumitem");
    ASSERT_EQ(m_questions.size(), 1u);
    EXPECT_NE(m_questions[0].find("Run `tlmgr update --self` now?"), std::string::npos) << m_questions[0];
    EXPECT_EQ(calls(), (std::vector<std::string> { "--machine-readable update --list --self", "update --self", "install enumitem" }));
}

TEST_F(OutdatedTlmgrTest, declinedUpdateSaysWhatToRun)
{
    auto r = recoverFailedInstall({ "enumitem" }, { InstallCapability::Access::Sudo, { } }, policy(false), { }, m_log);
    EXPECT_FALSE(r.installed);
    EXPECT_EQ(r.note.message,
        "tlmgr must update itself before it can install enumitem");
    EXPECT_EQ(r.note.hint, "run `sudo tlmgr update --self`, then build again");
    EXPECT_EQ(calls(), (std::vector<std::string> { "--machine-readable update --list --self" }));
}

TEST_F(OutdatedTlmgrTest, withoutATerminalNothingIsAsked)
{
    auto quiet = policy(true);
    quiet.interactive = false;
    auto r = recoverFailedInstall({ "enumitem", "xcolor" }, { InstallCapability::Access::Direct, { } }, quiet, { }, m_log);
    EXPECT_FALSE(r.installed);
    EXPECT_TRUE(m_questions.empty());
    EXPECT_EQ(r.note.message,
        "tlmgr must update itself before it can install enumitem xcolor");
    EXPECT_EQ(r.note.hint, "run `tlmgr update --self`, then build again");
}

TEST_F(OutdatedTlmgrTest, otherInstallFailuresAreReportedAsBefore)
{
    writeTlmgr(false);
    auto r = recoverFailedInstall({ "enumitem" }, { InstallCapability::Access::Direct, { } }, policy(true), { .detail = "refused" }, m_log);
    EXPECT_FALSE(r.installed);
    EXPECT_TRUE(m_questions.empty());
    EXPECT_EQ(r.note.message, "could not install enumitem: refused");
    EXPECT_EQ(r.note.hint, "fix the problem tlmgr reported, then build again");
}

TEST_F(OutdatedTlmgrTest, selfUpdatePendingAsksTheRepository)
{
    EXPECT_EQ(tlmgrSelfUpdatePending(), true);
    writeTlmgr(false);
    EXPECT_EQ(tlmgrSelfUpdatePending(), false);
}

#ifndef _WIN32
// ── installs that fail, hang or are stopped ──────────────────────────────────

namespace {

class FailingTlmgrTest : public OutdatedTlmgrTest {
protected:
    void stub(const std::string& body)
    {
        auto tlmgr = m_dir / "bin" / "tlmgr";
        std::ofstream(tlmgr) << "#!/bin/sh\necho \"$*\" >> '" << (m_dir / "calls").string() << "'\n"
                             << body << "\n";
        fs::permissions(tlmgr, fs::perms::owner_all);
    }

    InstallReport install(std::stop_token stop = { })
    {
        return installMissingPackages({ "enumitem" }, TexDistribution::TexLive,
            { .requested = true, .stop = std::move(stop) }, m_log);
    }
};

} // namespace

TEST_F(FailingTlmgrTest, aRepositoryForALaterYearPointsToTheFrozenOne)
{
    stub("echo 'tlmgr: Local TeX Live (2025) is older than remote repository (2026).' >&2; exit 1");
    auto report = install();
    ASSERT_EQ(report.notes.size(), 1u);
    EXPECT_EQ(report.notes[0].message,
        "could not install enumitem: this TeX Live (2025) is older than its package repository (2026)");
    EXPECT_NE(report.hints["enumitem"].find("upgrade TeX Live"), std::string::npos) << report.hints["enumitem"];
    EXPECT_NE(report.hints["enumitem"].find("tlmgr option repository "
                                            "https://ftp.math.utah.edu/pub/tex/historic/systems/texlive/2025/tlnet-final"),
        std::string::npos)
        << report.hints["enumitem"];
    // The reason is known: tlmgr is not asked whether it needs an update.
    EXPECT_EQ(calls(), (std::vector<std::string> { "install enumitem" }));

    auto pending = tlmgrSelfUpdatePending();
    ASSERT_FALSE(pending.has_value());
    EXPECT_EQ(pending.error().kind, TlmgrFailure::Kind::OtherRelease);
}

TEST_F(FailingTlmgrTest, theNoteHoldsWhatTlmgrSaid)
{
    stub("echo 'tlmgr install: package enumitem not present in repository.' >&2\n"
         "echo 'tlmgr: An error has occurred. See above messages. Exiting.' >&2; exit 1");
    auto report = install();
    ASSERT_EQ(report.notes.size(), 1u);
    EXPECT_EQ(report.notes[0].message,
        "could not install enumitem: tlmgr install: package enumitem not present in repository.");
    EXPECT_NE(report.notes[0].rawContext.find("An error has occurred"), std::string::npos);
    EXPECT_EQ(report.hints["enumitem"].find("--install-missing"), std::string::npos);
}

TEST_F(FailingTlmgrTest, aStopEndsTlmgrAndSaysWhatMayBeIncomplete)
{
    stub("sleep 60");
    std::stop_source source;
    std::jthread stopper([&] {
        // Once tlmgr runs.
        for (int i = 0; i < 200 && calls().empty(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        source.request_stop();
    });
    const auto start = std::chrono::steady_clock::now();
    auto report = install(source.get_token());
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(30));

    ASSERT_EQ(report.notes.size(), 1u);
    EXPECT_EQ(report.notes[0].severity, Diagnostic::Severity::Warning);
    EXPECT_EQ(report.notes[0].message,
        "could not install enumitem: tlmgr was stopped before it finished; enumitem may be incomplete");
    EXPECT_EQ(report.hints["enumitem"], "to finish or repair it: tlmgr install --reinstall enumitem");
    // Not followed by a check for updates.
    EXPECT_EQ(calls(), (std::vector<std::string> { "install enumitem" }));

    // Already stopped: tlmgr never starts, so nothing can be incomplete.
    auto late = install(source.get_token());
    EXPECT_EQ(late.notes.at(0).message, "could not install enumitem: stopped before tlmgr ran");
    EXPECT_EQ(calls().size(), 1u);
}

TEST_F(FailingTlmgrTest, anInstallThatIsNotPossibleSaysWhatToRun)
{
    if (maketex::test_utils::runningAsRoot())
        GTEST_SKIP() << "root can write anywhere";
    makeTreeReadOnly();
    auto report = installMissingPackages({ "enumitem" }, TexDistribution::TexLive,
        { .requested = true, .destination = { .target = InstallTarget::System } }, m_log);
    ASSERT_EQ(report.notes.size(), 1u);
    EXPECT_NE(report.notes[0].message.find("is not writable"), std::string::npos) << report.notes[0].message;
    EXPECT_EQ(report.hints["enumitem"], "install it: sudo tlmgr install enumitem");
}
#endif

TEST(InstallHistoryTest, aFailureIsLeftAloneForAWhile)
{
    InstallHistory history;
    const auto start = InstallHistory::Clock::now();
    history.add("enumitem", { .hint = "fix it" }, start);
    ASSERT_NE(history.recent("enumitem", start), nullptr);
    EXPECT_EQ(history.recent("enumitem", start)->hint, "fix it");
    EXPECT_EQ(history.recent("other", start), nullptr);
    EXPECT_EQ(history.recent("enumitem", start + maketex::cli::kTlmgrRetryAfter), nullptr);
    history.clear();
    EXPECT_EQ(history.recent("enumitem", start), nullptr);
}

TEST(SelfUpdateListing, readsThePendingUpdatesBetweenTheMarkers)
{
    // Real output from an up-to-date BasicTeX 2026.
    EXPECT_EQ(parseSelfUpdateListing("location-url\thttps://mirror.example/tlnet\n"
                                     "total-bytes\t0\nend-of-header\nend-of-updates\n"),
        false);
    EXPECT_EQ(parseSelfUpdateListing("total-bytes\t812\nend-of-header\n"
                                     "texlive.infra\tu\t77000\t77450\t812\t-\t-\tupdate\n"
                                     "end-of-updates\n"),
        true);
    // tlmgr on Windows (Perl) ends its lines with \r\n.
    EXPECT_EQ(parseSelfUpdateListing("total-bytes\t0\r\nend-of-header\r\nend-of-updates\r\n"), false);
    EXPECT_EQ(parseSelfUpdateListing("end-of-header\r\ntexlive.infra\tu\t1\t2\r\nend-of-updates\r\n"), true);
    EXPECT_EQ(parseSelfUpdateListing("tlmgr: cannot contact the repository\n"), std::nullopt);
    EXPECT_EQ(parseSelfUpdateListing("end-of-header\ntruncated"), std::nullopt);
}

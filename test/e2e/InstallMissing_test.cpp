// Installing missing packages, with a fake tlmgr standing in for TeX Live's
// package manager and a fake TeX tree whose ownership the test controls.
// The engines and kpsewhich stay real; only `kpsewhich -var-value=TEXMFROOT`
// is answered by the fake.

#include "E2eSupport.h"

using namespace maketex::e2e;
namespace fs = std::filesystem;

namespace {

class InstallMissingTest : public E2eTest {
protected:
    void SetUp() override
    {
        E2eTest::SetUp();
        if (IsSkipped())
            return;
        if (!maketex::integration::hasProgram("kpsewhich"))
            GTEST_SKIP() << "not installed: kpsewhich";

        m_root = m_sandbox / "texlive";
        fs::create_directories(m_root / "tlpkg");
        fs::create_directories(m_root / "texmf-dist");
        // Where the fake tlmgr "installs" packages; on TEXINPUTS so the real
        // engine finds them.
        m_installed = m_sandbox / "installed";
        fs::create_directories(m_installed);

        m_tools = std::make_unique<FakeToolchain>(m_sandbox / "bin");
        m_tools->wrap("kpsewhich", { { "-var-value=TEXMFROOT", "echo '" + m_root.string() + "'" } });
        m_tools->add("tlmgr",
            "case \"$1\" in\n"
                + fakeUserModeTlmgr()
                + "  search) echo 'tlmgr: package repository https://mirror.example (verified)'\n"
                  "          echo 'maketexfakepkg:'\n"
                  "          echo '\ttexmf-dist/tex/latex/maketexfakepkg/maketexfakepkg.sty' ;;\n"
                  "  install) shift; for p in \"$@\"; do\n"
                  "             printf '\\\\ProvidesPackage{%s}\\n' \"$p\" > '"
                + m_installed.string() + "'/\"$p\".sty; done ;;\n"
                                         "esac");
        m_cli->prependPath(m_tools->dir());
        m_cli->setEnv("TEXINPUTS", searchPathWith(m_installed));

        m_doc = project("doc");
        write(m_doc / "main.tex",
            "\\documentclass{article}\n\\usepackage{maketexfakepkg}\n"
            "\\begin{document}\nHello.\n\\end{document}\n");
    }

    bool tlmgrInstalled() const
    {
        for (const auto& call : m_tools->calls())
            if (call.starts_with("tlmgr install"))
                return true;
        return false;
    }

    fs::path m_root;
    fs::path m_installed;
    fs::path m_doc;
    std::unique_ptr<FakeToolchain> m_tools;
};

} // namespace

TEST_F(InstallMissingTest, writableTreeInstallsAndRebuildsByDefault)
{
    auto r = m_cli->run({ }, m_doc);
    EXPECT_EQ(r.exitCode, 0) << r.err;
    EXPECT_TRUE(fs::exists(m_doc / "main.pdf"));
    EXPECT_TRUE(tlmgrInstalled());
    EXPECT_TRUE(contains(r.err, "installing maketexfakepkg")) << r.err;
    EXPECT_TRUE(contains(r.err, "installed maketexfakepkg with tlmgr")) << r.err;
}

TEST_F(InstallMissingTest, noInstallMissingOnlySuggests)
{
    auto r = m_cli->run({ "--no-install-missing" }, m_doc);
    EXPECT_EQ(r.exitCode, 1);
    EXPECT_FALSE(tlmgrInstalled());
    // The install maketex would make itself: no root needed.
    EXPECT_TRUE(contains(r.err, "hint: install it: maketex --install-missing")) << r.err;

    // Where the TeX installation was chosen, the command that installs there.
    auto system = m_cli->run({ "--no-install-missing", "--install-to", "system" }, m_doc);
#ifdef _WIN32
    EXPECT_TRUE(contains(system.err, "hint: install it: tlmgr install maketexfakepkg")) << system.err;
#else
    EXPECT_TRUE(contains(system.err, "hint: install it: sudo tlmgr install maketexfakepkg")) << system.err;
#endif
}

TEST_F(InstallMissingTest, rootOwnedTreeWithoutTerminalLeavesItToTheUser)
{
#ifdef _WIN32
    GTEST_SKIP() << "Windows has no read-only directories to stand in for a root-owned tree";
#endif
    if (maketex::test_utils::runningAsRoot())
        GTEST_SKIP() << "root can write anywhere";
    fs::permissions(m_root / "tlpkg", fs::perms::owner_read | fs::perms::owner_exec);

    // Default: quiet, the hint says what to run.
    auto quiet = m_cli->run({ }, m_doc);
    EXPECT_EQ(quiet.exitCode, 1);
    EXPECT_FALSE(tlmgrInstalled());
    EXPECT_FALSE(contains(quiet.err, "could not install")) << quiet.err;

    // Asked for explicitly, there: explains why not, and how to fix it.
    auto explained = m_cli->run({ "--install-missing", "--install-to", "system" }, m_doc);
    EXPECT_FALSE(tlmgrInstalled());
    EXPECT_TRUE(contains(explained.err, "chown")) << explained.err;

    // Asked for without saying where: the user's own tree needs no root.
    auto installed = m_cli->run({ "--install-missing" }, m_doc);
    EXPECT_EQ(installed.exitCode, 0) << installed.err;
    EXPECT_FALSE(tlmgrInstalled());

    fs::permissions(m_root / "tlpkg", fs::perms::owner_all);
}

TEST_F(InstallMissingTest, doctorReportsThenInstallsOnRequest)
{
    auto report = m_cli->run({ "doctor", "main.tex" }, m_doc);
    EXPECT_EQ(report.exitCode, 3);
    EXPECT_TRUE(contains(report.out, "maketexfakepkg.sty")) << report.out;
    EXPECT_FALSE(tlmgrInstalled()); // doctor diagnoses by default

    auto fixed = m_cli->run({ "doctor", "main.tex", "--install-missing" }, m_doc);
    EXPECT_EQ(fixed.exitCode, 0) << fixed.out << fixed.err;
    EXPECT_TRUE(tlmgrInstalled());
}

TEST_F(InstallMissingTest, doctorFindsLocalClassInSubdirectoryAndHandlesNoClass)
{
    auto sub = project("subdoc");
    write(sub / "paper" / "mycls.cls",
        "\\NeedsTeXFormat{LaTeX2e}\\ProvidesClass{mycls}\\LoadClass{article}\n");
    write(sub / "paper" / "main.tex",
        "\\documentclass{mycls}\n\\begin{document}Hi\\end{document}\n");

    // Run from parent directory: kpsewhich must search paper/, not cwd.
    auto ok = m_cli->run({ "doctor", "paper/main.tex" }, sub);
    EXPECT_EQ(ok.exitCode, 0) << ok.out << ok.err;
    EXPECT_FALSE(contains(ok.out, "mycls.cls  not installed")) << ok.out;

    // A fragment with neither \documentclass nor \usepackage must not underflow.
    write(sub / "fragment.tex", "Just some text.\n");
    auto frag = m_cli->run({ "doctor", "fragment.tex" }, sub);
    EXPECT_EQ(frag.exitCode, 0) << frag.out << frag.err;
    EXPECT_TRUE(contains(frag.out, "0 packages found")) << frag.out;
}

TEST_F(InstallMissingTest, batchesMultipleMissingPreamblePackagesInOneCall)
{
    // Override fake tlmgr to answer searches for both fake packages and verify
    // the search pattern is end-anchored (`/$`).
    m_tools->add("tlmgr",
        "case \"$1\" in\n"
        "  search)\n"
        "    case \"$4\" in\n"
        "      /maketexfakepkg.sty\\$) echo 'maketexfakepkg:' ;;\n"
        "      /maketexfakepkg2.sty\\$) echo 'maketexfakepkg2:' ;;\n"
        "    esac ;;\n"
        "  install) shift; for p in \"$@\"; do\n"
        "             printf '\\\\ProvidesPackage{%s}\\n' \"$p\" > '"
            + m_installed.string() + "'/\"$p\".sty; done ;;\n"
                                     "esac");

    auto doc = project("batch");
    write(doc / "main.tex",
        "\\documentclass{article}\n"
        "\\usepackage{maketexfakepkg}\n"
        "\\usepackage{maketexfakepkg2}\n"
        "\\begin{document}\nHello.\n\\end{document}\n");

    auto r = m_cli->run({ }, doc);
    EXPECT_EQ(r.exitCode, 0) << r.err;
    EXPECT_TRUE(fs::exists(doc / "main.pdf"));

    int installCalls = 0;
    std::string installCmd;
    for (const auto& call : m_tools->calls()) {
        if (call.starts_with("tlmgr install ")) {
            ++installCalls;
            installCmd = call;
        }
    }
    EXPECT_EQ(installCalls, 1) << "expected one batched tlmgr install call";
    EXPECT_TRUE(contains(installCmd, "maketexfakepkg")) << installCmd;
    EXPECT_TRUE(contains(installCmd, "maketexfakepkg2")) << installCmd;
}

TEST_F(InstallMissingTest, aProjectKeepsItsPackagesToItself)
{
    write(m_doc / "maketex.toml", "install-to = \"project\"\n");

    auto r = m_cli->run({ }, m_doc);
    EXPECT_EQ(r.exitCode, 0) << r.err;
    EXPECT_FALSE(tlmgrInstalled()); // the TeX tree is writable, yet left alone
    EXPECT_TRUE(contains(r.err, "installed maketexfakepkg with tlmgr into this project")) << r.err;
    EXPECT_TRUE(fs::exists(m_doc / ".maketex/texmf/tex/latex/maketexfakepkg/maketexfakepkg.sty"));
    EXPECT_TRUE(fs::exists(m_doc / ".maketex/.gitignore"));

    // The tree is used for as long as it exists, with or without the setting.
    fs::remove(m_doc / "maketex.toml");
    write(m_doc / "main.tex",
        "\\documentclass{article}\n\\usepackage{maketexfakepkg}\n"
        "\\begin{document}\nEdited.\n\\end{document}\n");
    auto again = m_cli->run({ "--no-install-missing" }, m_doc);
    EXPECT_EQ(again.exitCode, 0) << again.err;

    // clean --all removes what a build can make again without a download.
    EXPECT_EQ(m_cli->run({ "clean", "--all" }, m_doc).exitCode, 0);
    EXPECT_TRUE(fs::exists(m_doc / ".maketex/texmf/tlpkg/texlive.tlpdb"));

    auto other = project("other");
    fs::copy_file(m_doc / "main.tex", other / "main.tex");
    EXPECT_EQ(m_cli->run({ "--no-install-missing" }, other).exitCode, 1);
}

TEST_F(InstallMissingTest, documentsOfOneProjectShareItsPackages)
{
    auto root = project("book");
    write(root / "maketex.toml", "install-to = \"project\"\n");
    for (const char* part : { "one", "two" }) {
        fs::create_directories(root / part);
        fs::copy_file(m_doc / "main.tex", root / part / "main.tex");
    }
    EXPECT_EQ(m_cli->run({ "one/main.tex" }, root).exitCode, 0);
    EXPECT_TRUE(fs::exists(root / ".maketex/texmf/tlpkg/texlive.tlpdb"));
    EXPECT_TRUE(fs::exists(root / ".maketex/.gitignore"));
    EXPECT_EQ(m_cli->run({ "two/main.tex", "--no-install-missing" }, root).exitCode, 0);
}

TEST_F(InstallMissingTest, aPackageAProjectCannotHoldIsLeftToTheUser)
{
    m_tools->add("tlmgr",
        "case \"$1\" in\n" + fakeUserModeTlmgr() + "  search) echo 'maketexsystempkg:' ;;\nesac");

    auto r = m_cli->run({ "--install-missing", "--install-to", "project" }, m_doc);
    EXPECT_EQ(r.exitCode, 1);
    EXPECT_FALSE(tlmgrInstalled()); // isolation was asked for: not worked around
    EXPECT_TRUE(contains(r.err,
        "tlmgr can install maketexsystempkg only into the TeX installation: run `tlmgr install maketexsystempkg`"))
        << r.err;
    EXPECT_TRUE(contains(r.err, "hint: install it: tlmgr install maketexsystempkg")) << r.err;
}

TEST_F(InstallMissingTest, anUnknownDestinationIsAUsageError)
{
    auto r = m_cli->run({ "--install-to", "nowhere" }, m_doc);
    EXPECT_EQ(r.exitCode, 2);
    EXPECT_TRUE(contains(r.err, "expected project, user, or system")) << r.err;
}

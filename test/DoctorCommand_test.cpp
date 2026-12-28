#include "commands/DoctorCommand.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using maketex::BuildOptions;
using maketex::DocumentRequirements;
using maketex::EngineChoice;
using maketex::EngineKind;
using maketex::cli::EffectiveOptions;
using maketex::cli::IDoctorEnv;
using maketex::cli::InstallCapability;
using maketex::cli::InstallReport;
using maketex::cli::kExitEnvironment;
using maketex::cli::kExitSuccess;
using maketex::cli::PackageLookup;
using maketex::cli::runDoctorCommand;
using maketex::cli::TexDistribution;
using maketex::cli::TlmgrFailure;

namespace {

class FakeDoctorEnv : public IDoctorEnv {
public:
    FakeDoctorEnv()
    {
        for (const char* prog : { "kpsewhich", "pdflatex", "xelatex", "lualatex",
                 "bibtex", "biber", "makeindex", "makeglossaries",
                 "bib2gls", "pythontex", "pygmentize", "inkscape" }) {
            programs[prog] = fs::path("/usr/bin") / prog;
            versions[prog] = std::string(prog) + " 1.0";
        }
        versions["makeindex"] = "";
    }

    std::map<std::string, fs::path> programs;
    std::map<std::string, std::string> versions;
    // Programs that exit non-zero, with the first line they print.
    std::map<std::string, std::string> broken;
    TexDistribution distro = TexDistribution::TexLive;
    InstallCapability capability { .access = InstallCapability::Access::Direct };
    std::map<std::string, std::string> packageMap;
    DocumentRequirements requirements;
    EngineChoice engineChoice { .kind = EngineKind::PdfLaTeX };
    std::set<std::string> texFiles;
    bool interactive = false;
    std::expected<bool, TlmgrFailure> selfUpdatePending = false;
    InstallReport installReport;
    // When true, installPackages adds installed `<pkg>.sty` to texFiles.
    bool installPopulatesTexFiles = false;

    std::vector<std::vector<std::string>> installedBatches;
    std::ostringstream outStream;
    std::ostringstream errStream;

    std::optional<fs::path> findProgram(const std::string& name) override
    {
        auto it = programs.find(name);
        return it == programs.end() ? std::nullopt : std::optional { it->second };
    }

    std::expected<std::string, std::string> programVersion(const fs::path& program, std::string_view flag) override
    {
        if (auto failure = broken.find(program.filename().string()); failure != broken.end())
            return std::unexpected(failure->second);
        if (flag.empty())
            return { };
        auto it = versions.find(program.filename().string());
        return it == versions.end() ? std::string { } : it->second;
    }

    TexDistribution detectDistribution() override { return distro; }

    InstallCapability installCapability(TexDistribution, bool,
        const maketex::cli::InstallDestination&) override
    {
        return capability;
    }

    PackageLookup packageLookup(TexDistribution) override
    {
        return [this](const std::string& file) -> std::optional<std::string> {
            auto it = packageMap.find(file);
            return it == packageMap.end() ? std::nullopt : std::optional { it->second };
        };
    }

    std::expected<bool, TlmgrFailure> tlmgrSelfUpdatePending() override { return selfUpdatePending; }

    DocumentRequirements analyzeRequirements(const fs::path&) override
    {
        return requirements;
    }

    EngineChoice chooseEngine(const BuildOptions&) override { return engineChoice; }

    std::set<std::string> findTexFiles(const std::vector<std::string>& files,
        const fs::path&, const maketex::cli::Environment&) override
    {
        std::set<std::string> found;
        for (const auto& f : files)
            if (texFiles.contains(f))
                found.insert(f);
        return found;
    }

    InstallReport installMissingPackages(const std::vector<std::string>& packages,
        TexDistribution, bool, const maketex::cli::InstallDestination&, std::ostream& log) override
    {
        installedBatches.push_back(packages);
        log << "installing packages\n";
        if (installPopulatesTexFiles)
            for (const auto& p : packages)
                texFiles.insert(p + ".sty");
        return installReport;
    }

    bool isInteractive() const override { return interactive; }
    std::ostream& out() override { return outStream; }
    std::ostream& err() override { return errStream; }
};

} // namespace

TEST(DoctorCommandTest, healthyEnvironmentWithNoDocumentSucceedsAndShowsTip)
{
    FakeDoctorEnv env;
    EffectiveOptions opts;

    int code = runDoctorCommand(opts, env);

    EXPECT_EQ(code, kExitSuccess);
    EXPECT_NE(env.outStream.str().find("TeX Live  kpsewhich 1.0"), std::string::npos);
    EXPECT_NE(env.outStream.str().find("makeindex  for indexes and nomenclature"),
        std::string::npos);
    EXPECT_NE(env.outStream.str().find("pass a document"), std::string::npos);
    EXPECT_NE(env.outStream.str().find("maketex doctor: everything needed is installed"),
        std::string::npos);
}

TEST(DoctorCommandTest, toolThatFailsWhenRunIsNotReportedAsWorking)
{
    FakeDoctorEnv env;
    env.broken["bib2gls"] = "program not found (not part of TeX Live): java.exe";
    EffectiveOptions opts;

    int code = runDoctorCommand(opts, env);

    // Not needed by any document: a warning, not a problem.
    EXPECT_EQ(code, kExitSuccess);
    auto out = env.outStream.str();
    EXPECT_NE(out.find("! bib2gls  installed, but fails when run: program not found (not part of TeX "
                       "Live): java.exe"),
        std::string::npos)
        << out;
    EXPECT_EQ(out.find("\u2713 bib2gls"), std::string::npos) << out;
}

TEST(DoctorCommandTest, brokenEngineTheDocumentNeedsIsAProblem)
{
    FakeDoctorEnv env;
    env.broken["pdflatex"] = "";
    env.requirements = DocumentRequirements { .documentClass = "article" };
    env.texFiles = { "article.cls" };
    EffectiveOptions opts;
    opts.build.texFile = "/project/thesis.tex";

    int code = runDoctorCommand(opts, env);

    EXPECT_EQ(code, kExitEnvironment);
    EXPECT_NE(env.outStream.str().find("pdflatex  installed, but fails when run"), std::string::npos)
        << env.outStream.str();
}

TEST(DoctorCommandTest, missingTexInstallationAndNoEnginesReportsProblems)
{
    FakeDoctorEnv env;
    env.programs.clear();
    EffectiveOptions opts;

    int code = runDoctorCommand(opts, env);

    EXPECT_EQ(code, kExitEnvironment);
    EXPECT_NE(env.outStream.str().find("no TeX installation on PATH"), std::string::npos);
    EXPECT_NE(env.outStream.str().find("no TeX engine installed"), std::string::npos);
    EXPECT_NE(env.outStream.str().find("2 problems found"), std::string::npos);
}

TEST(DoctorCommandTest, rendersAllDistributionsAndInstallCapabilities)
{
    struct Case {
        TexDistribution distro;
        std::string expectedName;
        InstallCapability cap;
        std::string expectedCapText;
    };
    std::vector<Case> cases {
        { TexDistribution::Debian, "TeX Live (Debian package)",
            { .access = InstallCapability::Access::Unavailable, .reason = "use apt" }, "use apt" },
        { TexDistribution::Fedora, "TeX Live (Fedora package)",
            { .access = InstallCapability::Access::Sudo, .reason = "root-owned tree" }, "root-owned tree" },
        { TexDistribution::MiKTeX, "MiKTeX",
            { .access = InstallCapability::Access::Unavailable, .reason = "use miktex" }, "use miktex" },
        { TexDistribution::Unknown, "unknown distribution",
            { .access = InstallCapability::Access::Direct }, "tlmgr can install" },
    };

    for (const auto& c : cases) {
        FakeDoctorEnv env;
        env.distro = c.distro;
        env.capability = c.cap;
        EffectiveOptions opts;

        EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
        EXPECT_NE(env.outStream.str().find(c.expectedName), std::string::npos);
        EXPECT_NE(env.outStream.str().find(c.expectedCapText), std::string::npos);
    }
}

TEST(DoctorCommandTest, flagsMissingRequiredEngineToolAndPackagesForDocument)
{
    FakeDoctorEnv env;
    env.programs.erase("xelatex");
    env.programs.erase("biber");
    env.programs.erase("pygmentize"); // optional for this doc
    env.engineChoice = EngineChoice { .kind = EngineKind::XeLaTeX, .reason = "loads fontspec" };
    env.requirements = DocumentRequirements {
        .documentClass = "article",
        .packages = { "fontspec", "missingpkg" },
        .programs = { { "biber", "uses biblatex" } },
    };
    env.texFiles = { "article.cls", "fontspec.sty" };
    env.packageMap["missingpkg.sty"] = "missingpkg";

    EffectiveOptions opts;
    opts.build.texFile = "/project/thesis.tex";

    int code = runDoctorCommand(opts, env);

    EXPECT_EQ(code, kExitEnvironment);
    const auto output = env.outStream.str();
    EXPECT_NE(output.find("xelatex  not installed — this document needs it"), std::string::npos);
    EXPECT_NE(output.find("biber  not installed — this document uses biblatex"), std::string::npos);
    EXPECT_NE(output.find("pygmentize  not installed (needed for minted code listings)"),
        std::string::npos);
    EXPECT_NE(output.find("missingpkg.sty  not installed"), std::string::npos);
    EXPECT_NE(output.find("xelatex (loads fontspec)"), std::string::npos);
    EXPECT_NE(output.find("3 problems found"), std::string::npos);
}

TEST(DoctorCommandTest, warnsAboutShellEscapeAndHandlesSingularPluralPackages)
{
    // Class + 1 package + shell escape warning (still exit 0).
    {
        FakeDoctorEnv env;
        env.requirements = DocumentRequirements {
            .documentClass = "article",
            .packages = { "minted" },
            .needsShellEscape = true,
        };
        env.texFiles = { "article.cls", "minted.sty" };

        EffectiveOptions opts;
        opts.build.texFile = "/project/code.tex";
        opts.build.engine = EngineKind::PdfLaTeX;

        EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
        EXPECT_NE(env.outStream.str().find("class and 1 package found"), std::string::npos);
        EXPECT_NE(env.outStream.str().find("(set by flag or config)"), std::string::npos);
        EXPECT_NE(env.outStream.str().find("shell escape"), std::string::npos);
    }

    // No class + 2 packages + shell escape enabled (no warning).
    {
        FakeDoctorEnv env;
        env.requirements = DocumentRequirements {
            .packages = { "amsmath", "graphicx" },
            .needsShellEscape = true,
        };
        env.texFiles = { "amsmath.sty", "graphicx.sty" };

        EffectiveOptions opts;
        opts.build.texFile = "/project/frag.tex";
        opts.build.shellEscape = true;

        EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
        EXPECT_NE(env.outStream.str().find("2 packages found"), std::string::npos);
        EXPECT_NE(env.outStream.str().find("(default)"), std::string::npos);
        EXPECT_EQ(env.outStream.str().find("shell escape"), std::string::npos);
    }
}

TEST(DoctorCommandTest, installMissingInstallsBeforeItReports)
{
    EffectiveOptions opts;
    opts.build.texFile = "/project/paper.tex";
    opts.extras.installMissingRequested = true;

    // Direct access: installs missing package before final check → exit 0.
    {
        FakeDoctorEnv env;
        env.requirements = DocumentRequirements { .packages = { "fancyhdr" } };
        env.packageMap["fancyhdr.sty"] = "fancyhdr";
        env.installPopulatesTexFiles = true;

        EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
        ASSERT_EQ(env.installedBatches.size(), 1u);
        EXPECT_EQ(env.installedBatches[0], std::vector<std::string> { "fancyhdr" });
        EXPECT_NE(env.errStream.str().find("installing packages"), std::string::npos);
    }

    // Nothing installed: says so, with what to do in place of the same
    // install again.
    {
        FakeDoctorEnv env;
        env.requirements = DocumentRequirements {
            .packages = { "fancyhdr" },
            .programs = { { "biber", "uses biblatex" }, { "pygmentize", "uses minted" } },
        };
        env.programs.erase("biber");
        env.programs.erase("pygmentize");
        env.packageMap["fancyhdr.sty"] = "fancyhdr";
        env.installReport = {
            .notes = { { .message = "could not install fancyhdr biber: no tlmgr", .hint = "get tlmgr" } },
            .hints = { { "fancyhdr", "get tlmgr" }, { "biber", "get tlmgr" } },
        };

        EXPECT_EQ(runDoctorCommand(opts, env), kExitEnvironment);
        const auto err = env.errStream.str();
        EXPECT_NE(err.find("maketex: could not install fancyhdr biber: no tlmgr\n  hint: get tlmgr"), std::string::npos) << err;
        EXPECT_NE(err.find("found no package to install for pygmentize"), std::string::npos) << err;
        const auto out = env.outStream.str();
        EXPECT_NE(out.find("fancyhdr.sty  not installed\n      hint: get tlmgr"), std::string::npos) << out;
        EXPECT_NE(out.find("this document uses biblatex\n      hint: get tlmgr"), std::string::npos) << out;
        EXPECT_EQ(out.find("--install-missing"), std::string::npos) << out;
        EXPECT_NE(out.find("3 problems found"), std::string::npos) << out;
    }
}

TEST(DoctorCommandTest, installMissingWithoutADocumentSaysNothingWasInstalled)
{
    FakeDoctorEnv env;
    EffectiveOptions opts;
    opts.extras.installMissingRequested = true;

    EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
    EXPECT_TRUE(env.installedBatches.empty());
    EXPECT_NE(env.outStream.str().find("nothing was installed, because there is no document to check"), std::string::npos)
        << env.outStream.str();
}

TEST(DoctorCommandTest, reportsTheTreeInstallsGoTo)
{
    FakeDoctorEnv env;
    env.capability = { .access = InstallCapability::Access::Tree, .reason = "into this project only" };
    EXPECT_EQ(runDoctorCommand({ }, env), kExitSuccess);
    EXPECT_NE(env.outStream.str().find("into this project only"), std::string::npos) << env.outStream.str();
}

TEST(DoctorCommandTest, aRepositoryForAnotherYearIsNotANetworkProblem)
{
    FakeDoctorEnv env;
    env.selfUpdatePending = std::unexpected(
        maketex::cli::tlmgrFailure("Local TeX Live (2025) is older than remote repository (2026).\n"));
    EXPECT_EQ(runDoctorCommand({ }, env), kExitSuccess);
    const auto out = env.outStream.str();
    EXPECT_NE(out.find("! tlmgr cannot install packages  this TeX Live (2025) is older"), std::string::npos) << out;
    EXPECT_NE(out.find("/2025/tlnet-final"), std::string::npos) << out;
    EXPECT_EQ(out.find("could not reach"), std::string::npos) << out;

    FakeDoctorEnv slow;
    slow.selfUpdatePending = std::unexpected(
        TlmgrFailure { .kind = TlmgrFailure::Kind::TimedOut, .detail = "tlmgr did not finish within 1 minute" });
    runDoctorCommand({ }, slow);
    EXPECT_NE(slow.outStream.str().find("- tlmgr updates  could not check: tlmgr did not finish"), std::string::npos)
        << slow.outStream.str();
}

TEST(DoctorCommandTest, warnsWhenTlmgrMustUpdateItself)
{
    FakeDoctorEnv env;
    env.selfUpdatePending = true;
    env.capability = { .access = InstallCapability::Access::Sudo };
    EffectiveOptions opts;

    int code = runDoctorCommand(opts, env);

    // Builds still work with what is installed: a warning, not a problem.
    EXPECT_EQ(code, kExitSuccess);
    auto out = env.outStream.str();
    EXPECT_NE(out.find("! tlmgr needs updating  it refuses to install packages until it updates itself"),
        std::string::npos)
        << out;
#ifdef _WIN32
    EXPECT_NE(out.find("hint: run: tlmgr update --self"), std::string::npos) << out;
#else
    EXPECT_NE(out.find("hint: run: sudo tlmgr update --self"), std::string::npos) << out;
#endif
}

TEST(DoctorCommandTest, reportsTlmgrCurrentOrUncheckable)
{
    FakeDoctorEnv current;
    EffectiveOptions opts;
    runDoctorCommand(opts, current);
    EXPECT_NE(current.outStream.str().find("✓ tlmgr  up to date"), std::string::npos)
        << current.outStream.str();

    FakeDoctorEnv offline;
    offline.selfUpdatePending = std::unexpected(TlmgrFailure { .kind = TlmgrFailure::Kind::Unreachable });
    runDoctorCommand(opts, offline);
    EXPECT_NE(offline.outStream.str().find("- tlmgr updates  could not reach"), std::string::npos)
        << offline.outStream.str();

    FakeDoctorEnv direct;
    direct.selfUpdatePending = true;
    runDoctorCommand(opts, direct);
    EXPECT_NE(direct.outStream.str().find("hint: run: tlmgr update --self"), std::string::npos)
        << direct.outStream.str();

    FakeDoctorEnv miktex;
    miktex.distro = TexDistribution::MiKTeX;
    miktex.selfUpdatePending = true;
    runDoctorCommand(opts, miktex);
    EXPECT_EQ(miktex.outStream.str().find("tlmgr needs updating"), std::string::npos)
        << miktex.outStream.str();
}

TEST(DoctorCommandTest, showsTheConfigFileAndWhereSettingsCameFrom)
{
    FakeDoctorEnv env;
    EffectiveOptions opts;
    opts.configFile = "/project/maketex.toml";
    opts.settings = { { "engine", "xelatex", "--engine" } };
    runDoctorCommand(opts, env);
    auto out = env.outStream.str();
    EXPECT_NE(out.find("- config file  " + opts.configFile->string()), std::string::npos) << out;
    EXPECT_NE(out.find("- engine  xelatex (--engine)"), std::string::npos) << out;

    FakeDoctorEnv bare;
    runDoctorCommand(EffectiveOptions { }, bare);
    EXPECT_NE(bare.outStream.str().find("no config file in use"), std::string::npos) << bare.outStream.str();
}

TEST(DoctorCommandTest, checksTheConfiguredEngineProgramInsteadOfTheStockOne)
{
    EffectiveOptions opts;
    opts.build.texFile = "/project/thesis.tex";
    opts.build.engineArguments.program = "/opt/tex/mylatex";

    // Missing: a problem, though pdflatex itself is there.
    FakeDoctorEnv missing;
    EXPECT_EQ(runDoctorCommand(opts, missing), kExitEnvironment);
    auto out = missing.outStream.str();
    EXPECT_NE(out.find("/opt/tex/mylatex  not found"), std::string::npos) << out;
    EXPECT_NE(out.find("`engine-args.program`"), std::string::npos) << out;

    // There: the build needs no pdflatex.
    FakeDoctorEnv custom;
    custom.programs["/opt/tex/mylatex"] = "/opt/tex/mylatex";
    custom.versions["mylatex"] = "MyTeX 3";
    custom.programs.erase("pdflatex");
    EXPECT_EQ(runDoctorCommand(opts, custom), kExitSuccess) << custom.outStream.str();
    EXPECT_NE(custom.outStream.str().find("MyTeX 3"), std::string::npos) << custom.outStream.str();

    FakeDoctorEnv broken;
    broken.programs["/opt/tex/mylatex"] = "/opt/tex/mylatex";
    broken.broken["mylatex"] = "bad cpu type";
    EXPECT_EQ(runDoctorCommand(opts, broken), kExitEnvironment);

    // Checked without a document too.
    opts.build.texFile.clear();
    FakeDoctorEnv noDocument;
    EXPECT_EQ(runDoctorCommand(opts, noDocument), kExitEnvironment);
}

TEST(DoctorCommandTest, aRelativeEngineProgramIsLookedUpFromTheDocument)
{
    EffectiveOptions opts;
    opts.build.texFile = fs::path("/project") / "thesis.tex";
    opts.build.engineArguments.program = "bin/mylatex";
    const auto resolved = (fs::path("/project") / "bin/mylatex").string();

    FakeDoctorEnv env;
    env.programs[resolved] = resolved;
    EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess) << env.outStream.str();
}

TEST(DoctorCommandTest, aMissingCustomToolIsAProblemOnceTheDocumentTriggersIt)
{
    auto dir = maketex::test_utils::uniqueTempDir("maketex_doctor_tool");
    fs::create_directories(dir / ".maketex");
    EffectiveOptions opts;
    opts.build.texFile = dir / "main.tex";
    opts.build.customTools = { { .name = "asymptote",
        .argv = { "asy", "$job.asy" },
        .triggerExtensions = { ".asy" } } };

    FakeDoctorEnv untriggered;
    EXPECT_EQ(runDoctorCommand(opts, untriggered), kExitSuccess);
    auto out = untriggered.outStream.str();
    EXPECT_NE(out.find("! asymptote  cannot find asy"), std::string::npos) << out;
    EXPECT_NE(out.find("everything needed is installed, 1 warning\n"), std::string::npos) << out;

    std::ofstream(dir / ".maketex" / "main.asy") << "x";
    FakeDoctorEnv triggered;
    EXPECT_EQ(runDoctorCommand(opts, triggered), kExitEnvironment);
    EXPECT_NE(triggered.outStream.str().find("1 problem found\n"), std::string::npos) << triggered.outStream.str();

    FakeDoctorEnv installed;
    installed.programs["asy"] = "/usr/bin/asy";
    EXPECT_EQ(runDoctorCommand(opts, installed), kExitSuccess);
    EXPECT_NE(installed.outStream.str().find("asymptote  a [[tool]]; runs asy"), std::string::npos)
        << installed.outStream.str();
    fs::remove_all(dir);
}

TEST(DoctorCommandTest, aBrokenKpsewhichIsAProblemAndBlamesNoPackage)
{
    FakeDoctorEnv env;
    env.broken["kpsewhich"] = "dyld: library missing";
    env.requirements = DocumentRequirements { .documentClass = "article", .packages = { "amsmath" } };
    EffectiveOptions opts;
    opts.build.texFile = "/project/thesis.tex";
    opts.extras.installMissingRequested = true;
    env.packageMap["amsmath.sty"] = "amsmath";

    EXPECT_EQ(runDoctorCommand(opts, env), kExitEnvironment);
    auto out = env.outStream.str();
    EXPECT_NE(out.find("kpsewhich  installed, but fails when run: dyld: library missing"), std::string::npos) << out;
    EXPECT_EQ(out.find("amsmath.sty"), std::string::npos) << out;
    EXPECT_NE(out.find("1 problem found"), std::string::npos) << out;
    EXPECT_TRUE(env.installedBatches.empty());
}

TEST(DoctorCommandTest, theSummaryCountsWarnings)
{
    FakeDoctorEnv env;
    env.selfUpdatePending = true;
    env.broken["bib2gls"] = "no java";
    EffectiveOptions opts;

    EXPECT_EQ(runDoctorCommand(opts, env), kExitSuccess);
    EXPECT_NE(env.outStream.str().find("everything needed is installed, 2 warnings\n"), std::string::npos)
        << env.outStream.str();

    env.programs.erase("kpsewhich");
    env.outStream.str({ });
    EXPECT_EQ(runDoctorCommand(opts, env), kExitEnvironment);
    EXPECT_NE(env.outStream.str().find("1 problem found, 1 warning\n"), std::string::npos)
        << env.outStream.str();
}

#include "EffectiveOptions.h"

#include "maketex/tools/ToolRecipe.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <expected>
#include <filesystem>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using maketex::EngineKind;
using maketex::ToolKind;
using maketex::cli::assembleOptions;
using maketex::cli::CliArgs;
using maketex::cli::Command;
using maketex::cli::Config;
using maketex::cli::InstallTarget;

namespace {

class EffectiveOptionsTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_effopts_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_texFile = writeFile("main.tex", "\\documentclass{article}");
    }

    CliArgs argsWithFile() const
    {
        CliArgs args;
        args.texFile = m_texFile;
        return args;
    }

    fs::path m_texFile;
};

} // namespace

TEST_F(EffectiveOptionsTest, defaultsHoldWithoutFlagsOrConfig)
{
    auto options = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.texFile, fs::absolute(m_texFile));
    EXPECT_FALSE(options->build.engine.has_value()); // detected at build time
    EXPECT_TRUE(options->build.haltOnError);
    EXPECT_FALSE(options->build.shellEscape);
    EXPECT_TRUE(options->build.synctex);
    EXPECT_EQ(options->build.maxPasses, maketex::kDefaultMaxPasses);
    EXPECT_EQ(options->extras.watchIntervalMs, 300);
}

TEST_F(EffectiveOptionsTest, configBeatsDefaults)
{
    Config config;
    config.engine = EngineKind::XeLaTeX;
    config.synctex = true;
    config.maxPasses = 4;
    config.watchIntervalMs = 100;
    config.tools = std::vector<ToolKind> { ToolKind::Biber };

    auto options = assembleOptions(argsWithFile(), config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.engine, EngineKind::XeLaTeX);
    EXPECT_TRUE(options->build.synctex);
    EXPECT_EQ(options->build.maxPasses, 4);
    EXPECT_EQ(options->extras.watchIntervalMs, 100);
    EXPECT_EQ(options->build.tools, (std::vector<ToolKind> { ToolKind::Biber }));
}

TEST_F(EffectiveOptionsTest, flagsBeatConfig)
{
    Config config;
    config.engine = EngineKind::XeLaTeX;
    config.maxPasses = 4;
    config.haltOnError = true;
    config.watchIntervalMs = 100;

    CliArgs args = argsWithFile();
    args.engine = "lualatex";
    args.maxPasses = 2;
    args.haltOnError = false;
    args.intervalMs = 50;
    args.tools = "makeindex";

    auto options = assembleOptions(args, config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.engine, EngineKind::LuaLaTeX);
    EXPECT_EQ(options->build.maxPasses, 2);
    EXPECT_FALSE(options->build.haltOnError);
    EXPECT_EQ(options->extras.watchIntervalMs, 50);
    EXPECT_EQ(options->build.tools,
        (std::vector<ToolKind> { ToolKind::Makeindex }));
}

TEST_F(EffectiveOptionsTest, configMainUsedWithoutPositional)
{
    Config config;
    config.main = m_texFile;

    auto options = assembleOptions(CliArgs { }, config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.texFile, m_texFile);
}

TEST_F(EffectiveOptionsTest, positionalBeatsConfigMain)
{
    auto other = writeFile("other.tex", "x");
    Config config;
    config.main = other;

    auto options = assembleOptions(argsWithFile(), config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.texFile, fs::absolute(m_texFile));
}

TEST_F(EffectiveOptionsTest, nonexistentFileIsAnError)
{
    CliArgs args;
    args.texFile = m_dir / "ghost.tex";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("not found"), std::string::npos);
}

TEST_F(EffectiveOptionsTest, unknownEngineIsAnError)
{
    CliArgs args = argsWithFile();
    args.engine = "tectonic";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("tectonic"), std::string::npos);
}

TEST_F(EffectiveOptionsTest, unknownToolIsAnError)
{
    CliArgs args = argsWithFile();
    args.tools = "biber,frobnicate";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("frobnicate"), std::string::npos);
}

TEST_F(EffectiveOptionsTest, outputDirCreatedForBuildButNotClean)
{
    CliArgs args = argsWithFile();
    args.outputDir = m_dir / "out";

    auto build = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(build.has_value()) << build.error();
    EXPECT_TRUE(fs::is_directory(m_dir / "out"));

    fs::remove_all(m_dir / "out");
    args.command = Command::Clean;
    auto clean = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(clean.has_value()) << clean.error();
    EXPECT_FALSE(fs::exists(m_dir / "out"));
}

TEST_F(EffectiveOptionsTest, extrasCarriedThrough)
{
    Config config;
    config.watchExtraPaths = { m_dir / "figures" };
    config.cleanExtraExtensions = { ".nav" };

    CliArgs args = argsWithFile();
    args.command = Command::Clean;
    args.verbose = true;
    args.plain = true;
    args.cleanAll = true;
    args.dryRun = true;
    args.noTui = true;

    auto options = assembleOptions(args, config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_TRUE(options->extras.verbose);
    EXPECT_TRUE(options->extras.plain);
    EXPECT_TRUE(options->extras.cleanAll);
    EXPECT_TRUE(options->extras.dryRun);
    EXPECT_TRUE(options->extras.noTui);
    EXPECT_EQ(options->extras.watchExtraPaths,
        (std::vector<fs::path> { m_dir / "figures" }));
    EXPECT_EQ(options->extras.cleanExtraExtensions,
        (std::vector<std::string> { ".nav" }));
}

TEST_F(EffectiveOptionsTest, formatDefaultsToHuman)
{
    auto options = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->extras.format, maketex::cli::OutputFormat::Human);
}

TEST_F(EffectiveOptionsTest, formatParsesJsonAndGithub)
{
    auto args = argsWithFile();
    args.format = "json";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->extras.format, maketex::cli::OutputFormat::Json);

    args.format = "github";
    options = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->extras.format, maketex::cli::OutputFormat::Github);
}

TEST_F(EffectiveOptionsTest, unknownFormatIsRejected)
{
    auto args = argsWithFile();
    args.format = "yaml";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("unknown format"), std::string::npos);
}

// ── Document discovery ───────────────────────────────────────────────────────

namespace {

class DocumentDiscoveryTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_discovery_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_previousCwd = fs::current_path();
        fs::current_path(m_dir);
    }

    void TearDown() override
    {
        fs::current_path(m_previousCwd);
        TempDirFixture::TearDown();
    }

    std::expected<fs::path, std::string> resolve(CliArgs args = { }) const
    {
        auto options = assembleOptions(args, std::nullopt);
        if (!options)
            return std::unexpected(options.error());
        return options->build.texFile;
    }

    fs::path m_previousCwd;
};

} // namespace

TEST_F(DocumentDiscoveryTest, singleDocumentInCwdIsBuilt)
{
    writeFile("paper.tex", "% a header comment\n\\documentclass{article}\n");
    writeFile("chapter.tex", "\\section{Not a root}\n");
    auto found = resolve();
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(found->filename(), "paper.tex");
}

TEST_F(DocumentDiscoveryTest, mainTexBreaksATie)
{
    writeFile("main.tex", "\\documentclass{article}\n");
    writeFile("notes.tex", "\\documentclass{article}\n");
    auto found = resolve();
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(found->filename(), "main.tex");
}

TEST_F(DocumentDiscoveryTest, ambiguousDocumentsAreListed)
{
    writeFile("a.tex", "\\documentclass{article}\n");
    writeFile("b.tex", "\\documentclass{article}\n");
    auto found = resolve();
    ASSERT_FALSE(found.has_value());
    EXPECT_NE(found.error().find("a.tex, b.tex"), std::string::npos) << found.error();
}

TEST_F(DocumentDiscoveryTest, emptyDirectoryIsAnError)
{
    auto found = resolve();
    ASSERT_FALSE(found.has_value());
    EXPECT_NE(found.error().find("no LaTeX document"), std::string::npos) << found.error();
}

TEST_F(DocumentDiscoveryTest, commentedDocumentclassDoesNotCount)
{
    writeFile("draft.tex", "% \\documentclass{article}\n");
    EXPECT_FALSE(resolve().has_value());
}

TEST_F(DocumentDiscoveryTest, extensionIsOptional)
{
    writeFile("thesis.tex", "\\documentclass{book}\n");
    CliArgs args;
    args.texFile = "thesis";
    auto found = resolve(args);
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(found->filename(), "thesis.tex");
}

TEST_F(DocumentDiscoveryTest, texRootCommentRedirectsToTheRoot)
{
    // What an editor does when the user builds from a chapter.
    writeFile("thesis.tex", "\\documentclass{book}\n\\include{chapters/one}\n");
    fs::create_directories(m_dir / "chapters");
    writeFile("chapters/one.tex", "% !TEX root = ../thesis.tex\n\\chapter{One}\n");
    CliArgs args;
    args.texFile = "chapters/one.tex";
    auto found = resolve(args);
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(fs::weakly_canonical(*found), fs::weakly_canonical(m_dir / "thesis.tex"));
}

// ── install-missing resolution ───────────────────────────────────────────────

TEST_F(EffectiveOptionsTest, installMissingIsOnByDefaultButNotRequested)
{
    auto options = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_TRUE(options->extras.installMissing);
    // Not requested: sudo installs are confirmed, doctor doesn't install.
    EXPECT_FALSE(options->extras.installMissingRequested);
}

TEST_F(EffectiveOptionsTest, installMissingFlagOrConfigIsARequest)
{
    auto args = argsWithFile();
    args.installMissing = true;
    auto fromFlag = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(fromFlag.has_value());
    EXPECT_TRUE(fromFlag->extras.installMissingRequested);

    Config config;
    config.installMissing = true;
    auto fromConfig = assembleOptions(argsWithFile(), config);
    ASSERT_TRUE(fromConfig.has_value());
    EXPECT_TRUE(fromConfig->extras.installMissingRequested);
}

TEST_F(EffectiveOptionsTest, noInstallMissingTurnsItOff)
{
    auto args = argsWithFile();
    args.installMissing = false;
    Config config;
    config.installMissing = true; // the flag wins over the config
    auto options = assembleOptions(args, config);
    ASSERT_TRUE(options.has_value());
    EXPECT_FALSE(options->extras.installMissing);
    EXPECT_FALSE(options->extras.installMissingRequested);
}

// ── install-to resolution ────────────────────────────────────────────────────

TEST_F(EffectiveOptionsTest, installToIsUnsetByDefaultAndChangesNothing)
{
    auto options = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_FALSE(options->extras.installDestination.target);
    EXPECT_TRUE(options->build.extraEnv.empty());
    EXPECT_FALSE(options->build.texSystemRoots);
}

TEST_F(EffectiveOptionsTest, aProjectTreeIsSearchedByBuildsAndLivesBesideTheConfig)
{
    fs::create_directories(m_dir / "book");
    Config config;
    config.sourceFile = m_dir / "book" / "maketex.toml";
    config.installTo = InstallTarget::Project;
    config.extraEnv = { { "TEXMFAUXTREES", "/shared," } };

    auto options = assembleOptions(argsWithFile(), config);

    ASSERT_TRUE(options.has_value()) << options.error();
    const auto tree = m_dir / "book" / ".maketex" / "texmf";
    EXPECT_EQ(options->extras.installDestination.projectTree, tree);
    ASSERT_EQ(options->build.extraEnv.size(), 1u);
    EXPECT_EQ(options->build.extraEnv[0].second, tree.generic_string() + ",/shared,");
    ASSERT_TRUE(options->build.texSystemRoots);
    EXPECT_EQ(options->build.texSystemRoots->back(), tree);
}

TEST_F(EffectiveOptionsTest, installToFlagBeatsTheConfigAndAnExistingTree)
{
    fs::create_directories(m_dir / ".maketex/texmf/tlpkg");
    writeFile(".maketex/texmf/tlpkg/texlive.tlpdb", "name 00texlive.installation\n");
    auto found = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(found->extras.installDestination.target, InstallTarget::Project);

    Config config;
    config.installTo = InstallTarget::User;
    auto args = argsWithFile();
    args.installTo = "system";
    auto options = assembleOptions(args, config);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->extras.installDestination.target, InstallTarget::System);

    args.installTo = "elsewhere";
    EXPECT_FALSE(assembleOptions(args, config).has_value());
}

#ifndef _WIN32
TEST_F(EffectiveOptionsTest, aProjectTreeLinkedElsewhereIsNotUsed)
{
    fs::create_directories(m_dir / "doc");
    fs::create_directories(m_dir / "elsewhere/texmf/tlpkg");
    writeFile("elsewhere/texmf/tlpkg/texlive.tlpdb", "name 00texlive.installation\n");
    fs::create_directory_symlink(m_dir / "elsewhere", m_dir / "doc/.maketex");
    CliArgs args;
    args.texFile = writeFile("doc/main.tex", "\\documentclass{article}");

    auto found = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_FALSE(found->extras.installDestination.target);
    EXPECT_FALSE(found->build.texSystemRoots);

    args.installTo = "project";
    auto asked = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(asked.has_value());
    EXPECT_NE(asked.error().find("links outside"), std::string::npos) << asked.error();
}

TEST_F(EffectiveOptionsTest, aProjectTexCannotSearchIsAnError)
{
    fs::create_directories(m_dir / "draft, final");
    CliArgs args;
    args.texFile = writeFile("draft, final/main.tex", "\\documentclass{article}");
    args.installTo = "project";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("TeX cannot search"), std::string::npos) << options.error();
}
#endif

TEST_F(EffectiveOptionsTest, powerConfigFieldsMergeWithCliPrecedence)
{
    Config config;
    config.jobName = "from-config";
    config.warningsAsErrors = true;
    config.failOn = { "undefined-citation" };
    config.ignoreWarnings = { "overfull-hbox" };
    config.searchPaths.texInputs = { "/shared/styles//" };
    config.extraEnv = { { "MY_VAR", "1" } };
    config.contentFilters = { { "aux", "^foo" } };
    config.customTools.push_back(maketex::ToolRecipe {
        .name = "custom",
        .argv = { "tool", "$job" },
        .triggerExtensions = { ".raw" },
    });

    auto fromConfig = assembleOptions(argsWithFile(), config);
    ASSERT_TRUE(fromConfig.has_value()) << fromConfig.error();
    EXPECT_EQ(fromConfig->build.jobName, "from-config");
    EXPECT_TRUE(fromConfig->build.diagnosticPolicy.warningsAsErrors);
    EXPECT_EQ(fromConfig->build.diagnosticPolicy.failOn,
        (std::vector<std::string> { "undefined-citation" }));
    EXPECT_EQ(fromConfig->build.diagnosticPolicy.ignore,
        (std::vector<std::string> { "overfull-hbox" }));
    EXPECT_EQ(fromConfig->build.searchPaths.texInputs,
        (std::vector<std::string> { "/shared/styles//" }));
    EXPECT_EQ(fromConfig->build.customTools.size(), 1u);
    EXPECT_EQ(fromConfig->build.contentFilters.size(), 1u);

    CliArgs args = argsWithFile();
    args.jobName = "from-flag";
    args.warningsAsErrors = false;
    auto fromFlag = assembleOptions(args, config);
    ASSERT_TRUE(fromFlag.has_value()) << fromFlag.error();
    EXPECT_EQ(fromFlag->build.jobName, "from-flag");
    EXPECT_FALSE(fromFlag->build.diagnosticPolicy.warningsAsErrors);
}

// ── Mistakes: what was meant ─────────────────────────────────────────────────

TEST_F(DocumentDiscoveryTest, mistypedCommandsAndFilesAreSuggested)
{
    writeFile("thesis.tex", "\\documentclass{book}\n");
    CliArgs args;
    args.texFile = "biuld";
    auto command = resolve(args);
    ASSERT_FALSE(command.has_value());
    EXPECT_NE(command.error().find("did you mean `maketex build`?"), std::string::npos) << command.error();

    args.texFile = "thesys";
    auto file = resolve(args);
    ASSERT_FALSE(file.has_value());
    EXPECT_NE(file.error().find("did you mean thesis.tex?"), std::string::npos) << file.error();

    // A real file is never taken for a slip.
    writeFile("biuld.tex", "\\documentclass{book}\n");
    args.texFile = "biuld";
    EXPECT_TRUE(resolve(args).has_value());
}

TEST_F(DocumentDiscoveryTest, aFolderIsCalledOne)
{
    fs::create_directories(m_dir / "sub");
    writeFile("sub/paper.tex", "\\documentclass{article}\n");
    CliArgs args;
    args.texFile = "sub";
    auto found = resolve(args);
    ASSERT_FALSE(found.has_value());
    EXPECT_NE(found.error().find("is a folder"), std::string::npos) << found.error();
    EXPECT_NE(found.error().find("paper.tex"), std::string::npos) << found.error();
}

TEST_F(EffectiveOptionsTest, aMissingConfigMainNamesTheConfig)
{
    Config config;
    config.sourceFile = m_dir / "maketex.toml";
    config.main = m_dir / "ghost.tex";
    auto options = assembleOptions(CliArgs { }, config);
    ASSERT_FALSE(options.has_value());
    EXPECT_NE(options.error().find("`main` in " + config.sourceFile.string()), std::string::npos) << options.error();
}

TEST_F(EffectiveOptionsTest, toolListMayHaveSpaces)
{
    auto args = argsWithFile();
    args.tools = "biber, makeindex";
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->build.tools, (std::vector<ToolKind> { ToolKind::Biber, ToolKind::Makeindex }));
}

TEST_F(EffectiveOptionsTest, magicCommentsWithoutEffectAreWarnedAbout)
{
    CliArgs args;
    args.texFile = writeFile("c.tex", "% !TeX root = ../nowhere.tex\n% !TeX program = xelatx\nText.\n");
    auto options = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    ASSERT_EQ(options->warnings.size(), 2u);
    EXPECT_NE(options->warnings[0].find("c.tex:1: `% !TeX root` names ../nowhere.tex, which does not exist"), std::string::npos)
        << options->warnings[0];
    EXPECT_NE(options->warnings[1].find("c.tex:2: `% !TeX program` names xelatx"), std::string::npos)
        << options->warnings[1];
    EXPECT_NE(options->warnings[1].find("did you mean `xelatex`?"), std::string::npos) << options->warnings[1];

    // An engine chosen elsewhere makes the program comment irrelevant.
    args.engine = "xelatex";
    options = assembleOptions(args, std::nullopt);
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->warnings.size(), 1u);
}

// ── Precedence and provenance ────────────────────────────────────────────────

TEST_F(EffectiveOptionsTest, engineFlagBeatsTheConfigsProgram)
{
    Config config;
    config.engine = EngineKind::LuaLaTeX;
    config.engineProgram = "lualatex-dev";

    auto args = argsWithFile();
    args.engine = "pdflatex";
    auto other = assembleOptions(args, config);
    ASSERT_TRUE(other.has_value()) << other.error();
    EXPECT_TRUE(other->build.engineArguments.program.empty());

    // The same engine: the config still says how to run it.
    args.engine = "lualatex";
    auto same = assembleOptions(args, config);
    ASSERT_TRUE(same.has_value()) << same.error();
    EXPECT_EQ(same->build.engineArguments.program, "lualatex-dev");

    args.engine = "pdflatex";
    args.engineProgram = "pdflatex-dev";
    auto both = assembleOptions(args, config);
    ASSERT_TRUE(both.has_value()) << both.error();
    EXPECT_EQ(both->build.engineArguments.program, "pdflatex-dev");
}

TEST_F(EffectiveOptionsTest, configSearchStartsAtTheRootDocument)
{
    fs::create_directories(m_dir / "main");
    fs::create_directories(m_dir / "chapters");
    writeFile("main/main.tex", "\\documentclass{book}\n");
    CliArgs args;
    args.texFile = writeFile("chapters/c.tex", "% !TEX root = ../main/main.tex\n");
    EXPECT_EQ(fs::weakly_canonical(maketex::cli::configSearchDir(args)), fs::weakly_canonical(m_dir / "main"));

    // Without its .tex, too; and where the root is missing, its own folder.
    args.texFile = m_dir / "chapters" / "c";
    EXPECT_EQ(fs::weakly_canonical(maketex::cli::configSearchDir(args)), fs::weakly_canonical(m_dir / "main"));
    args.texFile = writeFile("chapters/d.tex", "% !TEX root = ../nowhere.tex\n");
    EXPECT_EQ(fs::weakly_canonical(maketex::cli::configSearchDir(args)), fs::weakly_canonical(m_dir / "chapters"));
}

TEST_F(EffectiveOptionsTest, settingsNameTheirSource)
{
    Config config;
    config.sourceFile = m_dir / "maketex.toml";
    config.engine = EngineKind::LuaLaTeX;
    config.engineProgram = "lualatex-dev";
    config.maxPasses = 4;
    config.extraEnv = { { "TOKEN", "hunter2" } };
    auto args = argsWithFile();
    args.engine = "xelatex";
    args.synctex = false;

    auto options = assembleOptions(args, config);
    ASSERT_TRUE(options.has_value()) << options.error();
    std::ostringstream out;
    maketex::cli::printSettings(*options, out);
    EXPECT_EQ(out.str(),
        "maketex: config file " + config.sourceFile.string() + "\n"
            + "maketex: engine = xelatex (--engine)\n"
              "maketex: engine-args.program = lualatex-dev, not used (--engine)\n"
              "maketex: synctex = false (--no-synctex)\n"
              "maketex: max-passes = 4 (maketex.toml)\n"
              "maketex: env = TOKEN (maketex.toml)\n");

    auto plain = assembleOptions(argsWithFile(), std::nullopt);
    ASSERT_TRUE(plain.has_value()) << plain.error();
    EXPECT_FALSE(plain->configFile.has_value());
    EXPECT_TRUE(plain->settings.empty());
}

#include "Config.h"

#include "maketex/diagnostics/Categories.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>

namespace fs = std::filesystem;
using maketex::EngineKind;
using maketex::ToolKind;
using maketex::cli::findConfigFile;
using maketex::cli::parseConfig;

namespace {

const std::string kSource = maketex::test_utils::absolutePath("/project/maketex.toml");

} // namespace

TEST(ParseConfig, fullSchema)
{
    auto config = parseConfig(R"(
main = "thesis.tex"
engine = "lualatex"
output-dir = "build"
tools = ["biber", "makeindex"]
shell-escape = true
synctex = true
halt-on-error = false
max-passes = 4

[engine-args]
program = "lualatex-dev"
extra-options = ["-cnf-line=max_print_line=1000"]

[watch]
interval-ms = 150
extra-paths = ["figures"]

[clean]
extra-extensions = [".nav", "snm"]
)",
        kSource);

    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->main, fs::path(maketex::test_utils::absolutePath("/project/thesis.tex")));
    EXPECT_EQ(config->engine, EngineKind::LuaLaTeX);
    EXPECT_EQ(config->outputDir, fs::path(maketex::test_utils::absolutePath("/project/build")));
    EXPECT_EQ(config->tools,
        (std::vector<ToolKind> { ToolKind::Biber, ToolKind::Makeindex }));
    EXPECT_EQ(config->shellEscape, true);
    EXPECT_EQ(config->synctex, true);
    EXPECT_EQ(config->haltOnError, false);
    EXPECT_EQ(config->maxPasses, 4);
    EXPECT_EQ(config->engineProgram, "lualatex-dev");
    EXPECT_EQ(config->engineOptions,
        (std::vector<std::string> { "-cnf-line=max_print_line=1000" }));
    EXPECT_EQ(config->watchIntervalMs, 150);
    ASSERT_EQ(config->watchExtraPaths.size(), 1u);
    EXPECT_EQ(config->watchExtraPaths[0], fs::path(maketex::test_utils::absolutePath("/project/figures")));
    // Extensions are normalized to a leading dot.
    EXPECT_EQ(config->cleanExtraExtensions,
        (std::vector<std::string> { ".nav", ".snm" }));
    EXPECT_TRUE(config->warnings.empty());
}

TEST(ParseConfig, emptyConfigIsValid)
{
    auto config = parseConfig("", kSource);
    ASSERT_TRUE(config.has_value());
    EXPECT_FALSE(config->main.has_value());
    EXPECT_FALSE(config->engine.has_value());
    EXPECT_TRUE(config->warnings.empty());
}

TEST(ParseConfig, absolutePathsAreKept)
{
    auto config = parseConfig("main = \"" + maketex::test_utils::absolutePath("/elsewhere/doc.tex") + "\"", kSource);
    ASSERT_TRUE(config.has_value());
    EXPECT_EQ(config->main, fs::path(maketex::test_utils::absolutePath("/elsewhere/doc.tex")));
}

TEST(ParseConfig, unknownKeysWarnButDoNotFail)
{
    auto config = parseConfig("typo-key = 1\n\n[watch]\nintervall = 2\n", kSource);
    ASSERT_TRUE(config.has_value());
    ASSERT_EQ(config->warnings.size(), 2u);
    EXPECT_NE(config->warnings[0].find("typo-key"), std::string::npos);
    EXPECT_NE(config->warnings[0].find("maketex.toml:1"), std::string::npos);
    EXPECT_NE(config->warnings[1].find("watch.intervall"), std::string::npos);
}

TEST(ParseConfig, unknownEngineFailsWithLine)
{
    auto config = parseConfig("engine = \"tectonic\"\n", kSource);
    ASSERT_FALSE(config.has_value());
    EXPECT_NE(config.error().find("tectonic"), std::string::npos);
    EXPECT_NE(config.error().find("maketex.toml:1"), std::string::npos);
}

TEST(ParseConfig, unknownToolFails)
{
    auto config = parseConfig("tools = [\"biber\", \"frobnicate\"]\n", kSource);
    ASSERT_FALSE(config.has_value());
    EXPECT_NE(config.error().find("frobnicate"), std::string::npos);
}

TEST(ParseConfig, wrongTypeFails)
{
    EXPECT_FALSE(parseConfig("main = 3\n", kSource).has_value());
    EXPECT_FALSE(parseConfig("tools = \"biber\"\n", kSource).has_value());
    EXPECT_FALSE(parseConfig("synctex = \"yes\"\n", kSource).has_value());
}

TEST(ParseConfig, nonPositiveMaxPassesFails)
{
    EXPECT_FALSE(parseConfig("max-passes = 0\n", kSource).has_value());
}

TEST(ParseConfig, hugeMaxPassesFailsInsteadOfWrapping)
{
    // 2^32 + 1 used to narrow to 1.
    EXPECT_FALSE(parseConfig("max-passes = 4294967297\n", kSource).has_value());
}

TEST(ParseConfig, timeoutIsRead)
{
    auto config = parseConfig("timeout = 120\n", kSource);
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->timeoutSeconds, 120);
}

TEST(ParseConfig, tomlSyntaxErrorFails)
{
    auto config = parseConfig("main = \n", kSource);
    ASSERT_FALSE(config.has_value());
    EXPECT_NE(config.error().find("maketex.toml:"), std::string::npos);
}

namespace {

class FindConfigFileTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_findconfig_test"; }
};

} // namespace

TEST_F(FindConfigFileTest, walksUpToTheNearestConfig)
{
    fs::create_directories(m_dir / "a" / "b" / "c");
    std::ofstream(m_dir / "a" / "maketex.toml") << "";

    auto found = findConfigFile(m_dir / "a" / "b" / "c");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, m_dir / "a" / "maketex.toml");
}

TEST_F(FindConfigFileTest, prefersTheClosestConfig)
{
    fs::create_directories(m_dir / "a" / "b");
    std::ofstream(m_dir / "maketex.toml") << "";
    std::ofstream(m_dir / "a" / "maketex.toml") << "";

    auto found = findConfigFile(m_dir / "a" / "b");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, m_dir / "a" / "maketex.toml");
}

TEST_F(FindConfigFileTest, stopsAtTheRepositoryRoot)
{
    // A config above the repository belongs to some other project.
    fs::create_directories(m_dir / "repo" / ".git");
    fs::create_directories(m_dir / "repo" / "paper");
    std::ofstream(m_dir / "maketex.toml") << "";

    EXPECT_FALSE(findConfigFile(m_dir / "repo" / "paper").has_value());
}

TEST_F(FindConfigFileTest, neverReadsTheHomeDirectory)
{
    fs::create_directories(m_dir / "home" / "paper");
    std::ofstream(m_dir / "home" / "maketex.toml") << "main = \"other.tex\"\n";
    const char* savedHome = std::getenv("HOME");
    std::string saved = savedHome ? savedHome : "";
    maketex::test_utils::setEnv("HOME", (m_dir / "home").string());

    auto found = findConfigFile(m_dir / "home" / "paper");
    maketex::test_utils::setEnv("HOME", saved);

    EXPECT_FALSE(found.has_value());
}

TEST(ParseConfig, parsesCustomToolsSearchPathsEnvContentFiltersAndDiagnostics)
{
    auto config = parseConfig(R"(
jobname = "paper"
preamble-cache = true
texinputs = ["styles//", "../common"]
bibinputs = ["../bib"]
bstinputs = ["styles"]
indexstyle = ["styles"]

[env]
FOO = "bar"

[content-filters]
".aux" = "^\\\\myStamp\\{"
eps = "^%%CreationDate: "

[diagnostics]
warnings-as-errors = true
fail-on = ["undefined-citation", "undefined-reference"]
ignore = ["overfull-hbox", "underfull-hbox"]

[[tool]]
name = "nomencl"
command = ["makeindex", "$job.nlo", "-s", "nomencl.ist", "-o", "$job.nls"]
triggers = ["nlo"]
outputs = [".nls"]
working-dir = "output"

[[tool]]
name = "custom-src"
command = ["mytool", "$job"]
triggers = [".raw"]
working-dir = "source"
)",
        kSource);

    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_TRUE(config->warnings.empty());
    EXPECT_EQ(config->jobName, "paper");
    EXPECT_EQ(config->preambleCache, true);
    using maketex::test_utils::absolutePath;
    EXPECT_EQ(config->searchPaths.texInputs,
        (std::vector<std::string> { absolutePath("/project/styles//"), absolutePath("/common") }));
    EXPECT_EQ(config->searchPaths.bibInputs, (std::vector<std::string> { absolutePath("/bib") }));
    EXPECT_EQ(config->searchPaths.bstInputs, (std::vector<std::string> { absolutePath("/project/styles") }));
    EXPECT_EQ(config->searchPaths.indexStyle, (std::vector<std::string> { absolutePath("/project/styles") }));
    ASSERT_EQ(config->extraEnv.size(), 1u);
    EXPECT_EQ(config->extraEnv[0], (std::pair<std::string, std::string> { "FOO", "bar" }));
    EXPECT_EQ(config->contentFilters.size(), 2u);
    EXPECT_EQ(config->warningsAsErrors, true);
    EXPECT_EQ(config->failOn,
        (std::vector<std::string> { "undefined-citation", "undefined-reference" }));
    EXPECT_EQ(config->ignoreWarnings,
        (std::vector<std::string> { "overfull-hbox", "underfull-hbox" }));

    ASSERT_EQ(config->customTools.size(), 2u);
    EXPECT_EQ(config->customTools[0].name, "nomencl");
    EXPECT_EQ(config->customTools[0].triggerExtensions, (std::vector<std::string> { ".nlo" }));
    EXPECT_EQ(config->customTools[0].outputExtensions, (std::vector<std::string> { ".nls" }));
    EXPECT_EQ(config->customTools[0].workingDir, maketex::ToolWorkingDir::Output);
    EXPECT_EQ(config->customTools[1].workingDir, maketex::ToolWorkingDir::Source);
    EXPECT_TRUE(config->customTools[1].outputExtensions.empty());
}

TEST(ParseConfig, rejectsInvalidCustomToolRegexAndJobname)
{
    EXPECT_FALSE(parseConfig("jobname = \"\"\n", kSource).has_value());
    EXPECT_FALSE(parseConfig("[content-filters]\naux = \"[unclosed\"\n", kSource).has_value());
    EXPECT_FALSE(parseConfig("[env]\nNUM = 42\n", kSource).has_value());
    EXPECT_FALSE(parseConfig("[[tool]]\nname = \"x\"\n", kSource).has_value());
    EXPECT_FALSE(parseConfig(
        "[[tool]]\nname = \"x\"\ncommand = [\"echo\"]\ntriggers = [\".in\"]\nworking-dir = \"bad\"\n",
        kSource)
            .has_value());
}

TEST(Config, installToNamesAKnownDestination)
{
    auto config = parseConfig("install-to = \"project\"\n", kSource);
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->installTo, maketex::cli::InstallTarget::Project);

    auto unknown = parseConfig("install-to = \"home\"\n", kSource);
    ASSERT_FALSE(unknown.has_value());
    EXPECT_NE(unknown.error().find("expected project, user, or system"), std::string::npos) << unknown.error();
}

// ── Mistakes: what was meant ─────────────────────────────────────────────────

namespace {

std::string errorFor(std::string_view toml)
{
    auto config = parseConfig(toml, kSource);
    return config ? std::string { } : config.error();
}

std::string onlyWarningFor(std::string_view toml)
{
    auto config = parseConfig(toml, kSource);
    if (!config || config->warnings.size() != 1)
        return { };
    return config->warnings.front();
}

} // namespace

TEST(ParseConfig, unknownCategoriesWarnWithTheClosestOne)
{
    auto misspelled = onlyWarningFor("[diagnostics]\nfail-on = [\"undefined-citations\"]\n");
    EXPECT_NE(misspelled.find("maketex.toml:2: `diagnostics.fail-on` names an unknown category"), std::string::npos)
        << misspelled;
    EXPECT_NE(misspelled.find("did you mean `undefined-citation`?"), std::string::npos) << misspelled;

    auto unlike = onlyWarningFor("[diagnostics]\nignore = [\"nonsense\"]\n");
    EXPECT_NE(unlike.find("`diagnostics.ignore`"), std::string::npos) << unlike;
    EXPECT_EQ(unlike.find("did you mean"), std::string::npos) << unlike;
}

TEST(ParseConfig, everyCategoryMaketexSetsIsKnown)
{
    for (auto category : maketex::diagnostics::kKnownCategories) {
        auto config = parseConfig(std::format("[diagnostics]\nfail-on = [\"{}\"]\n", category), kSource);
        ASSERT_TRUE(config.has_value()) << config.error();
        EXPECT_TRUE(config->warnings.empty()) << category;
    }
}

TEST(ParseConfig, unknownKeysSuggestTheRightNameOrTable)
{
    EXPECT_NE(onlyWarningFor("output_dir = \"x\"\n").find("did you mean `output-dir`?"), std::string::npos);
    EXPECT_NE(onlyWarningFor("warnings-as-errors = true\n").find("it goes under [diagnostics]"), std::string::npos);
    EXPECT_NE(onlyWarningFor("[watch]\nengine = \"xelatex\"\n").find("above the first [table]"), std::string::npos);
}

TEST(ParseConfig, valuesAreNotConverted)
{
    EXPECT_NE(errorFor("max-passes = true\n").find("`max-passes` must be an integer"), std::string::npos);
    EXPECT_NE(errorFor("synctex = 0\n").find("`synctex` must be a boolean"), std::string::npos);
}

TEST(ParseConfig, hugeWatchIntervalFailsInsteadOfWrapping)
{
    auto error = errorFor("[watch]\ninterval-ms = 4294967297\n");
    EXPECT_NE(error.find("`watch.interval-ms` must be an integer from 1 to"), std::string::npos) << error;
}

TEST(ParseConfig, errorsInATableNameTheTableAndAppearOnce)
{
    EXPECT_NE(errorFor("[engine-args]\nprogram = 1\n").find("`engine-args.program` must be a string"), std::string::npos);
    auto error = errorFor("[[tool]]\nname = \"x\"\ncommand = \"echo\"\ntriggers = [\"in\"]\n");
    EXPECT_NE(error.find("`tool.command` must be an array"), std::string::npos) << error;
    EXPECT_EQ(error.find("is required"), std::string::npos) << error;
    EXPECT_NE(errorFor("tools = [\"bibr\"]\n").find("expected biber"), std::string::npos);
}

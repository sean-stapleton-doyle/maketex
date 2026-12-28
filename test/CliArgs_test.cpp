#include "CliArgs.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

using maketex::cli::CliArgs;
using maketex::cli::Command;
using maketex::cli::normalizeArgv;
using maketex::cli::parseCliArgs;

namespace {

std::vector<std::string> args(std::initializer_list<const char*> list)
{
    return { list.begin(), list.end() };
}

} // namespace

TEST(NormalizeArgv, insertsBuildBeforeBareFile)
{
    auto result = normalizeArgv(args({ "thesis.tex" }));
    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[0], "build");
    EXPECT_EQ(result[1], "thesis.tex");
}

TEST(NormalizeArgv, insertsBuildBeforeFlags)
{
    auto result = normalizeArgv(args({ "--verbose", "thesis.tex" }));
    EXPECT_EQ(result[0], "build");
}

TEST(NormalizeArgv, leavesSubcommandsAlone)
{
    EXPECT_EQ(normalizeArgv(args({ "watch", "a.tex" }))[0], "watch");
    EXPECT_EQ(normalizeArgv(args({ "clean" }))[0], "clean");
    EXPECT_EQ(normalizeArgv(args({ "build", "a.tex" }))[0], "build");
}

TEST(NormalizeArgv, leavesGlobalFlagsAlone)
{
    EXPECT_EQ(normalizeArgv(args({ "--help" }))[0], "--help");
    EXPECT_EQ(normalizeArgv(args({ "--version" }))[0], "--version");
}

TEST(NormalizeArgv, emptyArgsBecomeBuild)
{
    // `maketex` alone builds the config's `main` document.
    EXPECT_EQ(normalizeArgv({ }), args({ "build" }));
}

TEST(ParseCliArgs, buildWithAllFlags)
{
    auto result = parseCliArgs(args({ "build", "main.tex",
        "--engine", "lualatex", "--engine-program", "lualatex-dev",
        "--engine-opt", "-cnf-line=x", "--engine-opt", "-y",
        "--tools", "biber,makeindex", "-o", "out",
        "--no-halt-on-error", "--shell-escape", "--synctex",
        "--max-passes", "3", "-v", "--plain", "--no-config" }));

    ASSERT_TRUE(result.args.has_value());
    const CliArgs& parsed = *result.args;
    EXPECT_EQ(parsed.command, Command::Build);
    EXPECT_EQ(parsed.texFile, "main.tex");
    EXPECT_EQ(parsed.engine, "lualatex");
    EXPECT_EQ(parsed.engineProgram, "lualatex-dev");
    EXPECT_EQ(parsed.engineOptions,
        (std::vector<std::string> { "-cnf-line=x", "-y" }));
    EXPECT_EQ(parsed.tools, "biber,makeindex");
    EXPECT_EQ(parsed.outputDir, "out");
    EXPECT_EQ(parsed.haltOnError, false);
    EXPECT_EQ(parsed.shellEscape, true);
    EXPECT_EQ(parsed.synctex, true);
    EXPECT_EQ(parsed.maxPasses, 3);
    EXPECT_TRUE(parsed.verbose);
    EXPECT_TRUE(parsed.plain);
    EXPECT_TRUE(parsed.noConfig);
}

TEST(ParseCliArgs, unspecifiedOptionsStayUnset)
{
    auto result = parseCliArgs(args({ "build", "main.tex" }));
    ASSERT_TRUE(result.args.has_value());
    const CliArgs& parsed = *result.args;
    EXPECT_FALSE(parsed.engine.has_value());
    EXPECT_FALSE(parsed.engineProgram.has_value());
    EXPECT_TRUE(parsed.engineOptions.empty());
    EXPECT_FALSE(parsed.tools.has_value());
    EXPECT_FALSE(parsed.outputDir.has_value());
    EXPECT_FALSE(parsed.haltOnError.has_value());
    EXPECT_FALSE(parsed.shellEscape.has_value());
    EXPECT_FALSE(parsed.synctex.has_value());
    EXPECT_FALSE(parsed.maxPasses.has_value());
    EXPECT_FALSE(parsed.verbose);
    EXPECT_FALSE(parsed.plain);
    EXPECT_FALSE(parsed.noConfig);
}

TEST(ParseCliArgs, watchFlags)
{
    auto result = parseCliArgs(
        args({ "watch", "main.tex", "--interval-ms", "150", "--no-tui" }));
    ASSERT_TRUE(result.args.has_value());
    EXPECT_EQ(result.args->command, Command::Watch);
    EXPECT_EQ(result.args->intervalMs, 150);
    EXPECT_TRUE(result.args->noTui);
}

TEST(ParseCliArgs, cleanFlags)
{
    auto result = parseCliArgs(args({ "clean", "main.tex", "--all", "-n" }));
    ASSERT_TRUE(result.args.has_value());
    EXPECT_EQ(result.args->command, Command::Clean);
    EXPECT_TRUE(result.args->cleanAll);
    EXPECT_TRUE(result.args->dryRun);
}

TEST(ParseCliArgs, updateFlags)
{
    auto plain = parseCliArgs(args({ "update" }));
    ASSERT_TRUE(plain.args.has_value());
    EXPECT_EQ(plain.args->command, Command::Update);
    EXPECT_FALSE(plain.args->updateCheck);
    EXPECT_FALSE(plain.args->updateForce);

    auto flagged = parseCliArgs(args({ "update", "--check", "--force" }));
    ASSERT_TRUE(flagged.args.has_value());
    EXPECT_TRUE(flagged.args->updateCheck);
    EXPECT_TRUE(flagged.args->updateForce);
}

TEST(ParseCliArgs, versionSubcommand)
{
    auto result = parseCliArgs(args({ "version" }));
    ASSERT_TRUE(result.args.has_value());
    EXPECT_EQ(result.args->command, Command::Version);
}

TEST(ParseCliArgs, versionTakesNoBuildFlags)
{
    EXPECT_FALSE(parseCliArgs(args({ "version", "--engine", "xelatex" })).args.has_value());
}

TEST(NormalizeArgv, versionIsASubcommand)
{
    EXPECT_EQ(normalizeArgv(args({ "version" })), args({ "version" }));
}

TEST(NormalizeArgv, updateIsASubcommand)
{
    EXPECT_EQ(normalizeArgv(args({ "update" }))[0], "update");
    EXPECT_EQ(normalizeArgv(args({ "update", "--check" })), args({ "update", "--check" }));
}

TEST(ParseCliArgs, unknownFlagFails)
{
    auto result = parseCliArgs(args({ "build", "--frobnicate" }));
    EXPECT_FALSE(result.args.has_value());
    EXPECT_NE(result.exitCode, 0);
}

TEST(ParseCliArgs, nonPositiveMaxPassesRejected)
{
    auto result = parseCliArgs(args({ "build", "a.tex", "--max-passes", "0" }));
    EXPECT_FALSE(result.args.has_value());
    EXPECT_NE(result.exitCode, 0);
}

TEST(ParseCliArgs, formatOptionOnBuild)
{
    auto result = parseCliArgs(args({ "build", "main.tex", "--format", "json" }));
    ASSERT_TRUE(result.args.has_value());
    ASSERT_TRUE(result.args->format.has_value());
    EXPECT_EQ(*result.args->format, "json");
}

TEST(ParseCliArgs, formatOptionRejectedOnWatch)
{
    // Watch is interactive; machine formats are build-only.
    auto result = parseCliArgs(args({ "watch", "main.tex", "--format", "json" }));
    EXPECT_FALSE(result.args.has_value());
    EXPECT_NE(result.exitCode, 0);
}

TEST(NormalizeArgv, helpWordShowsHelp)
{
    EXPECT_EQ(normalizeArgv(args({ "help" })), args({ "--help" }));
}

TEST(NormalizeArgv, subcommandAfterFlagsMovesToFront)
{
    EXPECT_EQ(normalizeArgv(args({ "--plain", "watch" })), args({ "watch", "--plain" }));
}

TEST(NormalizeArgv, subcommandWordAfterDocumentIsNotACommand)
{
    // The first non-flag is the document; nothing after it is re-read.
    EXPECT_EQ(normalizeArgv(args({ "paper", "watch" }))[0], "build");
}

TEST(ParseCliArgs, negatedFlagsUndoConfig)
{
    auto result = parseCliArgs(args({ "build", "--no-shell-escape", "--no-synctex",
        "--halt-on-error" }));
    ASSERT_TRUE(result.args.has_value());
    EXPECT_EQ(result.args->shellEscape, false);
    EXPECT_EQ(result.args->synctex, false);
    EXPECT_EQ(result.args->haltOnError, true);
}

TEST(ParseCliArgs, usageErrorsExitTwoAndHelpExitsZero)
{
    EXPECT_EQ(parseCliArgs(args({ "build", "--no-such-flag" })).exitCode, maketex::cli::kExitUsage);
    EXPECT_EQ(parseCliArgs(args({ "--help" })).exitCode, maketex::cli::kExitSuccess);
}

TEST(NormalizeArgv, optionValuesAreNotSubcommands)
{
    // `-o build` names an output directory, not the build command.
    EXPECT_EQ(normalizeArgv(args({ "-o", "build" })), args({ "build", "-o", "build" }));
    EXPECT_EQ(normalizeArgv(args({ "--engine-program", "watch", "doc.tex" }))[0], "build");
    // A flag without a value still lets the subcommand through.
    EXPECT_EQ(normalizeArgv(args({ "-o", "out", "--plain", "watch" }))[0], "watch");
    EXPECT_EQ(normalizeArgv(args({ "-vo", "build", "doc.tex" })), args({ "build", "-vo", "build", "doc.tex" }));
}

TEST(ParseCliArgs, engineOptTakesOneValueAndLeavesTheDocument)
{
    for (const auto& line : { args({ "build", "--engine-opt=-file-line-error", "a.tex" }),
             args({ "build", "--engine-opt", "-file-line-error", "a.tex" }) }) {
        auto result = parseCliArgs(line);
        ASSERT_TRUE(result.args.has_value());
        EXPECT_EQ(result.args->texFile, "a.tex");
        EXPECT_EQ(result.args->engineOptions, (std::vector<std::string> { "-file-line-error" }));
    }
}

// ── Mistakes: what was meant ─────────────────────────────────────────────────

namespace {

// The message for a command line that must be refused as a usage error.
std::string errorFor(std::initializer_list<const char*> list)
{
    auto result = parseCliArgs(normalizeArgv(args(list)));
    EXPECT_FALSE(result.args.has_value());
    EXPECT_EQ(result.exitCode, maketex::cli::kExitUsage);
    return result.error;
}

bool contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

} // namespace

TEST(UsageErrors, mistypedOptionsAreNamedWithTheClosestOne)
{
    auto error = errorFor({ "--enigne", "xelatex", "x.tex" });
    EXPECT_TRUE(contains(error, "unknown option --enigne")) << error;
    EXPECT_TRUE(contains(error, "did you mean --engine?")) << error;
    EXPECT_FALSE(contains(error, "x.tex")) << error;

    EXPECT_TRUE(contains(errorFor({ "-engine", "xelatex", "x.tex" }), "did you mean --engine?"));
    auto unlike = errorFor({ "--frobnicate", "x.tex" });
    EXPECT_FALSE(contains(unlike, "did you mean")) << unlike;
    EXPECT_TRUE(contains(unlike, "maketex build --help")) << unlike;
}

TEST(UsageErrors, anotherCommandsOptionSaysSo)
{
    EXPECT_TRUE(contains(errorFor({ "build", "--version" }), "run `maketex --version`"));
    auto error = errorFor({ "watch", "a.tex", "--format", "json" });
    EXPECT_TRUE(contains(error, "it belongs to `maketex build`")) << error;
}

TEST(UsageErrors, mistypedCommandsAreSuggested)
{
    auto error = errorFor({ "wacth", "a.tex" });
    EXPECT_TRUE(contains(error, "no file or command named `wacth`")) << error;
    EXPECT_TRUE(contains(error, "did you mean `maketex watch`?")) << error;
    EXPECT_TRUE(contains(errorFor({ "wacth", "--no-tui", "a.tex" }), "`maketex watch`"));

    auto second = errorFor({ "one.tex", "two.tex" });
    EXPECT_TRUE(contains(second, "unexpected argument `two.tex`")) << second;
    EXPECT_TRUE(contains(second, "one document at a time")) << second;
    EXPECT_TRUE(contains(errorFor({ "version", "a.tex" }), "takes no document"));
}

TEST(UsageErrors, latexmkOptionsNameTheEquivalent)
{
    const std::pair<const char*, std::string_view> cases[] = {
        { "-pdf", "always makes a PDF" },
        { "--pdf", "always makes a PDF" },
        { "-pvc", "`maketex watch`" },
        { "-c", "`maketex clean`" },
        { "-C", "`maketex clean --all`" },
        { "-xelatex", "`--engine xelatex`" },
        { "-lualatex", "`--engine lualatex`" },
        { "-shell-escape", "`--shell-escape`" },
        { "-interaction=nonstopmode", "never stops to ask" },
        { "-f", "`--no-halt-on-error`" },
        { "-g", "`maketex clean`" },
        { "-outdir=build", "use `-o build`" },
        { "-output-directory=build", "use `-o build`" },
        { "-outdir", "`-o <folder>`" },
    };
    for (const auto& [flag, advice] : cases) {
        auto error = errorFor({ flag, "one.tex" });
        EXPECT_TRUE(contains(error, "is a latexmk option")) << flag << ": " << error;
        EXPECT_TRUE(contains(error, advice)) << flag << ": " << error;
    }
    EXPECT_TRUE(contains(errorFor({ "one.tex", "-outdir", "build" }), "latexmk option"));
}

TEST(UsageErrors, aMisreadOutputFolderIsRefused)
{
    EXPECT_TRUE(contains(errorFor({ "-outidr=build", "a.tex" }), "-o <folder>"));
    EXPECT_TRUE(contains(errorFor({ "-output", "a.tex" }), "-o <folder>"));
    EXPECT_TRUE(contains(errorFor({ "-o=build", "a.tex" }), "use `-o build`"));
}

TEST(UsageErrors, ownShortOptionsAndPassedThroughValuesStillWork)
{
    auto result = parseCliArgs(args({ "build", "-obuild", "-v", "--engine-opt", "-interaction=batchmode",
        "--engine-opt=-recorder", "a.tex" }));
    ASSERT_TRUE(result.args.has_value()) << result.error;
    EXPECT_EQ(result.args->outputDir, "build");
    EXPECT_TRUE(result.args->verbose);
    EXPECT_EQ(result.args->engineOptions, args({ "-interaction=batchmode", "-recorder" }));

    auto joined = parseCliArgs(args({ "build", "-vo", "build", "a.tex" }));
    ASSERT_TRUE(joined.args.has_value()) << joined.error;
    EXPECT_EQ(joined.args->outputDir, "build");
    EXPECT_EQ(joined.args->texFile, "a.tex");

    auto dashed = parseCliArgs(args({ "build", "--", "-pdf" }));
    ASSERT_TRUE(dashed.args.has_value()) << dashed.error;
    EXPECT_EQ(dashed.args->texFile, "-pdf");
}

TEST(UsageErrors, countsMustBeWholeNumbers)
{
    for (const char* value : { "0", "-1", "abc", "1.5", "4294967297" }) {
        auto error = errorFor({ "a.tex", "--max-passes", value });
        EXPECT_TRUE(contains(error, "--max-passes: must be a whole number, 1 or more")) << value << ": " << error;
    }
}

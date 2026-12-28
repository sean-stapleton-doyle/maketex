#include "CliArgs.h"

#include "LatexmkFlags.h"
#include "Suggest.h"

#include "maketex/Build.h"

#include <CLI/CLI.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <format>
#include <string_view>
#include <system_error>
#include <utility>

namespace maketex::cli {

namespace {

    // "help" is not a subcommand, but typed like one.
    constexpr auto kCommands = std::to_array<std::string_view>(
        { "build", "watch", "clean", "doctor", "update", "version", "help" });

} // namespace

std::optional<std::string> mistypedCommand(const std::string& word)
{
    auto command = closestMatch(word, kCommands);
    if (!command)
        return std::nullopt;
    return std::format("no file or command named `{}`\n  hint: did you mean `maketex {}`?", word, *command);
}

namespace {

    CLI::Validator wholeNumber()
    {
        return { [](const std::string& text) {
                    int value = 0;
                    const char* end = text.data() + text.size();
                    auto [last, ec] = std::from_chars(text.data(), end, value);
                    if (ec == std::errc { } && last == end && value > 0)
                        return std::string { };
                    return std::format("must be a whole number, 1 or more, but is `{}`", text);
                },
            "POSITIVE" };
    }

    void addInstallMissing(CLI::App& sub, CliArgs& out)
    {
        sub.add_flag_callback(
            "--install-missing", [&out] { out.installMissing = true; },
            "Install missing packages and tools with tlmgr, then rebuild (default; "
            "asks first when the TeX installation is not writable, unless given explicitly)");
        sub.add_flag_callback(
            "--no-install-missing", [&out] { out.installMissing = false; },
            "Only suggest the install command");
        sub.add_option("--install-to", out.installTo,
            "Where to install them: project (.maketex/texmf), user (TEXMFHOME), or "
            "system (default: system if writable, else user)");
    }

    // Options accepted by build and watch alike, bound straight into out.
    void addBuildOptions(CLI::App& sub, CliArgs& out)
    {
        sub.add_option("file", out.texFile, "Root .tex file");
        sub.add_option("--jobname", out.jobName,
            "Override the TeX job name (basename of the PDF and aux files)");
        sub.add_option("--engine", out.engine,
            "TeX engine: pdflatex, xelatex, or lualatex");
        sub.add_option("--engine-program", out.engineProgram,
            "Engine executable to spawn instead of the default");
        // One value each: left to itself, a list option also takes the words
        // after its value, the document's name among them.
        sub.add_option("--engine-opt", out.engineOptions,
               "Extra option passed through to the engine verbatim (repeatable)")
            ->allow_extra_args(false);
        sub.add_option("--tools", out.tools,
            "Comma-separated auxiliary tool roster "
            "(biber,bibtex,makeindex,nomencl,makeglossaries,bib2gls,pythontex)");
        sub.add_option("-o,--output-dir", out.outputDir,
            "Directory for build outputs and the state database");
        // Every boolean has both spellings so a flag can undo the config.
        sub.add_flag_callback(
            "--halt-on-error", [&out] { out.haltOnError = true; },
            "Stop at the first TeX error (default)");
        sub.add_flag_callback(
            "--no-halt-on-error", [&out] { out.haltOnError = false; },
            "Keep compiling past TeX errors");
        sub.add_flag_callback(
            "--shell-escape", [&out] { out.shellEscape = true; },
            "Enable \\write18 shell escapes (minted, svg, ...)");
        sub.add_flag_callback(
            "--no-shell-escape", [&out] { out.shellEscape = false; },
            "Disable shell escapes (default)");
        sub.add_flag_callback(
            "--synctex", [&out] { out.synctex = true; },
            "Generate SyncTeX data (default)");
        sub.add_flag_callback(
            "--no-synctex", [&out] { out.synctex = false; },
            "Skip SyncTeX data");
        sub.add_flag_callback(
            "--preamble-cache", [&out] { out.preambleCache = true; },
            "Cache the compiled preamble as a .fmt format (pdflatex speedup)");
        sub.add_flag_callback(
            "--no-preamble-cache", [&out] { out.preambleCache = false; },
            "Disable precompiled preamble caching (default)");
        sub.add_option("--max-passes", out.maxPasses,
               "Give up after this many engine passes")
            ->check(wholeNumber());
        addInstallMissing(sub, out);
        sub.add_flag_callback(
            "--warnings-as-errors", [&out] { out.warningsAsErrors = true; },
            "Treat any LaTeX or tool warning as a build failure");
        sub.add_flag_callback(
            "--no-warnings-as-errors", [&out] { out.warningsAsErrors = false; },
            "Allow warnings without failing the build (default)");
        sub.add_option("--timeout", out.timeoutSeconds,
               "Kill any engine or tool run that takes longer than this many seconds")
            ->check(wholeNumber());
    }

    void addCommonOptions(CLI::App& sub, CliArgs& out)
    {
        sub.add_flag("-v,--verbose", out.verbose,
            "List every diagnostic, with its raw log context");
        sub.add_flag("--plain", out.plain,
            "Plain text output even on a terminal");
        auto* config = sub.add_option("--config", out.configPath,
                              "Config file to use instead of searching for maketex.toml")
                           ->check(CLI::ExistingFile);
        sub.add_flag("--no-config", out.noConfig, "Ignore any maketex.toml")
            ->excludes(config);
    }

    bool takesValue(const CLI::Option& option) { return option.get_items_expected_max() > 0; }

    std::vector<std::string_view> longOptions(const CLI::App& sub)
    {
        std::vector<std::string_view> names;
        for (const auto* option : sub.get_options())
            names.insert(names.end(), option->get_lnames().begin(), option->get_lnames().end());
        return names;
    }

    // What to say about name ("--enigne", "-x"), which sub does not have.
    std::string unknownOption(const CLI::App& app, const CLI::App& sub, const std::string& name)
    {
        auto message = std::format("unknown option {}\n  hint: ", name);
        const auto bare = std::string_view(name).substr(std::min(name.find_first_not_of('-'), name.size()));
        const auto known = longOptions(sub);
        // One dash instead of two, as TeX programs take them.
        if (std::ranges::contains(known, bare))
            return message + std::format("did you mean --{}?", bare);
        if (auto match = closestMatch(bare, known))
            return message + std::format("did you mean --{}?", *match);
        for (const auto* other : app.get_subcommands([](const CLI::App*) { return true; }))
            if (other->get_option_no_throw(name))
                return message + std::format("it belongs to `maketex {}`", other->get_name());
        return message + std::format("`maketex {} --help` lists the options", sub.get_name());
    }

    // The error in an argument starting with a dash, if CLI11 would misread
    // it or explain it badly. option is the one it names, or null.
    std::optional<std::string> optionProblem(const CLI::App& app, const CLI::App& sub,
        const std::string& arg, const CLI::Option* option)
    {
        const auto equals = arg.find('=');
        const std::string name = arg.substr(0, equals);
        const bool isShort = !arg.starts_with("--");
        if (option && isShort && equals == 2 && takesValue(*option))
            return std::format("cannot read {}\n  hint: use `{} {}`", arg, name, arg.substr(3));
        if (option)
            return std::nullopt;
        if (app.get_option_no_throw(name))
            return std::format("{} takes no command\n  hint: run `maketex {}`", name, name);
        if (auto advice = latexmkAdvice(arg))
            return std::format("{} is a latexmk option\n  hint: {}", name, *advice);
        if (!isShort || std::ranges::contains(longOptions(sub), name.substr(1)))
            return unknownOption(app, sub, name);
        const auto* first = sub.get_option_no_throw(name.substr(0, 2));
        if (!first)
            return unknownOption(app, sub, name);
        // `-ofolder` is fine, but not a mistyped -outdir: it would create a
        // folder with the rest of the word as its name.
        static constexpr auto kFolderOptions = std::to_array<std::string_view>(
            { "outdir", "output-dir", "output-directory", "output" });
        const auto word = std::string_view(name).substr(1);
        if (takesValue(*first)
            && (equals != std::string::npos || std::ranges::contains(kFolderOptions, word)
                || closestMatch(word, kFolderOptions)))
            return std::format("cannot read {}\n  hint: use `-o <folder>` for the output folder", arg);
        return std::nullopt;
    }

    // Whether the argument after arg is its value: `-o build`, `-vo build`.
    bool valueFollows(const CLI::App& sub, const std::string& arg)
    {
        if (arg.contains('='))
            return false;
        if (const auto* option = sub.get_option_no_throw(arg))
            return takesValue(*option);
        if (arg.starts_with("--"))
            return false;
        // Short options in one word: the first with a value takes the rest.
        for (std::size_t i = 1; i < arg.size(); ++i) {
            const auto* option = sub.get_option_no_throw(std::string("-") + arg[i]);
            if (!option)
                return false;
            if (takesValue(*option))
                return i + 1 == arg.size();
        }
        return false;
    }

    bool namesDocument(const std::string& word)
    {
        std::error_code ec;
        return std::filesystem::exists(word, ec) || std::filesystem::exists(word + ".tex", ec);
    }

    // Finds the mistakes CLI11 has no good message for: mistyped commands
    // and options, latexmk's options, and a second document.
    std::optional<std::string> usageProblem(const CLI::App& app, const std::vector<std::string>& args)
    {
        const auto* sub = args.empty() ? nullptr : app.get_subcommand_no_throw(args.front());
        if (!sub)
            return std::nullopt;
        const bool takesDocument = !sub->get_options([](const CLI::Option* o) { return o->get_positional(); }).empty();

        std::vector<std::string> words;
        std::optional<std::string> problem;
        bool onlyWords = false; // after "--"
        for (std::size_t i = 1; i < args.size() && !problem; ++i) {
            const auto& arg = args[i];
            if (onlyWords || arg.size() < 2 || arg.front() != '-') {
                words.push_back(arg);
                continue;
            }
            if (arg == "--") {
                onlyWords = true;
                continue;
            }
            const auto* option = sub->get_option_no_throw(arg.substr(0, arg.find('=')));
            problem = optionProblem(app, *sub, arg, option);
            if (valueFollows(*sub, arg))
                ++i;
        }
        if (!problem && words.size() > (takesDocument ? 1 : 0))
            problem = takesDocument
                ? std::format("unexpected argument `{}`\n  hint: maketex takes one document at a time", words[1])
                : std::format("unexpected argument `{}`\n  hint: `maketex {}` takes no document",
                      words[0], sub->get_name());
        // `maketex wacth a.tex` is read as a build of "wacth": blame that word.
        if (problem && sub->get_name() == "build" && !words.empty() && !namesDocument(words.front()))
            if (auto mistyped = mistypedCommand(words.front()))
                return mistyped;
        return problem;
    }

    // Adds the commands with their options, which parsing stores in out.
    void defineCommands(CLI::App& app, CliArgs& out)
    {
        auto* build = app.add_subcommand("build", "Compile the document once (default)");
        addBuildOptions(*build, out);
        addCommonOptions(*build, out);
        // Build-only: watch is interactive, so machine formats make no sense there.
        build->add_option("--format", out.format,
            "Report format: human (default), json, or github");

        auto* watch = app.add_subcommand("watch", "Rebuild whenever a source file changes");
        addBuildOptions(*watch, out);
        addCommonOptions(*watch, out);
        watch->add_option("--interval-ms", out.intervalMs, "File polling interval")
            ->check(wholeNumber());
        watch->add_flag("--no-tui", out.noTui,
            "Per-build reports on stdout instead of the full-screen interface");

        auto* clean = app.add_subcommand("clean", "Remove generated files");
        clean->add_option("file", out.texFile, "Root .tex file whose outputs to clean");
        clean->add_option("--jobname", out.jobName,
            "Job name whose outputs to clean (if built with --jobname)");
        clean->add_option("-o,--output-dir", out.outputDir,
            "Directory the outputs were built into");
        addCommonOptions(*clean, out);
        clean->add_flag("--all", out.cleanAll,
            "Also remove the PDF, SyncTeX data, and the state database");
        clean->add_flag("-n,--dry-run", out.dryRun,
            "Print what would be removed without deleting anything");

        auto* doctor = app.add_subcommand("doctor",
            "Check that the engines, tools, and packages a build needs are installed");
        doctor->add_option("file", out.texFile, "Document whose requirements to check too");
        addCommonOptions(*doctor, out);
        addInstallMissing(*doctor, out);

        auto* update = app.add_subcommand("update",
            "Replace this maketex with the latest GitHub release");
        update->add_flag("--check", out.updateCheck,
            "Only report whether a newer release exists");
        update->add_flag("--force", out.updateForce,
            "Reinstall the latest release even when already up to date");

        app.add_subcommand("version",
            "Print the maketex version and the platform it was built for");
    }

} // namespace

std::vector<std::string> normalizeArgv(std::vector<std::string> args)
{
    if (args.empty())
        return { "build" }; // the document is found in cwd or the config

    auto isSubcommand = [](std::string_view arg) {
        return arg != "help" && std::ranges::contains(kCommands, arg);
    };

    const std::string& first = args.front();
    if (first == "help")
        return { "--help" };
    if (isSubcommand(first) || first == "--help" || first == "-h" || first == "--version")
        return args;
    // Flags before the subcommand (`maketex --plain watch`): move it to the
    // front. Only the first positional word counts — any later word is the
    // document, so `maketex paper watch` stays a build of paper — and an
    // option's value is not a positional word (`-o build` names a
    // directory, not the build command).
    CLI::App app;
    CliArgs unused;
    defineCommands(app, unused);
    const auto commands = app.get_subcommands({ });
    auto firstNonFlag = args.end();
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (!it->starts_with('-')) {
            firstNonFlag = it;
            break;
        }
        if (it + 1 != args.end() && std::ranges::any_of(commands, [&](const CLI::App* sub) { return valueFollows(*sub, *it); }))
            ++it; // skip the value
    }
    if (firstNonFlag != args.end() && isSubcommand(*firstNonFlag)) {
        auto sub = std::move(*firstNonFlag);
        args.erase(firstNonFlag);
        args.insert(args.begin(), std::move(sub));
        return args;
    }
    args.insert(args.begin(), "build");
    return args;
}

ParseResult parseCliArgs(const std::vector<std::string>& args)
{
    CLI::App app { "maketex — a modern latexmk replacement", "maketex" };
    app.set_version_flag("--version", std::string(maketex::version()));
    app.require_subcommand(1);

    CliArgs out;

    defineCommands(app, out);

    if (auto problem = usageProblem(app, args))
        return { .args = std::nullopt, .exitCode = kExitUsage, .error = std::move(*problem) };

    try {
        // CLI11's vector overload consumes arguments from the back.
        std::vector<std::string> reversed(args.rbegin(), args.rend());
        app.parse(std::move(reversed));
    } catch (const CLI::ParseError& e) {
        // --help/--version exit 0; every usage error exits 2 (CLI11's own
        // codes run past 100 and mean nothing to callers).
        if (e.get_exit_code() == 0)
            return { .args = std::nullopt, .exitCode = app.exit(e) };
        return { .args = std::nullopt, .exitCode = kExitUsage, .error = std::format("{}\n  hint: `maketex {}--help` lists the options", e.what(), app.get_subcommands().empty() ? std::string { } : app.get_subcommands().front()->get_name() + " ") };
    }

    static constexpr std::pair<const char*, Command> kNames[] = {
        { "build", Command::Build }, { "watch", Command::Watch }, { "clean", Command::Clean },
        { "doctor", Command::Doctor }, { "update", Command::Update }, { "version", Command::Version }
    };
    for (const auto& [name, command] : kNames)
        if (app.got_subcommand(name))
            out.command = command;

    return { .args = std::move(out) };
}

} // namespace maketex::cli

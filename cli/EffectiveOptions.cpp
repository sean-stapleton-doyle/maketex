#include "EffectiveOptions.h"

#include "Suggest.h"
#include "TerminalText.h"

#include "maketex/DocumentProbe.h"
#include "maketex/ITool.h"
#include "maketex/ToolFactory.h"
#include "maketex/build/Containment.h"
#include "maketex/build/Environment.h"
#include "maketex/build/TexSystemRoots.h"
#include "maketex/tools/ToolRecipe.h"

#include <algorithm>

#include <array>
#include <format>
#include <functional>
#include <ostream>
#include <ranges>
#include <string_view>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    std::expected<std::vector<ToolKind>, std::string> parseToolList(
        std::string_view list)
    {
        std::vector<ToolKind> kinds;
        for (auto part : std::views::split(list, ',')) {
            std::string_view name(part);
            const auto first = name.find_first_not_of(' ');
            if (first == std::string_view::npos)
                continue;
            name = name.substr(first, name.find_last_not_of(' ') - first + 1);
            auto kind = parseToolKind(name);
            if (!kind)
                return std::unexpected(std::format(
                    "unknown tool: {} (expected {})", name, kToolNames));
            kinds.push_back(*kind);
        }
        return kinds;
    }

    // The file an argument names; its ".tex" is optional.
    fs::path locateDocument(const fs::path& argument)
    {
        auto texFile = fs::absolute(argument);
        if (!fs::is_regular_file(texFile) && texFile.extension() != ".tex") {
            auto withExtension = texFile;
            withExtension += ".tex";
            if (fs::is_regular_file(withExtension))
                return withExtension;
        }
        return texFile;
    }

    // Why texFile, which is not a file, cannot be built, with what may have
    // been meant.
    std::string notADocument(const CliArgs& args, const std::optional<Config>& config, const fs::path& texFile)
    {
        std::error_code ec;
        if (!args.texFile)
            return std::format("`main` in {} names {}, which {}",
                config ? config->sourceFile.string() : "maketex.toml", texFile.string(),
                fs::exists(texFile, ec) ? "is not a file" : "does not exist");
        const fs::path& given = *args.texFile;
        if (fs::is_directory(texFile, ec)) {
            auto roots = findRootDocuments(texFile);
            return std::format("{} is a folder\n  hint: pass a .tex file{}", texFile.string(),
                roots.empty() ? std::string { }
                              : std::format(", such as {}", (given / roots.front().filename()).string()));
        }
        if (args.command == Command::Build)
            if (auto mistyped = mistypedCommand(given.string()))
                return *mistyped;

        auto message = std::format("file not found: {}", texFile.string());
        std::vector<std::string> names;
        for (const auto& entry : fs::directory_iterator(texFile.parent_path(), ec))
            if (entry.path().extension() == ".tex")
                names.push_back(entry.path().filename().string());
        std::ranges::sort(names);
        const std::vector<std::string_view> candidates(names.begin(), names.end());
        auto wanted = texFile.filename();
        if (!wanted.has_extension())
            wanted += ".tex";
        if (auto match = closestMatch(wanted.string(), candidates))
            message += std::format("\n  hint: did you mean {}?",
                (given.parent_path() / *match).string());
        return message;
    }

    std::string describe(const MagicCommentProblem& problem)
    {
        const auto where = std::format("{}:{}: ", problem.file.string(), problem.line);
        std::error_code ec;
        switch (problem.kind) {
        case MagicCommentProblem::Kind::MissingRoot:
            return std::format("{}`% !TeX root` names {}, which {}; building {} itself", where, problem.value,
                fs::exists(problem.file.parent_path() / problem.value, ec) ? "is not a file" : "does not exist",
                problem.file.filename().string());
        case MagicCommentProblem::Kind::RootCycle:
            return std::format("{}`% !TeX root` names {}, which leads back here; ignoring it", where, problem.value);
        case MagicCommentProblem::Kind::UnknownProgram:
            break;
        }
        static constexpr auto kEngines
            = std::to_array<std::string_view>({ "pdflatex", "xelatex", "lualatex" });
        return std::format("{}`% !TeX program` names {}, which is not an engine maketex knows "
                           "(pdflatex, xelatex, or lualatex); ignoring it{}",
            where, problem.value, didYouMean(problem.value, kEngines));
    }

    // The document to build: the positional argument, else the config's
    // `main` (already absolute), else the one document in cwd.
    std::expected<fs::path, std::string> resolveTexFile(const CliArgs& args,
        const std::optional<Config>& config, const fs::path& cwd)
    {
        fs::path texFile;
        if (args.texFile) {
            texFile = locateDocument(*args.texFile);
        } else if (config && config->main) {
            texFile = *config->main;
        } else {
            auto roots = findRootDocuments(cwd);
            if (roots.empty())
                return std::unexpected(std::format(
                    "no LaTeX document in {}: no .tex file there starts with "
                    "\\documentclass (pass a file, or set `main` in maketex.toml)",
                    cwd.string()));
            if (roots.size() == 1) {
                texFile = roots.front();
            } else {
                // Conventional names break the tie.
                auto dirStem = cwd.filename().string() + ".tex";
                for (const auto& name : { std::string("main.tex"), dirStem }) {
                    auto it = std::ranges::find_if(roots,
                        [&](const fs::path& p) { return p.filename() == name; });
                    if (it != roots.end()) {
                        texFile = *it;
                        break;
                    }
                }
                if (texFile.empty()) {
                    std::string names;
                    for (const auto& r : roots)
                        names += (names.empty() ? "" : ", ") + r.filename().string();
                    return std::unexpected(std::format(
                        "several documents in {}: {} — pass one (e.g. `maketex {}`) "
                        "or set `main` in maketex.toml",
                        cwd.string(), names, roots.front().filename().string()));
                }
            }
        }
        if (!fs::is_regular_file(texFile))
            return std::unexpected(notADocument(args, config, texFile));
        return texFile;
    }

    // flag > config > existing default in `target`.
    template <typename T, typename U>
    void merge(T& target, const std::optional<U>& flag,
        const std::optional<U>& fromConfig)
    {
        if (flag)
            target = *flag;
        else if (fromConfig)
            target = *fromConfig;
    }

    // Settles where packages are installed and, for a project with its own
    // package tree, makes builds search it. Returns an error message.
    std::optional<std::string> chooseInstallDestination(EffectiveOptions& out,
        const CliArgs& args, const std::optional<Config>& config)
    {
        auto& build = out.build;
        auto& destination = out.extras.installDestination;
        if (args.installTo) {
            destination.target = parseInstallTarget(*args.installTo);
            if (!destination.target)
                return std::format("unknown install-to: {} (expected project, user, or system)",
                    *args.installTo);
        } else if (config) {
            destination.target = config->installTo;
        }

        // Beside the configuration file, so that its documents share a tree.
        fs::path projectDir = fs::current_path();
        if (config)
            projectDir = config->sourceFile.parent_path();
        else if (!build.texFile.empty())
            projectDir = build.texFile.parent_path();
        const auto tree = fs::absolute(projectPackageTree(projectDir)).lexically_normal();
        // Not through a link that came with the project: tlmgr would write
        // there, and its files would count as the TeX distribution's.
        const bool contained = build::isWithin(tree, tree.parent_path().parent_path());
        if (!destination.target && contained && isPackageTree(tree))
            destination.target = InstallTarget::Project;

        if (destination.target == InstallTarget::Project) {
            if (!contained)
                return std::format("cannot install packages into this project: {} links outside it",
                    tree.string());
            if (!isSearchablePath(tree))
                return std::format("cannot install packages into this project: TeX cannot search {} "
                                   "because of a character in its name (one of , {{ }} $ : ;)",
                    tree.string());
            destination.projectTree = tree;

            constexpr std::string_view kAuxTrees = "TEXMFAUXTREES";
            auto& env = build.extraEnv;
            auto it = std::ranges::find(env, kAuxTrees, &std::pair<std::string, std::string>::first);
            if (it != env.end())
                it->second = auxTreesWith(tree, it->second);
            else
                env.emplace_back(kAuxTrees, auxTreesWith(tree, kpseValue(std::string(kAuxTrees), env)));
            // tlmgr's files, like the rest of the distribution: not sources
            // to hash on every build and watch for edits.
            build.texSystemRoots = texSystemRootsFor(build);
            build.texSystemRoots->push_back(tree);
        }
        destination.env = build::searchPathEnv(build);
        return std::nullopt;
    }

    std::string onOff(bool value) { return value ? "true" : "false"; }

    // The values, each as text by way of toText, in one line.
    template <typename Values, typename ToText = std::identity>
    std::string commaSeparated(const Values& values, ToText toText = { })
    {
        std::string joined;
        for (const auto& value : values)
            joined += (joined.empty() ? "" : ", ") + std::string(std::invoke(toText, value));
        return joined;
    }

    // What flags and the config file set, as merged into options. Keep in
    // step with assembleOptions.
    std::vector<Setting> describeSettings(
        const CliArgs& args, const std::optional<Config>& maybeConfig, const EffectiveOptions& options)
    {
        const Config config = maybeConfig.value_or(Config { });
        const BuildOptions& build = options.build;
        std::vector<Setting> settings;
        auto add = [&](std::string name, std::string_view flag, bool fromFlag, bool fromConfig, std::string value) {
            if (fromFlag || fromConfig)
                settings.push_back({ std::move(name), std::move(value),
                    std::string(fromFlag ? flag : std::string_view("maketex.toml")) });
        };
        auto addList = [&](std::string name, const auto& values, auto toText) {
            add(std::move(name), { }, false, !values.empty(), commaSeparated(values, toText));
        };
        constexpr std::identity kAsIs { };

        add("main", { }, false, !args.texFile && config.main, config.main.value_or("").string());
        add("jobname", "--jobname", args.jobName.has_value(), config.jobName.has_value(), build.jobName.value_or(""));
        add("engine", "--engine", args.engine.has_value(), config.engine.has_value(),
            build.engine ? std::string(engineKindName(*build.engine)) : std::string { });
        if (config.engineProgram && !args.engineProgram && build.engineArguments.program.empty())
            settings.push_back({ "engine-args.program",
                *config.engineProgram + ", not used", "--engine" });
        else
            add("engine-args.program", "--engine-program", args.engineProgram.has_value(),
                config.engineProgram.has_value(), build.engineArguments.program);
        add("engine-args.extra-options", "--engine-opt", !args.engineOptions.empty(), !config.engineOptions.empty(),
            commaSeparated(build.engineArguments.extraOptions));
        add("tools", "--tools", args.tools.has_value(), config.tools.has_value(),
            commaSeparated(build.tools, [](ToolKind kind) { return std::string(createTool(kind)->name()); }));
        add("output-dir", "--output-dir", args.outputDir.has_value(), config.outputDir.has_value(),
            build.outputDir.string());
        add("shell-escape", build.shellEscape ? "--shell-escape" : "--no-shell-escape",
            args.shellEscape.has_value(), config.shellEscape.has_value(), onOff(build.shellEscape));
        add("synctex", build.synctex ? "--synctex" : "--no-synctex",
            args.synctex.has_value(), config.synctex.has_value(), onOff(build.synctex));
        add("preamble-cache", build.preambleCache ? "--preamble-cache" : "--no-preamble-cache",
            args.preambleCache.has_value(), config.preambleCache.has_value(), onOff(build.preambleCache));
        add("halt-on-error", build.haltOnError ? "--halt-on-error" : "--no-halt-on-error",
            args.haltOnError.has_value(), config.haltOnError.has_value(), onOff(build.haltOnError));
        add("max-passes", "--max-passes", args.maxPasses.has_value(), config.maxPasses.has_value(),
            std::to_string(build.maxPasses));
        add("timeout", "--timeout", args.timeoutSeconds.has_value(), config.timeoutSeconds.has_value(),
            std::to_string(args.timeoutSeconds.value_or(config.timeoutSeconds.value_or(0))));
        add("install-missing", options.extras.installMissing ? "--install-missing" : "--no-install-missing",
            args.installMissing.has_value(), config.installMissing.has_value(), onOff(options.extras.installMissing));
        if (args.installTo || config.installTo) {
            const auto target = options.extras.installDestination.target;
            add("install-to", "--install-to", args.installTo.has_value(), true,
                target == InstallTarget::Project    ? "project"
                    : target == InstallTarget::User ? "user"
                                                    : "system");
        }
        addList("texinputs", config.searchPaths.texInputs, kAsIs);
        addList("bibinputs", config.searchPaths.bibInputs, kAsIs);
        addList("bstinputs", config.searchPaths.bstInputs, kAsIs);
        addList("indexstyle", config.searchPaths.indexStyle, kAsIs);
        // Names only: values may be secrets, and patterns say little.
        constexpr auto kName = &std::pair<std::string, std::string>::first;
        addList("env", config.extraEnv, kName);
        addList("content-filters", config.contentFilters, kName);
        addList("tool", config.customTools, &ToolRecipe::name);
        add("diagnostics.warnings-as-errors",
            build.diagnosticPolicy.warningsAsErrors ? "--warnings-as-errors" : "--no-warnings-as-errors",
            args.warningsAsErrors.has_value(), config.warningsAsErrors.has_value(),
            onOff(build.diagnosticPolicy.warningsAsErrors));
        addList("diagnostics.fail-on", config.failOn, kAsIs);
        addList("diagnostics.ignore", config.ignoreWarnings, kAsIs);
        add("watch.interval-ms", "--interval-ms", args.intervalMs.has_value(), config.watchIntervalMs.has_value(),
            std::to_string(options.extras.watchIntervalMs));
        addList("watch.extra-paths", config.watchExtraPaths, [](const fs::path& path) { return path.string(); });
        addList("clean.extra-extensions", config.cleanExtraExtensions, kAsIs);
        return settings;
    }

} // namespace

fs::path configSearchDir(const CliArgs& args)
{
    if (!args.texFile)
        return fs::current_path();
    auto document = locateDocument(*args.texFile);
    if (fs::is_regular_file(document))
        document = resolveRootDocument(document);
    return document.parent_path();
}

void printSettings(const EffectiveOptions& options, std::ostream& out)
{
    if (options.configFile)
        out << "maketex: config file " << terminalSafe(options.configFile->string()) << "\n";
    else
        out << "maketex: no config file\n";
    for (const auto& setting : options.settings)
        out << "maketex: " << setting.name << " = " << terminalSafe(setting.value) << " (" << setting.source << ")\n";
}

std::expected<EffectiveOptions, std::string> assembleOptions(
    const CliArgs& args, const std::optional<Config>& config)
{
    EffectiveOptions out;
    out.command = args.command;
    BuildOptions& build = out.build;

    auto texFile = resolveTexFile(args, config, fs::current_path());
    if (texFile) {
        // "% !TEX root" is followed, so building from a chapter file — what
        // editors do — builds the document it belongs to.
        build.texFile = resolveRootDocument(*texFile);
        const bool engineGiven = args.engine || (config && config->engine);
        for (const auto& problem : magicCommentProblems(*texFile))
            if (!engineGiven || problem.kind != MagicCommentProblem::Kind::UnknownProgram)
                out.warnings.push_back(describe(problem));
    } else if (args.command != Command::Doctor || args.texFile)
        // doctor checks the system even without a document; a document it
        // was explicitly given must exist, though.
        return std::unexpected(texFile.error());

    if (args.jobName) {
        if (args.jobName->empty())
            return std::unexpected("jobname must not be empty");
        build.jobName = *args.jobName;
    } else if (config && config->jobName) {
        build.jobName = *config->jobName;
    }

    if (args.engine) {
        auto kind = parseEngineKind(*args.engine);
        if (!kind)
            return std::unexpected(std::format(
                "unknown engine: {} (expected pdflatex, xelatex, or lualatex)",
                *args.engine));
        build.engine = kind;
    } else if (config && config->engine) {
        build.engine = config->engine;
    }

    // The config's program runs the engine the config is written for: not
    // the one --engine asks for instead.
    const bool otherEngine = args.engine && config && build.engine != config->engine;
    merge(build.engineArguments.program, args.engineProgram,
        config && !otherEngine ? config->engineProgram : std::nullopt);
    if (!args.engineOptions.empty())
        build.engineArguments.extraOptions = args.engineOptions;
    else if (config)
        build.engineArguments.extraOptions = config->engineOptions;

    if (args.tools) {
        auto kinds = parseToolList(*args.tools);
        if (!kinds)
            return std::unexpected(kinds.error());
        build.tools = std::move(*kinds);
    } else if (config && config->tools) {
        build.tools = *config->tools;
    }

    if (args.outputDir)
        build.outputDir = fs::absolute(*args.outputDir);
    else if (config && config->outputDir)
        build.outputDir = *config->outputDir;

    merge(build.haltOnError, args.haltOnError,
        config ? config->haltOnError : std::nullopt);
    merge(build.shellEscape, args.shellEscape,
        config ? config->shellEscape : std::nullopt);
    merge(build.synctex, args.synctex, config ? config->synctex : std::nullopt);
    merge(build.preambleCache, args.preambleCache,
        config ? config->preambleCache : std::nullopt);
    merge(build.maxPasses, args.maxPasses,
        config ? config->maxPasses : std::nullopt);
    if (build.maxPasses <= 0)
        return std::unexpected("max-passes must be positive");
    if (auto timeout = args.timeoutSeconds ? args.timeoutSeconds
                                           : (config ? config->timeoutSeconds : std::nullopt))
        build.processTimeout = std::chrono::seconds(*timeout);

    out.extras.verbose = args.verbose;
    out.extras.plain = args.plain;
    if (args.format) {
        if (*args.format == "human")
            out.extras.format = OutputFormat::Human;
        else if (*args.format == "json")
            out.extras.format = OutputFormat::Json;
        else if (*args.format == "github")
            out.extras.format = OutputFormat::Github;
        else
            return std::unexpected(std::format(
                "unknown format: {} (expected human, json, or github)",
                *args.format));
    }
    merge(out.extras.watchIntervalMs, args.intervalMs,
        config ? config->watchIntervalMs : std::nullopt);
    if (out.extras.watchIntervalMs <= 0)
        return std::unexpected("watch interval must be positive");
    if (config) {
        build.customTools = config->customTools;
        build.searchPaths = config->searchPaths;
        build.extraEnv = config->extraEnv;
        build.contentFilters = config->contentFilters;
        build.diagnosticPolicy.failOn = config->failOn;
        build.diagnosticPolicy.ignore = config->ignoreWarnings;
        out.extras.watchExtraPaths = config->watchExtraPaths;
        out.extras.cleanExtraExtensions = config->cleanExtraExtensions;
    }
    merge(build.diagnosticPolicy.warningsAsErrors, args.warningsAsErrors,
        config ? config->warningsAsErrors : std::nullopt);
    out.extras.cleanAll = args.cleanAll;
    out.extras.dryRun = args.dryRun;
    out.extras.noTui = args.noTui;
    merge(out.extras.installMissing, args.installMissing,
        config ? config->installMissing : std::nullopt);
    out.extras.installMissingRequested = out.extras.installMissing
        && (args.installMissing || (config && config->installMissing));

    if (auto error = chooseInstallDestination(out, args, config))
        return std::unexpected(std::move(*error));

    // The engine refuses to write into a missing -output-directory, and the
    // state database needs it to exist too. Clean must not create anything.
    if ((out.command == Command::Build || out.command == Command::Watch)
        && !build.outputDir.empty()) {
        std::error_code ec;
        fs::create_directories(build.outputDir, ec);
        if (ec)
            return std::unexpected(std::format("cannot create output dir {}: {}\n"
                                               "  hint: choose another folder with -o",
                build.outputDir.string(), ec.message()));
    }

    if (config)
        out.configFile = config->sourceFile;
    out.settings = describeSettings(args, config, out);
    return out;
}

} // namespace maketex::cli

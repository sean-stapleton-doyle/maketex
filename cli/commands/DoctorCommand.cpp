#include "commands/DoctorCommand.h"

#include "PackageHints.h"
#include "PackageInstaller.h"
#include "PathUtil.h"
#include "Platform.h"
#include "TerminalText.h"

#include "maketex/DocumentProbe.h"
#include "maketex/Process.h"
#include "maketex/build/TexSystemRoots.h"
#include "maketex/diagnostics/LogLines.h"
#include "maketex/tools/HashTriggeredTool.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <map>
#include <set>
#include <stop_token>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    using namespace std::chrono_literals;

    // An auxiliary program maketex may run, and what for.
    struct ToolInfo {
        std::string_view program;
        std::string_view versionFlag; // empty: the program has none
        std::string_view purpose;
    };
    constexpr ToolInfo kTools[] = {
        { "bibtex", "--version", "\\bibliography documents" },
        { "biber", "--version", "biblatex documents" },
        { "makeindex", "", "indexes and nomenclature" },
        { "makeglossaries", "--version", "glossaries" },
        { "bib2gls", "--version", "glossaries-extra (bib2gls)" },
        { "pythontex", "--version", "PythonTeX" },
        { "pygmentize", "-V", "minted code listings" },
        { "inkscape", "--version", "svg figures" },
    };

    std::string firstLine(std::string text)
    {
        auto start = text.find_first_not_of(" \n\r");
        if (start == std::string::npos)
            return { };
        text = text.substr(start);
        return text.substr(0, text.find_first_of("\r\n"));
    }

    // The first line `program flag` prints, or empty.
    std::expected<std::string, std::string> versionOf(const fs::path& program, std::string_view flag)
    {
        if (flag.empty())
            return { };
        try {
            auto r = Process(std::vector<std::string> { program.string(), std::string(flag) }).wait({ .timeout = 5s });
            auto line = firstLine(r.stdoutOutput.empty() ? r.stderrOutput : r.stdoutOutput);
            // A timeout says nothing about whether it works (a slow first
            // start); only a clean non-zero exit means it is broken.
            if (r.exitCode > 0) {
                auto errors = firstLine(r.stderrOutput);
                return std::unexpected(errors.empty() ? line : errors);
            }
            return line;
        } catch (const std::system_error&) {
            return { };
        }
    }

    // Which of `files` kpsewhich finds — one process for the whole list.
    // Runs from `workingDir` (the document's directory) in the builds'
    // environment, so local/shared .cls/.sty files and the project's own
    // packages are found just as the engine will find them.
    std::set<std::string> kpsewhichFindTexFiles(const std::vector<std::string>& files,
        const fs::path& workingDir, const Environment& env)
    {
        std::set<std::string> found;
        if (files.empty())
            return found;
        std::vector<std::string> args { "kpsewhich" };
        args.insert(args.end(), files.begin(), files.end());
        try {
            auto r = Process(args, workingDir, env).wait({ .timeout = 30s });
            // splitLines drops the \r of Windows' CRLF output.
            for (const auto& line : diagnostics::splitLines(r.stdoutOutput))
                if (!line.empty())
                    found.insert(fs::path(line).filename().string());
        } catch (const std::system_error&) { // NOLINT(bugprone-empty-catch)
            // kpsewhich unavailable: report every file as not found.
        }
        return found;
    }

    class SystemDoctorEnv final : public IDoctorEnv {
    public:
        explicit SystemDoctorEnv(std::stop_token stop)
            : m_stop(std::move(stop))
        {
        }

        std::optional<fs::path> findProgram(const std::string& name) override
        {
            return maketex::cli::findProgram(name);
        }

        std::expected<std::string, std::string> programVersion(
            const fs::path& program, std::string_view flag) override
        {
            return versionOf(program, flag);
        }

        TexDistribution detectDistribution() override
        {
            return maketex::cli::detectDistribution();
        }

        InstallCapability installCapability(TexDistribution distro, bool interactive,
            const InstallDestination& destination) override
        {
            return maketex::cli::installCapability(distro, interactive, destination);
        }

        PackageLookup packageLookup(TexDistribution distro) override
        {
            return distro == TexDistribution::TexLive ? tlmgrLookup(build::defaultCacheDir(), { .stop = m_stop })
                                                      : PackageLookup { };
        }

        std::expected<bool, TlmgrFailure> tlmgrSelfUpdatePending() override
        {
            return maketex::cli::tlmgrSelfUpdatePending(m_stop);
        }

        DocumentRequirements analyzeRequirements(const fs::path& texFile) override
        {
            return maketex::analyzeRequirements(texFile);
        }

        EngineChoice chooseEngine(const BuildOptions& build) override
        {
            return maketex::chooseEngine(build);
        }

        std::set<std::string> findTexFiles(const std::vector<std::string>& files,
            const fs::path& workingDir, const Environment& buildEnv) override
        {
            return kpsewhichFindTexFiles(files, workingDir, buildEnv);
        }

        InstallReport installMissingPackages(const std::vector<std::string>& packages,
            TexDistribution distro, bool interactive, const InstallDestination& destination,
            std::ostream& log) override
        {
            return maketex::cli::installMissingPackages(packages, distro,
                { .interactive = interactive,
                    .requested = true,
                    .confirm = askOnTerminal,
                    .destination = destination,
                    .stop = m_stop },
                log);
        }

        bool isInteractive() const override
        {
            return stdinIsTerminal() && stderrIsTerminal();
        }

        std::ostream& out() override { return std::cout; }
        std::ostream& err() override { return std::cerr; }

    private:
        std::stop_token m_stop; // ends a running tlmgr
    };

    std::string_view distributionName(TexDistribution d)
    {
        switch (d) {
        case TexDistribution::TexLive:
            return "TeX Live";
        case TexDistribution::Debian:
            return "TeX Live (Debian package)";
        case TexDistribution::Fedora:
            return "TeX Live (Fedora package)";
        case TexDistribution::MiKTeX:
            return "MiKTeX";
        case TexDistribution::Unknown:
            break;
        }
        return "unknown distribution";
    }

    // Prints check lines and counts the problems that matter.
    class Report {
    public:
        explicit Report(std::ostream& out)
            : m_out(out)
        {
        }

        void section(std::string_view title) { m_out << "\n"
                                                     << title << "\n"; }
        void ok(std::string_view what, std::string_view detail = { })
        {
            line("✓", what, detail);
        }
        void info(std::string_view what, std::string_view detail = { })
        {
            line("-", what, detail);
        }
        void warn(std::string_view what, std::string_view detail = { }, std::string_view hint = { })
        {
            line("!", what, detail);
            hintLine(hint);
            ++m_warnings;
        }
        void fail(std::string_view what, std::string_view detail = { }, std::string_view hint = { })
        {
            line("✗", what, detail);
            hintLine(hint);
            ++m_problems;
        }
        int problems() const { return m_problems; }
        int warnings() const { return m_warnings; }

    private:
        void line(std::string_view mark, std::string_view what, std::string_view detail)
        {
            m_out << "  " << mark << " " << what;
            if (!detail.empty())
                m_out << "  " << terminalSafe(detail);
            m_out << "\n";
        }
        void hintLine(std::string_view hint)
        {
            if (!hint.empty())
                m_out << "      hint: " << hint << "\n";
        }

        std::ostream& m_out;
        int m_problems = 0;
        int m_warnings = 0;
    };

    constexpr std::string_view kInstallTexHint
        = "install TeX Live (MacTeX or BasicTeX on macOS), or add its bin directory to PATH";

    // A program the configuration names, found as a build run from
    // workingDir finds it: a name on PATH, a path from that directory.
    std::optional<fs::path> findConfigured(const std::string& program,
        const fs::path& workingDir, IDoctorEnv& env)
    {
        if (fs::path(program).has_parent_path())
            return env.findProgram((workingDir / program).string());
        return env.findProgram(program);
    }

    // The engine program builds start: the configured one, else the engine's own.
    std::string engineProgram(const BuildOptions& build, EngineKind kind)
    {
        return build.engineArguments.program.empty() ? std::string(engineKindName(kind))
                                                     : build.engineArguments.program;
    }

    // What a document lacks: TeX files kpsewhich can't find and programs
    // not on PATH, as missing-file/missing-tool diagnostics (the shape the
    // hint and install code consume).
    std::vector<Diagnostic> documentGaps(const DocumentRequirements& req,
        const fs::path& docDir,
        const std::string& engineProg, const Environment& buildEnv, IDoctorEnv& env)
    {
        std::vector<std::string> files;
        if (!req.documentClass.empty())
            files.push_back(req.documentClass + ".cls");
        for (const auto& p : req.packages)
            files.push_back(p + ".sty");
        auto found = env.findTexFiles(files, docDir, buildEnv);

        std::vector<Diagnostic> gaps;
        // No package provides a program given by its path.
        if (!fs::path(engineProg).has_parent_path() && !env.findProgram(engineProg))
            gaps.push_back({ .message = "engine", .category = "missing-tool", .missingFile = engineProg });
        for (const auto& f : files)
            if (!found.contains(f))
                gaps.push_back({ .message = f, .category = "missing-file", .missingFile = f });
        for (const auto& [program, why] : req.programs)
            if (!env.findProgram(program))
                gaps.push_back({ .message = why, .category = "missing-tool", .missingFile = program });
        return gaps;
    }

    void reportUncheckedTlmgr(Report& report, const TlmgrFailure& failure)
    {
        using Kind = TlmgrFailure::Kind;
        switch (failure.kind) {
        case Kind::Stopped:
            return;
        case Kind::OtherRelease:
            report.warn("tlmgr cannot install packages", failure.detail, repositoryHint(failure));
            return;
        case Kind::Unreachable:
            report.info("tlmgr updates", "could not reach the package repository to check");
            return;
        case Kind::CannotRun:
        case Kind::TimedOut:
        case Kind::Failed:
            report.info("tlmgr updates", "could not check: " + failure.detail);
            return;
        }
    }

    // A TeX Live older than its package repository installs nothing until
    // tlmgr updates itself, so every missing-package install would fail.
    void checkTlmgrCurrent(Report& report, IDoctorEnv& env, InstallCapability::Access access)
    {
        auto pending = env.tlmgrSelfUpdatePending();
        if (!pending)
            reportUncheckedTlmgr(report, pending.error());
        else if (*pending)
            report.warn("tlmgr needs updating", "it refuses to install packages until it updates itself",
                access == InstallCapability::Access::Direct ? "run: tlmgr update --self"
                                                            : "run: " + asAdministrator("tlmgr update --self"));
        else
            report.ok("tlmgr", "up to date with its package repository");
    }

    std::string brokenDetail(const std::string& error)
    {
        return error.empty() ? std::string("installed, but fails when run")
                             : std::format("installed, but fails when run: {}", error);
    }

    struct TexInstallation {
        TexDistribution distro = TexDistribution::Unknown;
        // Without it nobody can say which packages are installed.
        bool kpsewhichWorks = false;
    };

    TexInstallation checkTexInstallation(Report& report, IDoctorEnv& env, bool interactive,
        const InstallDestination& destination)
    {
        report.section("TeX installation");
        TexInstallation tex;
        if (auto kpsewhich = env.findProgram("kpsewhich")) {
            const auto distro = tex.distro = env.detectDistribution();
            auto version = env.programVersion(*kpsewhich, "--version");
            tex.kpsewhichWorks = version.has_value();
            if (version)
                report.ok(distributionName(distro), *version);
            else
                report.fail("kpsewhich", brokenDetail(version.error()),
                    "every build needs it: repair or reinstall TeX, or put a working installation first on PATH");
            auto capability = env.installCapability(distro, interactive, destination);
            switch (capability.access) {
            case InstallCapability::Access::Direct:
                report.ok("package installs", "tlmgr can install into the TeX tree; builds install missing packages");
                break;
            case InstallCapability::Access::Tree:
                report.ok("package installs", capability.reason);
                break;
            case InstallCapability::Access::Sudo:
                report.info("package installs",
                    "builds ask before installing with sudo: " + capability.reason);
                break;
            case InstallCapability::Access::Unavailable:
                report.info("package installs", capability.reason);
                break;
            }
            if (distro == TexDistribution::TexLive)
                checkTlmgrCurrent(report, env, capability.access);
        } else {
            report.fail("no TeX installation on PATH", { }, kInstallTexHint);
        }
        return tex;
    }

    // What to do instead about packages that could not be installed, by the
    // file or program they provide.
    using InstallHints = std::map<std::string, std::string>;

    InstallHints installMissing(const EffectiveOptions& options, const DocumentRequirements& req,
        const fs::path& docDir, const EngineChoice& engine, TexDistribution distro,
        const PackageLookup& lookup, bool interactive, IDoctorEnv& env)
    {
        const auto& destination = options.extras.installDestination;
        auto gaps = documentGaps(req, docDir, engineProgram(options.build, engine.kind),
            destination.env, env);
        if (gaps.empty())
            return { };
        auto plan = planInstall(gaps, lookup);
        if (!plan.unresolved.empty())
            env.err() << std::format("maketex: found no package to install for {}\n", joined(plan.unresolved));
        if (plan.packages.empty())
            return { };

        auto outcome = env.installMissingPackages(plan.packages, distro, interactive, destination, env.err());
        for (const auto& note : outcome.notes) {
            env.err() << "maketex: " << note.message << "\n";
            if (!note.hint.empty())
                env.err() << "  hint: " << note.hint << "\n";
        }
        InstallHints hints;
        for (const auto& gap : gaps)
            if (auto package = packageProviding(gap.missingFile, lookup))
                if (auto hint = outcome.hints.find(*package); hint != outcome.hints.end())
                    hints.emplace(gap.missingFile, hint->second);
        return hints;
    }

    // The usual hint for missing, unless that install was just tried.
    std::string hintUnlessTried(const InstallHints& tried, const std::string& missing, const std::string& usual)
    {
        auto hint = tried.find(missing);
        return hint == tried.end() ? usual : hint->second;
    }

    // A program on PATH that fails when run: a problem when this document
    // needs it, a warning otherwise.
    void reportBroken(Report& report, const std::string& name, const std::string& error, bool needed)
    {
        auto detail = brokenDetail(error);
        if (needed)
            report.fail(name, detail);
        else
            report.warn(name, detail);
    }

    // The program builds start in place of an engine's own.
    void checkConfiguredEngine(Report& report, IDoctorEnv& env,
        const std::string& program, const fs::path& docDir)
    {
        auto path = findConfigured(program, docDir, env);
        if (!path) {
            report.fail(program, "not found — the configured engine program",
                "correct `engine-args.program` in maketex.toml, or remove it to use the standard engine");
            return;
        }
        if (auto version = env.programVersion(*path, "--version"))
            report.ok(program, std::format("the configured engine program  {}", *version));
        else
            reportBroken(report, program, version.error(), /*needed=*/true);
    }

    void checkEngines(Report& report, IDoctorEnv& env, const EffectiveOptions& options,
        const std::optional<DocumentRequirements>& req, const fs::path& docDir,
        const EngineChoice& engine, TexDistribution distro, const PackageLookup& lookup,
        const InstallHints& tried)
    {
        report.section("Engines");
        const auto& configured = options.build.engineArguments.program;
        if (!configured.empty())
            checkConfiguredEngine(report, env, configured, docDir);
        int engines = 0;
        for (auto kind : { EngineKind::PdfLaTeX, EngineKind::XeLaTeX, EngineKind::LuaLaTeX }) {
            std::string name(engineKindName(kind));
            bool needed = req && configured.empty() && engine.kind == kind;
            if (auto path = env.findProgram(name)) {
                ++engines;
                if (auto version = env.programVersion(*path, "--version"))
                    report.ok(name, *version);
                else
                    reportBroken(report, name, version.error(), needed);
            } else if (needed) {
                report.fail(name, "not installed — this document needs it",
                    hintUnlessTried(tried, name, installHint(name, distro, lookup)));
            } else {
                report.info(name, "not installed");
            }
        }
        if (engines == 0 && !req && configured.empty())
            report.fail("no TeX engine installed", { }, kInstallTexHint);
    }

    // The [[tool]] programs. A build starts one only once the document has
    // made a file that triggers it; until then a missing one is a warning.
    void checkCustomTools(Report& report, IDoctorEnv& env, const BuildOptions& build,
        const fs::path& docDir)
    {
        const bool haveDocument = !build.texFile.empty();
        const auto outDir = haveDocument || !build.usesDefaultOutputDir()
            ? build.resolvedOutputDir()
            : docDir / BuildOptions::kDefaultOutputDirName;
        const auto job = haveDocument ? jobNameFor(build) : std::string { };
        for (const auto& recipe : build.customTools) {
            const auto workingDir = recipe.workingDir == ToolWorkingDir::Source ? docDir : outDir;
            const auto argv = HashTriggeredTool(recipe).buildArgs({
                .workingDir = workingDir,
                .jobName = job,
                .outputDir = outDir,
                .sourceDir = docDir,
            });
            if (argv.empty())
                continue;
            if (findConfigured(argv.front(), workingDir, env)) {
                report.ok(recipe.name, std::format("a [[tool]]; runs {}", argv.front()));
                continue;
            }
            const auto detail = std::format("cannot find {}, which this [[tool]] runs", argv.front());
            constexpr std::string_view hint = "install it, or correct the tool's `command` in maketex.toml";
            const bool triggered = haveDocument
                && std::ranges::any_of(recipe.triggerExtensions, [&](const std::string& extension) {
                       std::error_code ec;
                       return fs::exists(outDir / (job + extension), ec);
                   });
            if (triggered)
                report.fail(recipe.name, detail, hint);
            else
                report.warn(recipe.name, detail, hint);
        }
    }

    void checkTools(Report& report, IDoctorEnv& env,
        const std::optional<DocumentRequirements>& req,
        TexDistribution distro, const PackageLookup& lookup, const InstallHints& tried)
    {
        report.section("Tools");
        for (const auto& tool : kTools) {
            std::string name(tool.program);
            auto need = req ? std::ranges::find(req->programs, name, &std::pair<std::string, std::string>::first)
                            : decltype(req->programs.end()) { };
            bool needed = req && need != req->programs.end();
            if (auto path = env.findProgram(name)) {
                auto version = env.programVersion(*path, tool.versionFlag);
                if (!version)
                    reportBroken(report, name, version.error(), needed);
                else
                    report.ok(name, version->empty() ? std::format("for {}", tool.purpose) : *version);
            } else if (needed) {
                report.fail(name, std::format("not installed — this document {}", need->second),
                    hintUnlessTried(tried, name, installHint(name, distro, lookup)));
            } else {
                report.info(name, std::format("not installed (needed for {})", tool.purpose));
            }
        }
    }

    void checkDocument(Report& report, IDoctorEnv& env, const EffectiveOptions& options,
        const DocumentRequirements& req, const fs::path& docDir,
        const EngineChoice& engine, const TexInstallation& tex, const PackageLookup& lookup,
        const InstallHints& tried)
    {
        report.section(std::format("Document {}", options.build.texFile.filename().string()));
        report.ok("engine",
            std::format("{}{}", engineKindName(engine.kind),
                options.build.engine        ? " (set by flag or config)"
                    : engine.reason.empty() ? " (default)"
                                            : " (" + engine.reason + ")"));

        auto gaps = documentGaps(req, docDir, engineProgram(options.build, engine.kind),
            options.extras.installDestination.env, env);

        const std::size_t pkgCount = req.packages.size();
        const bool hasClass = !req.documentClass.empty();
        if (!tex.kpsewhichWorks) {
            report.info("packages", "not checked: kpsewhich, which finds them, does not work");
            std::erase_if(gaps, [](const Diagnostic& d) { return d.category == "missing-file"; });
        }
        auto missingTexFiles = std::ranges::count(gaps, std::string("missing-file"), &Diagnostic::category);
        if (tex.kpsewhichWorks && missingTexFiles == 0) {
            if (hasClass)
                report.ok("packages", std::format("class and {} package{} found", pkgCount, pkgCount == 1 ? "" : "s"));
            else
                report.ok("packages", std::format("{} package{} found", pkgCount, pkgCount == 1 ? "" : "s"));
        }
        // Programs are reported under Tools, which marks the ones this
        // document needs; here only its TeX files.
        for (const auto& gap : gaps)
            if (gap.category == "missing-file")
                report.fail(gap.missingFile, "not installed",
                    hintUnlessTried(tried, gap.missingFile,
                        installHint(gap.missingFile, tex.distro, lookup, options.extras.installDestination)));
        if (req.needsShellEscape && !options.build.shellEscape)
            report.warn("shell escape", "the document runs external programs (minted, svg, tikz externalize)",
                "build with --shell-escape, or set `shell-escape = true` in maketex.toml "
                "(only for documents you trust)");
    }

    void reportConfiguration(Report& report, const EffectiveOptions& options)
    {
        report.section("Configuration");
        if (options.configFile)
            report.info("config file", options.configFile->string());
        else
            report.info("no config file in use");
        for (const auto& setting : options.settings)
            report.info(setting.name, std::format("{} ({})", setting.value, setting.source));
    }

} // namespace

int runDoctorCommand(const EffectiveOptions& options, IDoctorEnv& env)
{
    Report report(env.out());
    reportConfiguration(report, options);
    const bool interactive = env.isInteractive();

    const auto tex = checkTexInstallation(report, env, interactive, options.extras.installDestination);
    const TexDistribution distro = tex.distro;
    const PackageLookup lookup = env.packageLookup(distro);

    // Document requirements (computed first: they decide what's required).
    std::optional<DocumentRequirements> req;
    if (!options.build.texFile.empty())
        req = env.analyzeRequirements(options.build.texFile);
    auto engine = req ? env.chooseEngine(options.build) : EngineChoice { };
    const fs::path docDir = options.build.texFile.empty()
        ? fs::current_path()
        : options.build.texFile.parent_path();

    // doctor diagnoses by default; when --install-missing is given explicitly,
    // install missing engines, tools, and packages before reporting so every
    // section reflects the final state of the system.
    InstallHints tried;
    if (req && options.extras.installMissingRequested && tex.kpsewhichWorks)
        tried = installMissing(options, *req, docDir, engine, distro, lookup, interactive, env);

    checkEngines(report, env, options, req, docDir, engine, distro, lookup, tried);
    checkTools(report, env, req, distro, lookup, tried);
    checkCustomTools(report, env, options.build, docDir);

    if (req) {
        checkDocument(report, env, options, *req, docDir, engine, tex, lookup, tried);
    } else if (options.extras.installMissingRequested) {
        env.out() << "\n";
        report.warn("missing packages", "nothing was installed, because there is no document to check",
            "name one: maketex doctor thesis.tex --install-missing");
    } else {
        env.out() << "\n(pass a document — `maketex doctor thesis.tex` — to check its packages too)\n";
    }

    env.out() << "\n";
    const auto warnings = report.warnings() == 0
        ? std::string { }
        : std::format(", {} warning{}", report.warnings(), report.warnings() == 1 ? "" : "s");
    if (report.problems() == 0)
        env.out() << "maketex doctor: everything needed is installed" << warnings << "\n";
    else
        env.out() << std::format("maketex doctor: {} problem{} found{}\n", report.problems(),
            report.problems() == 1 ? "" : "s", warnings);
    return report.problems() == 0 ? kExitSuccess : kExitEnvironment;
}

int runDoctorCommand(const EffectiveOptions& options)
{
    SystemDoctorEnv env(options.build.stopToken);
    return runDoctorCommand(options, env);
}

} // namespace maketex::cli

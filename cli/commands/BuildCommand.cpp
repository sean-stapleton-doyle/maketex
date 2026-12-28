#include "commands/BuildCommand.h"

#include "PackageHints.h"
#include "PackageInstaller.h"
#include "Platform.h"
#include "render/GithubReport.h"
#include "render/InlineReport.h"
#include "render/JsonReport.h"
#include "render/ProgressLine.h"

#include <algorithm>
#include <exception>
#include <iostream>
#include <stop_token>
#include <utility>

namespace maketex::cli {

namespace {

    class SystemBuildEnv final : public IBuildEnv {
    public:
        explicit SystemBuildEnv(std::stop_token stop)
            : m_stop(std::move(stop))
        {
        }

        BuildResult runBuild(const BuildOptions& options) override
        {
            return maketex::runBuild(options);
        }

        BuildResult buildInstallingMissing(const BuildOptions& options,
            const InstallPolicy& policy, std::ostream& log) override
        {
            return maketex::cli::buildInstallingMissing(options, policy, log);
        }

        void addInstallHints(std::vector<Diagnostic>& diagnostics,
            const InstallDestination& destination) override
        {
            maketex::cli::addInstallHints(diagnostics, destination, m_stop);
        }

        bool confirm(const std::string& question) override
        {
            return askOnTerminal(question);
        }

        bool isStdoutTty() const override { return stdoutIsTerminal(); }

        bool isInteractiveTty() const override
        {
            return stdinIsTerminal() && stderrIsTerminal();
        }

        bool hasNoColor() const override { return colorUnwanted(); }

        std::ostream& out() override { return std::cout; }
        std::ostream& err() override { return std::cerr; }

    private:
        std::stop_token m_stop; // ends a package lookup
    };

} // namespace

int runBuildCommand(const EffectiveOptions& options, IBuildEnv& env)
{
    const bool styled = options.extras.format == OutputFormat::Human
        && useStyledOutput(options.extras.plain, env.isStdoutTty(), env.hasNoColor());
    ProgressLine progress(options.build.texFile.filename().string(), env.out());
    BuildOptions build = options.build;
    if (styled)
        build.observer = [&progress](const BuildEvent& event) { progress.update(event); };
    else
        build.observer = announceWaiting(options.build, env.err());

    BuildResult result;
    bool environmentError = false;
    try {
        if (options.extras.installMissing) {
            // Prompting is only fair on a terminal and
            // with human output (machine formats own stdout).
            InstallPolicy policy {
                .interactive = options.extras.format == OutputFormat::Human
                    && env.isInteractiveTty(),
                .requested = options.extras.installMissingRequested,
                .confirm = [&env](const std::string& q) { return env.confirm(q); },
                .destination = options.extras.installDestination,
            };
            result = env.buildInstallingMissing(build, policy, env.err());
        } else {
            result = env.runBuild(build);
        }
    } catch (const std::exception& e) {
        // Database or filesystem trouble: still one report in the requested
        // format (JSON consumers rely on exactly one document on stdout).
        environmentError = true;
        result.failureKind = FailureKind::Environment;
        result.lastError = e.what();
        result.diagnostics.push_back(Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .message = e.what(),
            .category = "environment",
        });
    }
    progress.clear();
    env.addInstallHints(result.diagnostics, options.extras.installDestination);
    environmentError = environmentError
        || std::ranges::any_of(result.diagnostics,
            [](const Diagnostic& d) { return d.category == "missing-tool"; });

    switch (options.extras.format) {
    case OutputFormat::Json:
        // stdout carries exactly one JSON document; anything else (config
        // warnings, reset notices) belongs on stderr.
        printJsonReport(result, options.build, env.out());
        break;
    case OutputFormat::Github:
        printGithubReport(result, env.out());
        break;
    case OutputFormat::Human:
        printHumanReport(result, options.build, options.extras.verbose,
            styled, env.out(), env.err());
        break;
    }

    if (result.success)
        return kExitSuccess;
    return environmentError ? kExitEnvironment : kExitBuildFailed;
}

int runBuildCommand(const EffectiveOptions& options)
{
    SystemBuildEnv env(options.build.stopToken);
    if (options.build.texSystemRoots)
        refreshFontMaps(options.extras.installDestination, *options.build.texSystemRoots, env.err());
    return runBuildCommand(options, env);
}

} // namespace maketex::cli

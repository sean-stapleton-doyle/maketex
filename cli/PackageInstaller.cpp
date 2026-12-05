#include "PackageInstaller.h"

#include "PathUtil.h"
#include "Platform.h"
#include "TerminalText.h"

#include "maketex/DocumentProbe.h"
#include "maketex/Process.h"
#include "maketex/build/TexSystemRoots.h"
#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <format>
#include <iostream>
#include <set>

#ifndef _WIN32
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;
#endif

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    constexpr int kMaxInstallRounds = 20;

    // Batch-checks the document's preamble packages and required programs so
    // a first-time build on BasicTeX installs all missing preamble packages in
    // one `tlmgr install` call instead of failing one package per round.
    std::vector<Diagnostic> preambleMissingDiagnostics(const fs::path& texFile)
    {
        auto req = analyzeRequirements(texFile);
        std::vector<std::string> files;
        if (!req.documentClass.empty())
            files.push_back(req.documentClass + ".cls");
        for (const auto& p : req.packages)
            files.push_back(p + ".sty");

        std::vector<Diagnostic> missing;
        const fs::path docDir = texFile.parent_path();
        if (!files.empty()) {
            std::vector<std::string> args { "kpsewhich" };
            args.insert(args.end(), files.begin(), files.end());
            try {
                auto r = Process(args, docDir).wait({ .timeout = std::chrono::seconds(30) });
                std::set<std::string> found;
                // splitLines drops the \r of Windows' CRLF output.
                for (const auto& line : diagnostics::splitLines(r.stdoutOutput))
                    if (!line.empty())
                        found.insert(fs::path(line).filename().string());
                for (const auto& f : files) {
                    std::error_code ec;
                    if (!found.contains(f) && !fs::is_regular_file(docDir / f, ec))
                        missing.push_back({ .category = "missing-file", .missingFile = f });
                }
            } catch (const std::system_error&) { // NOLINT(bugprone-empty-catch)
                // kpsewhich unavailable; rely on the engine's own diagnostic.
            }
        }
        for (const auto& [program, why] : req.programs)
            if (!findProgram(program))
                missing.push_back({ .category = "missing-tool", .missingFile = program });
        return missing;
    }

    std::string joined(const std::vector<std::string>& items)
    {
        std::string out;
        for (const auto& item : items)
            out += (out.empty() ? "" : " ") + item;
        return out;
    }

    // Runs argv attached to this terminal (sudo must be able to prompt —
    // Process deliberately gives children /dev/null stdin). Returns the
    // exit code, or -1 when it could not be started.
    int runOnTerminal(const std::vector<std::string>& args)
    {
#ifdef _WIN32
        // Only sudo runs here, and Windows has none: installCapability
        // never answers Access::Sudo there.
        (void)args;
        return -1;
#else
        std::vector<char*> argv;
        for (const auto& a : args)
            argv.push_back(const_cast<char*>(a.c_str())); // NOLINT — POSIX API
        argv.push_back(nullptr);
        // sudo and tlmgr start with default signal handling (see Process),
        // so Ctrl-C reaches them.
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        sigset_t none;
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&attr, &none);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
        pid_t pid;
        int err = ::posix_spawnp(&pid, argv[0], nullptr, &attr, argv.data(), environ);
        posix_spawnattr_destroy(&attr);
        if (err != 0)
            return -1;
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    }

    std::optional<fs::path> texmfRoot()
    {
        try {
            auto r = Process(std::vector<std::string> { "kpsewhich", "-var-value=TEXMFROOT" }).wait({ .timeout = std::chrono::seconds(5) });
            auto root = r.stdoutOutput;
            while (!root.empty() && (root.back() == '\n' || root.back() == '\r'))
                root.pop_back();
            if (r.exitCode != 0 || root.empty())
                return std::nullopt;
            return fs::path(root);
        } catch (const std::system_error&) {
            return std::nullopt;
        }
    }

} // namespace

InstallCapability installCapability(TexDistribution distro, bool interactive)
{
    using Access = InstallCapability::Access;
    if (distro != TexDistribution::TexLive)
        return { Access::Unavailable,
            "automatic installs need TeX Live's tlmgr; this distribution installs packages "
            "through its own package manager" };
    auto root = texmfRoot();
    if (!root)
        return { Access::Unavailable, "kpsewhich could not locate the TeX Live tree" };
    // tlmgr writes its package database (tlpkg/) and the files (texmf-dist/).
    bool writable = isWritableDirectory(*root / "tlpkg") && isWritableDirectory(*root / "texmf-dist");
    if (writable)
        return { Access::Direct, { } };
#ifdef _WIN32
    return { Access::Unavailable,
        std::format("{} is not writable: run the suggested command from an administrator "
                    "terminal",
            root->string()) };
#endif
    if (interactive)
        return { Access::Sudo, std::format("{} is owned by root: tlmgr runs under sudo", root->string()) };
    return { Access::Unavailable,
        std::format("{} is not writable and maketex can't ask for a password here; run the "
                    "suggested command, or make the tree yours once: sudo chown -R $(whoami) {}",
            root->string(), root->string()) };
}

InstallPlan planInstall(const std::vector<Diagnostic>& diagnostics, const PackageLookup& lookup)
{
    InstallPlan plan;
    std::set<std::string> seen;
    for (const auto& d : diagnostics) {
        if (!isInstallable(d) || !seen.insert(d.missingFile).second)
            continue;
        if (auto package = packageProviding(d.missingFile, lookup)) {
            if (std::ranges::find(plan.packages, *package) == plan.packages.end())
                plan.packages.push_back(*package);
        } else {
            plan.unresolved.push_back(d.missingFile);
        }
    }
    return plan;
}

bool installPackages(const std::vector<std::string>& packages,
    InstallCapability::Access access, std::ostream& log)
{
    if (packages.empty() || access == InstallCapability::Access::Unavailable)
        return false;
    std::vector<std::string> args;
    if (access == InstallCapability::Access::Sudo)
        args.emplace_back("sudo");
    args.insert(args.end(), { "tlmgr", "install" });
    args.insert(args.end(), packages.begin(), packages.end());
    log << "maketex: installing " << joined(packages) << " ("
        << (access == InstallCapability::Access::Sudo ? "sudo " : "") << "tlmgr install)\n";
    log.flush();

    if (access == InstallCapability::Access::Sudo)
        return runOnTerminal(args) == 0;
    try {
        auto r = Process(args).wait({ .timeout = std::chrono::minutes(10) });
        if (r.exitCode != 0) {
            log << terminalSafe(r.stdoutOutput) << terminalSafe(r.stderrOutput);
            return false;
        }
        return true;
    } catch (const std::system_error& e) {
        log << "maketex: cannot run tlmgr: " << e.what() << "\n";
        return false;
    }
}

std::optional<bool> parseSelfUpdateListing(std::string_view listing)
{
    // `tlmgr --machine-readable update --list` prints one line per pending
    // update between these markers, ending lines with \r\n on Windows.
    constexpr std::string_view kHeaderEnd = "end-of-header";
    constexpr std::string_view kUpdatesEnd = "end-of-updates";
    auto header = listing.find(kHeaderEnd);
    if (header == std::string_view::npos)
        return std::nullopt;
    auto lineEnd = listing.find('\n', header);
    if (lineEnd == std::string_view::npos)
        return std::nullopt;
    auto body = listing.substr(lineEnd + 1);
    auto end = body.find(kUpdatesEnd);
    if (end == std::string_view::npos)
        return std::nullopt;
    body = body.substr(0, end);
    return body.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

std::optional<bool> tlmgrSelfUpdatePending()
{
    try {
        auto r = Process(std::vector<std::string> { "tlmgr", "--machine-readable", "update", "--list", "--self" })
                     .wait({ .timeout = std::chrono::minutes(1) });
        if (r.exitCode != 0)
            return std::nullopt;
        return parseSelfUpdateListing(r.stdoutOutput);
    } catch (const std::system_error&) {
        return std::nullopt;
    }
}

namespace {

    bool updateTlmgr(InstallCapability::Access access, std::ostream& log)
    {
        std::vector<std::string> args;
        if (access == InstallCapability::Access::Sudo)
            args.emplace_back("sudo");
        args.insert(args.end(), { "tlmgr", "update", "--self" });
        log << "maketex: updating tlmgr (" << joined(args) << ")\n";
        log.flush();
        if (access == InstallCapability::Access::Sudo)
            return runOnTerminal(args) == 0;
        try {
            auto r = Process(args).wait({ .timeout = std::chrono::minutes(10) });
            if (r.exitCode != 0)
                log << terminalSafe(r.stdoutOutput) << terminalSafe(r.stderrOutput);
            return r.exitCode == 0;
        } catch (const std::system_error& e) {
            log << "maketex: cannot run tlmgr: " << e.what() << "\n";
            return false;
        }
    }

    Diagnostic installNote(std::string message)
    {
        return Diagnostic {
            .severity = Diagnostic::Severity::Info,
            .message = std::move(message),
            .category = "install",
        };
    }

} // namespace

InstallRecovery recoverFailedInstall(const std::vector<std::string>& packages,
    InstallCapability::Access access, const InstallPolicy& policy, std::ostream& log)
{
    if (tlmgrSelfUpdatePending() != true)
        return { .note = installNote(std::format(
                     "tlmgr install {} failed (see its output above)", joined(packages))) };

    const std::string update = access == InstallCapability::Access::Sudo
        ? "sudo tlmgr update --self"
        : "tlmgr update --self";
    if (policy.interactive && policy.confirm
        && policy.confirm(std::format("maketex: tlmgr must update itself before it can install "
                                      "packages. Run `{}` now?",
            update))
        && updateTlmgr(access, log) && installPackages(packages, access, log))
        return { .installed = true,
            .note = installNote(std::format("updated tlmgr ({}), then installed {}", update, joined(packages))) };
    return { .note = installNote(std::format(
                 "tlmgr must update itself before it can install {}: run `{}`, then build again",
                 joined(packages), update)) };
}

bool askOnTerminal(const std::string& question)
{
    std::cerr << question << " [Y/n] " << std::flush;
    std::string answer;
    if (!std::getline(std::cin, answer))
        return false;
    return answer.empty() || answer.front() == 'y' || answer.front() == 'Y';
}

BuildResult buildInstallingMissing(const BuildOptions& options, const InstallPolicy& policy,
    std::ostream& log)
{
    std::vector<Diagnostic> notes;
    std::set<std::string> attempted;
    std::optional<TexDistribution> distro;
    std::optional<InstallCapability> capability;
    PackageLookup lookup;

    BuildResult result;
    bool confirmed = false;
    bool checkedPreamble = false;
    for (int round = 0; round <= kMaxInstallRounds; ++round) {
        result = runBuild(options);
        if (result.success || round == kMaxInstallRounds)
            break;

        // Only pay for kpsewhich / tlmgr when the build actually failed for
        // something installable.
        bool hasInstallable = std::ranges::any_of(result.diagnostics, isInstallable);
        if (!hasInstallable)
            break;

        if (!distro) {
            distro = detectDistribution();
            if (*distro == TexDistribution::TexLive)
                lookup = tlmgrLookup(build::defaultCacheDir());
        }

        // On the first missing-package failure, also scan the preamble so all
        // missing declared packages/tools install in a single tlmgr invocation.
        std::vector<Diagnostic> toPlan = result.diagnostics;
        if (!checkedPreamble && *distro == TexDistribution::TexLive) {
            checkedPreamble = true;
            auto extra = preambleMissingDiagnostics(options.texFile);
            toPlan.insert(toPlan.end(), extra.begin(), extra.end());
        }

        auto plan = planInstall(toPlan, lookup);
        std::erase_if(plan.packages, [&](const std::string& p) { return attempted.contains(p); });
        if (plan.packages.empty())
            break;

        if (!capability)
            capability = installCapability(*distro, policy.interactive);
        if (capability->access == InstallCapability::Access::Unavailable) {
            if (policy.requested)
                notes.push_back(Diagnostic {
                    .severity = Diagnostic::Severity::Info,
                    .message = std::format("--install-missing could not install {}: {}",
                        joined(plan.packages), capability->reason),
                    .category = "install",
                });
            break;
        }
        // Installing by default must not spring a password prompt on
        // someone who never asked: say what is about to happen first. Once
        // confirmed for this build, follow-up transitive dependencies install
        // without asking again.
        if (capability->access == InstallCapability::Access::Sudo && !policy.requested && !confirmed) {
            auto question = std::format("maketex: {} {} not installed. Install with `sudo tlmgr install {}`?",
                joined(plan.packages), plan.packages.size() == 1 ? "is" : "are", joined(plan.packages));
            if (!policy.confirm || !policy.confirm(question))
                break;
            confirmed = true;
        }
        for (const auto& p : plan.packages)
            attempted.insert(p);
        if (!installPackages(plan.packages, capability->access, log)) {
            auto recovery = recoverFailedInstall(plan.packages, capability->access, policy, log);
            notes.push_back(std::move(recovery.note));
            if (recovery.installed)
                continue;
            break;
        }
        notes.push_back(Diagnostic {
            .severity = Diagnostic::Severity::Info,
            .message = std::format("installed {} with tlmgr", joined(plan.packages)),
            .category = "install",
        });
    }
    result.diagnostics.insert(result.diagnostics.begin(), notes.begin(), notes.end());
    return result;
}

} // namespace maketex::cli

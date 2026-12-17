#include "PackageInstaller.h"

#include "CtanMirror.h"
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
    std::vector<Diagnostic> preambleMissingDiagnostics(
        const fs::path& texFile, const Environment& env)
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
                auto r = Process(args, docDir, env).wait({ .timeout = std::chrono::seconds(30) });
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

std::string joined(const std::vector<std::string>& items)
{
    std::string out;
    for (const auto& item : items)
        out += (out.empty() ? "" : " ") + item;
    return out;
}

InstallCapability installCapability(TexDistribution distro, bool interactive,
    const InstallDestination& destination)
{
    using Access = InstallCapability::Access;
    if (distro != TexDistribution::TexLive)
        return { Access::Unavailable,
            "automatic installs need TeX Live's tlmgr; this distribution installs packages "
            "through its own package manager" };
    if (destination.target == InstallTarget::Project)
        return { .access = Access::Tree,
            .reason = std::format("into this project only: {}", destination.projectTree.string()),
            .tree = destination.projectTree,
            .place = "this project (.maketex/texmf)",
            .env = projectTreeEnv(destination) };

    auto root = texmfRoot();
    if (!root)
        return { Access::Unavailable, "kpsewhich could not locate the TeX Live tree" };
    // tlmgr writes its package database (tlpkg/) and the files (texmf-dist/).
    const bool writable = isWritableDirectory(*root / "tlpkg") && isWritableDirectory(*root / "texmf-dist");
    if (writable && destination.target != InstallTarget::User)
        return { Access::Direct, { } };

    if (destination.target != InstallTarget::System) {
        auto tree = firstTree(kpseValue("TEXMFHOME", destination.env));
        if (tree.empty())
            return { Access::Unavailable, "TEXMFHOME, the user's own package tree, is not set" };
        auto reason = std::format("into your own tree, {}", tree.string());
#ifndef _WIN32
        if (!writable)
            reason += std::format("; to install into the TeX installation instead, make it yours "
                                  "once: sudo chown -R $(whoami) {}",
                root->string());
#endif
        auto place = tree.string();
        return { .access = Access::Tree,
            .reason = std::move(reason),
            .tree = std::move(tree),
            .place = std::move(place),
            .env = destination.env };
    }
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

TreeInstall installPackages(const std::vector<std::string>& packages,
    const InstallCapability& capability, std::ostream& log)
{
    using Access = InstallCapability::Access;
    if (packages.empty() || capability.access == Access::Unavailable)
        return { };
    if (capability.access == Access::Tree) {
        log << "maketex: installing " << joined(packages) << " into " << terminalSafe(capability.place) << "\n";
        log.flush();
        return installIntoTree(packages, capability.tree, capability.env, log);
    }
    std::vector<std::string> args;
    if (capability.access == Access::Sudo)
        args.emplace_back("sudo");
    args.emplace_back("tlmgr");
    const auto repository = repositoryArguments();
    args.insert(args.end(), repository.begin(), repository.end());
    args.emplace_back("install");
    args.insert(args.end(), packages.begin(), packages.end());
    log << "maketex: installing " << joined(packages) << " ("
        << (capability.access == Access::Sudo ? "sudo " : "") << "tlmgr install)\n";
    log.flush();

    if (capability.access == Access::Sudo)
        return { .succeeded = runOnTerminal(args) == 0 };
    try {
        auto r = Process(args).wait({ .timeout = std::chrono::minutes(10) });
        if (r.exitCode != 0) {
            log << terminalSafe(r.stdoutOutput) << terminalSafe(r.stderrOutput);
            return { };
        }
        return { .succeeded = true };
    } catch (const std::system_error& e) {
        log << "maketex: cannot run tlmgr: " << e.what() << "\n";
        return { };
    }
}

std::string systemInstallCommand(const std::vector<std::string>& packages)
{
    auto command = "tlmgr install " + joined(packages);
    const bool direct = installCapability(TexDistribution::TexLive, false,
                            { .target = InstallTarget::System })
                            .access
        == InstallCapability::Access::Direct;
    return direct ? command : asAdministrator(command);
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
    const InstallCapability& capability, const InstallPolicy& policy, std::ostream& log)
{
    // In user mode tlmgr does not insist on updating itself first.
    if (capability.access == InstallCapability::Access::Tree || tlmgrSelfUpdatePending() != true)
        return { .note = installNote(std::format(
                     "tlmgr install {} failed (see its output above)", joined(packages))) };

    const std::string update = capability.access == InstallCapability::Access::Sudo
        ? "sudo tlmgr update --self"
        : "tlmgr update --self";
    if (policy.interactive && policy.confirm
        && policy.confirm(std::format("maketex: tlmgr must update itself before it can install "
                                      "packages. Run `{}` now?",
            update))
        && updateTlmgr(capability.access, log) && installPackages(packages, capability, log).succeeded)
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

namespace {

    // The installs of one buildInstallingMissing call: what it may do, what
    // it was told, and the notes it leaves on the result.
    class InstallSession {
    public:
        InstallSession(const InstallPolicy& policy, TexDistribution distro, std::ostream& log)
            : m_policy(policy)
            , m_distro(distro)
            , m_log(log)
            , m_capability(installCapability(distro, policy.interactive, policy.destination))
        {
        }

        // Installs what it can of packages. False when nothing was
        // installed, so building again cannot help.
        bool install(const std::vector<std::string>& packages)
        {
            using Access = InstallCapability::Access;
            if (m_capability.access == Access::Unavailable) {
                if (m_policy.requested || m_policy.destination.target)
                    note(std::format("could not install {}: {}", joined(packages), m_capability.reason));
                return false;
            }
            if (!mayInstall(packages))
                return false;

            auto outcome = installPackages(packages, m_capability, m_log);
            if (!outcome.succeeded) {
                auto recovery = recoverFailedInstall(packages, m_capability, m_policy, m_log);
                m_notes.push_back(std::move(recovery.note));
                return recovery.installed;
            }
            auto installed = packages;
            std::erase_if(installed, [&](const std::string& p) {
                return std::ranges::contains(outcome.refused, p);
            });
            if (!installed.empty())
                note(std::format("installed {} with tlmgr{}", joined(installed),
                    m_capability.access == Access::Tree ? " into " + m_capability.place : ""));
            const bool rest = !outcome.refused.empty() && installIntoSystem(outcome.refused);
            return !installed.empty() || rest;
        }

        const std::vector<Diagnostic>& notes() const { return m_notes; }
        // Packages that only the TeX installation can hold and that were
        // not installed there.
        const std::vector<std::string>& left() const { return m_left; }

    private:
        void note(std::string message) { m_notes.push_back(installNote(std::move(message))); }

        bool ask(const std::string& question) const
        {
            return m_policy.interactive && m_policy.confirm && m_policy.confirm(question);
        }

        // Installing by default must not spring a password prompt, or a
        // package tree in the home directory, on someone who never asked:
        // say what is about to happen first. Once confirmed for this build,
        // follow-up transitive dependencies install without asking again.
        bool mayInstall(const std::vector<std::string>& packages)
        {
            using Access = InstallCapability::Access;
            const bool chosen = m_policy.requested
                || (m_capability.access == Access::Tree && m_policy.destination.target);
            if (chosen || m_confirmed || m_capability.access == Access::Direct)
                return true;
            const auto missing = std::format("maketex: {} {} not installed. ", joined(packages),
                packages.size() == 1 ? "is" : "are");
            m_confirmed = ask(missing
                + (m_capability.access == Access::Tree
                        ? std::format("Install into {} (no sudo needed)?", m_capability.place)
                        : std::format("Install with `sudo tlmgr install {}`?", joined(packages))));
            return m_confirmed;
        }

        // For packages tlmgr refuses to install into a user's or project's
        // tree. Changing the TeX installation is then a new question, unless
        // an install was requested without saying where.
        bool installIntoSystem(const std::vector<std::string>& packages)
        {
            using Access = InstallCapability::Access;
            const auto system = installCapability(m_distro, m_policy.interactive,
                { .target = InstallTarget::System });
            const auto command = systemInstallCommand(packages);
            const bool chosen = m_policy.requested && !m_policy.destination.target;
            const bool may = system.access != Access::Unavailable
                && (chosen
                    || ask(std::format("maketex: tlmgr can install {} only into the TeX installation. "
                                       "Install with `{}`?",
                        joined(packages), command)));
            if (may && installPackages(packages, system, m_log).succeeded) {
                note(std::format("installed {} with tlmgr into the TeX installation", joined(packages)));
                return true;
            }
            note(std::format("tlmgr can install {} only into the TeX installation: run `{}`",
                joined(packages), command));
            m_left.insert(m_left.end(), packages.begin(), packages.end());
            return false;
        }

        const InstallPolicy& m_policy;
        TexDistribution m_distro;
        std::ostream& m_log;
        InstallCapability m_capability;
        bool m_confirmed = false;
        std::vector<Diagnostic> m_notes;
        std::vector<std::string> m_left;
    };

} // namespace

BuildResult buildInstallingMissing(const BuildOptions& options, const InstallPolicy& policy,
    std::ostream& log)
{
    std::set<std::string> attempted;
    std::optional<TexDistribution> distro;
    std::optional<InstallSession> session;
    PackageLookup lookup;

    BuildResult result;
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
            auto extra = preambleMissingDiagnostics(options.texFile, policy.destination.env);
            toPlan.insert(toPlan.end(), extra.begin(), extra.end());
        }

        auto plan = planInstall(toPlan, lookup);
        std::erase_if(plan.packages, [&](const std::string& p) { return attempted.contains(p); });
        if (plan.packages.empty())
            break;
        attempted.insert(plan.packages.begin(), plan.packages.end());

        if (!session)
            session.emplace(policy, *distro, log);
        if (!session->install(plan.packages))
            break;
    }
    if (!session)
        return result;

    // The usual hint would suggest the install that tlmgr just refused.
    for (auto& d : result.diagnostics) {
        if (!d.hint.empty() || !isInstallable(d))
            continue;
        auto package = packageProviding(d.missingFile, lookup);
        if (package && std::ranges::contains(session->left(), *package))
            d.hint = "install it: " + systemInstallCommand({ *package });
    }
    result.diagnostics.insert(result.diagnostics.begin(),
        session->notes().begin(), session->notes().end());
    return result;
}

} // namespace maketex::cli

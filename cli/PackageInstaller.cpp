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
#include <iterator>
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
        const fs::path& texFile, const Environment& env, const std::stop_token& stop)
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
                auto r = Process(args, docDir, env).wait({ .timeout = std::chrono::seconds(30), .stop = stop });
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

    // Runs tlmgr with args on the TeX installation, under sudo on the
    // terminal if need be. What it printed goes to log if it fails.
    std::optional<TlmgrFailure> changeInstallation(std::vector<std::string> args, bool sudo,
        std::ostream& log, const std::stop_token& stop)
    {
        if (sudo && !stop.stop_requested()) {
            args.insert(args.begin(), { "sudo", "tlmgr" });
            if (runOnTerminal(args) == 0)
                return std::nullopt;
            // Ctrl-C reaches sudo and tlmgr as it does maketex.
            if (stop.stop_requested())
                return TlmgrFailure { .kind = TlmgrFailure::Kind::Stopped,
                    .detail = "tlmgr was stopped before it finished",
                    .interrupted = true };
            return TlmgrFailure { };
        }
        auto run = runTlmgr(std::move(args), { .timeout = std::chrono::minutes(10), .stop = stop });
        if (run)
            return std::nullopt;
        logFailure(run.error(), log);
        return std::move(run.error());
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
    const InstallCapability& capability, std::ostream& log, const std::stop_token& stop)
{
    using Access = InstallCapability::Access;
    if (packages.empty() || capability.access == Access::Unavailable)
        return { };
    if (capability.access == Access::Tree) {
        log << "maketex: installing " << joined(packages) << " into " << terminalSafe(capability.place) << "\n";
        log.flush();
        return installIntoTree(packages, capability.tree, capability.env, log, stop);
    }
    const bool sudo = capability.access == Access::Sudo;
    auto args = repositoryArguments(/*forUserTree=*/false, stop);
    args.emplace_back("install");
    args.insert(args.end(), packages.begin(), packages.end());
    log << "maketex: installing " << joined(packages) << " (" << (sudo ? "sudo " : "") << "tlmgr install)\n";
    log.flush();
    auto failure = changeInstallation(std::move(args), sudo, log, stop);
    return { .succeeded = !failure, .failure = std::move(failure) };
}

std::string installationCommand(std::string_view command)
{
    const bool direct = installCapability(TexDistribution::TexLive, false,
                            { .target = InstallTarget::System })
                            .access
        == InstallCapability::Access::Direct;
    return direct ? std::string(command) : asAdministrator(command);
}

std::string systemInstallCommand(const std::vector<std::string>& packages)
{
    return installationCommand("tlmgr install " + joined(packages));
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

std::expected<bool, TlmgrFailure> tlmgrSelfUpdatePending(const std::stop_token& stop)
{
    auto args = repositoryArguments(/*forUserTree=*/false, stop);
    args.insert(args.end(), { "--machine-readable", "update", "--list", "--self" });
    auto listing = runTlmgr(std::move(args), { .timeout = std::chrono::minutes(1), .stop = stop });
    if (!listing)
        return std::unexpected(std::move(listing.error()));
    if (auto pending = parseSelfUpdateListing(*listing))
        return *pending;
    return std::unexpected(tlmgrFailure(*listing));
}

namespace {

    std::optional<TlmgrFailure> updateTlmgr(bool sudo, std::ostream& log, const std::stop_token& stop)
    {
        auto args = repositoryArguments(/*forUserTree=*/false, stop);
        args.insert(args.end(), { "update", "--self" });
        log << "maketex: updating tlmgr (" << (sudo ? "sudo " : "") << "tlmgr " << joined(args) << ")\n";
        log.flush();
        return changeInstallation(std::move(args), sudo, log, stop);
    }

    Diagnostic installNote(std::string message)
    {
        return Diagnostic {
            .severity = Diagnostic::Severity::Info,
            .message = std::move(message),
            .category = "install",
        };
    }

    // The command that repairs packages whose install was cut short: tlmgr
    // may have recorded them as installed before it finished.
    std::string reinstallCommand(const std::vector<std::string>& packages, const InstallCapability& capability)
    {
        if (capability.access == InstallCapability::Access::Tree)
            return std::format("tlmgr --usermode --usertree \"{}\" install --reinstall {}",
                terminalSafe(capability.tree.generic_string()), joined(packages));
        return installationCommand("tlmgr install --reinstall " + joined(packages));
    }

    // What to do after an install failed. Never the same command again.
    std::string afterFailure(const TlmgrFailure& failure, const std::vector<std::string>& packages,
        const InstallCapability& capability)
    {
        if (failure.interrupted) {
            auto repair = "to finish or repair it: " + reinstallCommand(packages, capability);
            if (failure.kind == TlmgrFailure::Kind::TimedOut)
                repair += std::format("; if the download is slow, first choose another mirror: {}",
                    installationCommand("tlmgr option repository <url>"));
            return repair;
        }
        if (failure.kind == TlmgrFailure::Kind::Stopped)
            return { };
        if (auto hint = repositoryHint(failure); !hint.empty())
            return hint;
        std::string hint = "fix the problem tlmgr reported, then build again";
        if (capability.access == InstallCapability::Access::Tree)
            hint += "; or install into the TeX installation: " + systemInstallCommand(packages);
        return hint;
    }

    Diagnostic failureNote(const TlmgrFailure& failure, const std::vector<std::string>& packages,
        const InstallCapability& capability)
    {
        auto note = installNote(std::format("could not install {}: {}", joined(packages),
            failure.detail.empty() ? "tlmgr failed (see its output above)" : failure.detail));
        if (failure.interrupted) {
            note.severity = Diagnostic::Severity::Warning;
            note.message += std::format("; {} may be incomplete", joined(packages));
        }
        note.rawContext = lastLines(failure.output);
        note.hint = afterFailure(failure, packages, capability);
        return note;
    }

} // namespace

void InstallHistory::add(const std::string& package, Entry entry, Clock::time_point now)
{
    m_entries.insert_or_assign(package, std::pair { std::move(entry), now });
}

const InstallHistory::Entry* InstallHistory::recent(const std::string& package, Clock::time_point now) const
{
    auto it = m_entries.find(package);
    return it != m_entries.end() && now - it->second.second < kTlmgrRetryAfter ? &it->second.first : nullptr;
}

InstallRecovery recoverFailedInstall(const std::vector<std::string>& packages,
    const InstallCapability& capability, const InstallPolicy& policy, TlmgrFailure failure,
    std::ostream& log)
{
    using Access = InstallCapability::Access;
    // In user mode tlmgr does not insist on updating itself first, and a
    // reason already known needs no second question to the repository.
    bool mustUpdate = false;
    if (capability.access != Access::Tree && failure.kind == TlmgrFailure::Kind::Failed) {
        auto pending = tlmgrSelfUpdatePending(policy.stop);
        mustUpdate = pending == true;
        // Under sudo tlmgr's output went to the terminal: this is where a
        // repository for another year shows.
        if (!pending && failure.detail.empty() && pending.error().kind != TlmgrFailure::Kind::Stopped)
            failure = std::move(pending.error());
    }
    if (!mustUpdate)
        return { .note = failureNote(failure, packages, capability) };

    const bool sudo = capability.access == Access::Sudo;
    const std::string update = sudo ? "sudo tlmgr update --self" : "tlmgr update --self";
    if (policy.interactive && policy.confirm
        && policy.confirm(std::format("maketex: tlmgr must update itself before it can install "
                                      "packages. Run `{}` now?",
            update))) {
        if (auto failed = updateTlmgr(sudo, log, policy.stop)) {
            auto note = installNote(std::format("could not install {}: `{}` failed{}", joined(packages), update,
                failed->detail.empty() ? " (see its output above)" : ": " + failed->detail));
            if (failed->interrupted) {
                note.severity = Diagnostic::Severity::Warning;
                note.message += "; tlmgr itself may be incomplete";
            }
            note.rawContext = lastLines(failed->output);
            note.hint = repositoryHint(*failed);
            if (note.hint.empty())
                note.hint = "update tlmgr by hand: https://tug.org/texlive/tlmgr.html";
            return { .note = std::move(note) };
        }
        auto again = installPackages(packages, capability, log, policy.stop);
        if (again.failure)
            return { .note = failureNote(*again.failure, packages, capability) };
        return { .installed = true,
            .note = installNote(std::format("updated tlmgr ({}), then installed {}", update, joined(packages))) };
    }
    auto note = installNote(std::format("tlmgr must update itself before it can install {}", joined(packages)));
    note.hint = std::format("run `{}`, then build again", update);
    return { .note = std::move(note) };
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
            , m_history(policy.history ? policy.history : &m_ownHistory)
        {
        }
        InstallSession(const InstallSession&) = delete;
        InstallSession& operator=(const InstallSession&) = delete;

        // Installs what it can of packages. False when nothing was
        // installed, so building again cannot help.
        bool install(const std::vector<std::string>& packages)
        {
            using Access = InstallCapability::Access;
            if (m_capability.access == Access::Unavailable) {
                if (m_policy.requested || m_policy.destination.target)
                    note(std::format("could not install {}: {}", joined(packages), m_capability.reason));
                if (m_distro == TexDistribution::TexLive)
                    m_unavailable.insert(packages.begin(), packages.end());
                return false;
            }
            if (!mayInstall(packages))
                return false;

            auto outcome = installPackages(packages, m_capability, m_log, m_policy.stop);
            if (outcome.failure)
                return recover(packages, m_capability, std::move(*outcome.failure));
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

        // Takes out the packages that failed a moment ago in this watch
        // session, noting that once more.
        void dropRecentFailures(std::vector<std::string>& packages)
        {
            std::erase_if(packages, [this](const std::string& package) {
                const auto* failed = m_history->recent(package);
                if (!failed)
                    return false;
                auto repeated = failed->note;
                repeated.message += std::format("; not tried again yet (maketex waits {} minutes)", kTlmgrRetryAfter.count());
                if (!failed->note.message.empty()
                    && !std::ranges::contains(m_notes, repeated.message, &Diagnostic::message))
                    m_notes.push_back(std::move(repeated));
                return true;
            });
        }

        // package was installed, yet TeX still misses a file it provides.
        void installedInVain(const std::string& package, const std::string& file)
        {
            m_history->add(package,
                { .note = installNote(std::format("{} is installed, but TeX still does not find {}", package, file)),
                    .hint = std::format("{} is installed, but TeX does not find this file; to repair it: {}", package,
                        reinstallCommand({ package }, m_capability)) });
        }

        const std::vector<Diagnostic>& notes() const { return m_notes; }

        // What to do about a package this session could not install; empty
        // when it was installed, or never tried.
        std::string hintFor(const std::string& package) const
        {
            if (m_unavailable.contains(package))
                return "install it: " + systemInstallCommand({ package });
            const auto* failed = m_history->recent(package);
            return failed ? failed->hint : std::string { };
        }

    private:
        void note(std::string message) { m_notes.push_back(installNote(std::move(message))); }

        // A failed install of packages; true when it worked in the end.
        bool recover(const std::vector<std::string>& packages, const InstallCapability& capability,
            TlmgrFailure failure)
        {
            auto recovery = recoverFailedInstall(packages, capability, m_policy, std::move(failure), m_log);
            m_notes.push_back(recovery.note);
            if (recovery.installed)
                return true;
            for (const auto& package : packages)
                m_history->add(package, { .note = recovery.note, .hint = recovery.note.hint });
            return false;
        }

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
            if (may) {
                auto outcome = installPackages(packages, system, m_log, m_policy.stop);
                if (outcome.failure)
                    return recover(packages, system, std::move(*outcome.failure));
                note(std::format("installed {} with tlmgr into the TeX installation", joined(packages)));
                return true;
            }
            note(std::format("tlmgr can install {} only into the TeX installation: run `{}`",
                joined(packages), command));
            for (const auto& package : packages)
                m_history->add(package,
                    { .note = m_notes.back(), .hint = "install it: " + systemInstallCommand({ package }) });
            return false;
        }

        const InstallPolicy& m_policy;
        TexDistribution m_distro;
        std::ostream& m_log;
        InstallCapability m_capability;
        bool m_confirmed = false;
        std::vector<Diagnostic> m_notes;
        InstallHistory m_ownHistory;
        InstallHistory* m_history;
        std::set<std::string> m_unavailable;
    };

} // namespace

InstallReport installMissingPackages(const std::vector<std::string>& packages,
    TexDistribution distro, const InstallPolicy& policy, std::ostream& log)
{
    InstallSession session(policy, distro, log);
    session.install(packages);
    InstallReport report { .notes = session.notes() };
    for (const auto& package : packages)
        if (auto hint = session.hintFor(package); !hint.empty())
            report.hints.emplace(package, std::move(hint));
    return report;
}

BuildResult buildInstallingMissing(const BuildOptions& options, const InstallPolicy& requestedPolicy,
    std::ostream& log)
{
    auto policy = requestedPolicy;
    policy.stop = options.stopToken;
    std::set<std::string> attempted;
    std::set<std::string> installed;
    std::optional<TexDistribution> distro;
    std::optional<InstallSession> session;
    PackageLookup lookup;

    BuildResult result;
    bool checkedPreamble = false;
    for (int round = 0; round <= kMaxInstallRounds; ++round) {
        result = runBuild(options);
        if (result.success || round == kMaxInstallRounds || policy.stop.stop_requested())
            break;

        // Only pay for kpsewhich / tlmgr when the build actually failed for
        // something installable.
        bool hasInstallable = std::ranges::any_of(result.diagnostics, isInstallable);
        if (!hasInstallable)
            break;

        if (!distro) {
            distro = detectDistribution();
            if (*distro == TexDistribution::TexLive)
                lookup = tlmgrLookup(build::defaultCacheDir(), { .stop = policy.stop });
        }

        // On the first missing-package failure, also scan the preamble so all
        // missing declared packages/tools install in a single tlmgr invocation.
        std::vector<Diagnostic> toPlan = result.diagnostics;
        if (!checkedPreamble && *distro == TexDistribution::TexLive) {
            checkedPreamble = true;
            auto extra = preambleMissingDiagnostics(options.texFile, policy.destination.env, policy.stop);
            toPlan.insert(toPlan.end(), extra.begin(), extra.end());
        }

        auto plan = planInstall(toPlan, lookup);
        std::erase_if(plan.packages, [&](const std::string& p) { return attempted.contains(p); });
        if (plan.packages.empty())
            break;
        if (!session)
            session.emplace(policy, *distro, log);
        session->dropRecentFailures(plan.packages);
        if (plan.packages.empty() || policy.stop.stop_requested())
            break;
        attempted.insert(plan.packages.begin(), plan.packages.end());
        if (!session->install(plan.packages))
            break;
        std::ranges::copy_if(plan.packages, std::inserter(installed, installed.end()),
            [&](const std::string& p) { return session->hintFor(p).empty(); });
    }
    if (!session)
        return result;

    // The usual hint would suggest the install that was just tried.
    std::set<std::string> hinted;
    for (auto& d : result.diagnostics) {
        if (!d.hint.empty() || !isInstallable(d))
            continue;
        auto package = packageProviding(d.missingFile, lookup);
        if (!package)
            continue;
        d.hint = session->hintFor(*package);
        if (d.hint.empty() && installed.contains(*package) && !policy.stop.stop_requested()) {
            session->installedInVain(*package, d.missingFile);
            d.hint = session->hintFor(*package);
        }
        hinted.insert(d.hint);
    }
    auto notes = session->notes();
    for (auto& note : notes)
        // Said once, on the error itself; an interrupted install keeps its
        // own, as watch repeats that note alone when it quits.
        if (hinted.contains(note.hint) && note.severity != Diagnostic::Severity::Warning)
            note.hint.clear();
    result.diagnostics.insert(result.diagnostics.begin(), notes.begin(), notes.end());
    return result;
}

} // namespace maketex::cli

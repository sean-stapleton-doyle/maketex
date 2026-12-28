#pragma once

#include "PackageHints.h"
#include "PackageTree.h"

#include "maketex/Build.h"

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace maketex::cli {

// Whether maketex can run `tlmgr install`, and how.
struct InstallCapability {
    enum class Access {
        Direct, // the TeX tree is writable by this user
        Tree, // into `tree` with tlmgr's user mode, which needs no root
        Sudo, // root-owned tree, but a terminal is attached to ask for a password
        Unavailable,
    };
    Access access = Access::Unavailable;
    // Why Unavailable, or a note for Sudo and Tree; empty for Direct.
    std::string reason;
    // For Tree: the user's or the project's package tree, what to call it in
    // messages, and the environment tlmgr needs to work on it.
    std::filesystem::path tree = { };
    std::string place = { };
    Environment env = { };
};

// interactive: maketex may prompt on this terminal (a plain `maketex build`
// on a tty — never watch, CI, or machine-readable output).
InstallCapability installCapability(TexDistribution distro, bool interactive,
    const InstallDestination& destination = { });

// The TeX Live packages that would fix diagnostics' missing packages and
// tools; files no package provides (pygmentize, the user's own \input
// files) go to `unresolved`.
struct InstallPlan {
    std::vector<std::string> packages;
    std::vector<std::string> unresolved;
};
InstallPlan planInstall(const std::vector<Diagnostic>& diagnostics, const PackageLookup& lookup);

// Runs `tlmgr install <packages>` as capability allows (under sudo for
// Access::Sudo, on the terminal so it can prompt). Progress and failures go
// to `log`. Only Access::Tree leaves packages out (see TreeInstall).
TreeInstall installPackages(const std::vector<std::string>& packages,
    const InstallCapability& capability, std::ostream& log, const std::stop_token& stop = { });

// "a b c", for messages.
std::string joined(const std::vector<std::string>& items);

// What to run by hand for packages that only the TeX installation can hold.
std::string systemInstallCommand(const std::vector<std::string>& packages);

// Installs that did not work, kept by a session that builds repeatedly
// (watch) so that it does not run tlmgr again on every save.
class InstallHistory {
public:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        Diagnostic note; // what happened
        std::string hint; // what to do about it
    };

    void add(const std::string& package, Entry entry, Clock::time_point now = Clock::now());
    // The entry for package, unless it is old enough to try again.
    const Entry* recent(const std::string& package, Clock::time_point now = Clock::now()) const;
    // Lets every package be tried again at once.
    void clear() { m_entries.clear(); }

private:
    std::map<std::string, std::pair<Entry, Clock::time_point>> m_entries;
};

// When and how buildInstallingMissing may install.
struct InstallPolicy {
    // maketex may prompt on this terminal (a sudo password, a question).
    bool interactive = false;
    // The user asked for installs (--install-missing or the config key)
    // rather than getting the default. Default installs ask before using
    // sudo, and stay silent when they can't run — the install hint on the
    // error already says what to do.
    bool requested = false;
    // Asks a yes/no question; called only on an interactive terminal, for
    // an install outside a writable TeX tree that nobody asked for. Unset
    // answers no.
    std::function<bool(const std::string& question)> confirm;
    InstallDestination destination = { };
    // Stops a running tlmgr. buildInstallingMissing uses its build's token.
    std::stop_token stop = { };
    // Unset: failures are remembered for one call only.
    InstallHistory* history = nullptr;
};

// Whether tlmgr must update itself before it will install anything (its
// TeX Live is older than the package repository). Asks the repository
// without changing anything and without root; an error when tlmgr could not
// answer (not installed, offline, a repository for another year).
std::expected<bool, TlmgrFailure> tlmgrSelfUpdatePending(const std::stop_token& stop = { });
// Reads the output of `tlmgr --machine-readable update --list --self`.
std::optional<bool> parseSelfUpdateListing(std::string_view listing);

// After `tlmgr install packages` failed with failure: when tlmgr refused
// because it must update itself first, offer `tlmgr update --self` on an
// interactive terminal and retry the install. `note` says what happened, for
// the build's diagnostics; its hint, what to do next.
struct InstallRecovery {
    bool installed = false;
    Diagnostic note;
};
InstallRecovery recoverFailedInstall(const std::vector<std::string>& packages,
    const InstallCapability& capability, const InstallPolicy& policy, TlmgrFailure failure,
    std::ostream& log);

// Installs packages as policy allows, asking and recovering as it says.
struct InstallReport {
    std::vector<Diagnostic> notes; // what happened
    // By package, for those not installed: what to do instead.
    std::map<std::string, std::string> hints;
};
InstallReport installMissingPackages(const std::vector<std::string>& packages,
    TexDistribution distro, const InstallPolicy& policy, std::ostream& log);

// Asks `question [Y/n]` on stderr and reads the answer from stdin; an
// empty answer is yes.
bool askOnTerminal(const std::string& question);

// runBuild, and while it fails for want of packages tlmgr can install:
// install them and build again. TeX stops at the first missing package, so
// this can take several rounds; a package is never tried twice. The result
// carries an Info diagnostic per installation (and, when requested, why
// none was possible).
BuildResult buildInstallingMissing(const BuildOptions& options, const InstallPolicy& policy,
    std::ostream& log);

} // namespace maketex::cli

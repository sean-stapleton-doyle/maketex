#pragma once

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace maketex::cli {

inline constexpr std::string_view kReleaseRepo = "sean-stapleton-doyle/maketex";

struct UpdateOptions {
    bool checkOnly = false; // report whether an update exists, change nothing
    bool force = false; // reinstall even when already on the latest release
    std::stop_token stop; // Ctrl-C: abandon a download in progress
};

// A release version, compared numerically (0.10.0 > 0.9.9).
struct ReleaseVersion {
    int major = 0;
    int minor = 0;
    int patch = 0;
    auto operator<=>(const ReleaseVersion&) const = default;
};

// "v1.2.3" or "1.2.3"; nullopt for anything else (pre-release suffixes too).
std::optional<ReleaseVersion> parseReleaseVersion(std::string_view text);

// The OS and architecture this binary was built for ("macos-arm64",
// "windows-x86_64", ...); nullopt for one maketex has no name for.
std::optional<std::string> platformName();

// platformName() where a release archive is built for it (macOS and
// Linux); nullopt elsewhere, Windows included for now.
std::optional<std::string> releaseTarget();

// "maketex-0.2.3-macos-arm64.tar.gz" for version "0.2.3".
std::string releaseArchiveName(std::string_view version, std::string_view target);

// The hex digest SHA256SUMS.txt lists for `file`, or nullopt.
std::optional<std::string> checksumFor(std::string_view sums, std::string_view file);

// Whether `exe` was installed by a package manager that should update it
// instead; the message names the command to use. nullopt for a binary
// maketex may replace itself (install.sh, a manual copy).
std::optional<std::string> packageManagerHint(const std::filesystem::path& exe);

// External seams so the command is unit-testable without the network.
class IUpdateEnv {
public:
    virtual ~IUpdateEnv() = default;

    // The running binary, symlinks resolved.
    virtual std::optional<std::filesystem::path> currentExecutable() = 0;
    // The tag GitHub's /releases/latest points to, e.g. "v0.2.3".
    virtual std::expected<std::string, std::string> latestReleaseTag() = 0;
    virtual std::expected<void, std::string> download(
        const std::string& url, const std::filesystem::path& dest) = 0;
    virtual std::expected<std::string, std::string> sha256(const std::filesystem::path& file) = 0;
    virtual std::expected<void, std::string> extract(
        const std::filesystem::path& archive, const std::filesystem::path& intoDir) = 0;
    // `binary --version` output, to check the download runs here.
    virtual std::expected<std::string, std::string> runVersion(
        const std::filesystem::path& binary) = 0;
    virtual std::ostream& out() = 0;
    virtual std::ostream& err() = 0;
};

// The real environment: curl, tar, and sha256sum/shasum on PATH. `stop`
// interrupts whichever of them is running.
std::unique_ptr<IUpdateEnv> makeSystemUpdateEnv(std::stop_token stop);

// Replaces the running maketex with the latest GitHub release: downloads
// the archive for this platform, verifies it against SHA256SUMS.txt, checks
// the new binary runs, and renames it over the old one. Refuses for
// package-manager installs. Returns kExitSuccess, or kExitEnvironment when
// the update could not be done.
int runUpdateCommand(const UpdateOptions& options, IUpdateEnv& env);
int runUpdateCommand(const UpdateOptions& options);

} // namespace maketex::cli

#include "CtanMirror.h"

#include "PackageTree.h"

#include "maketex/Process.h"

#include <chrono>
#include <fstream>
#include <optional>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    constexpr std::string_view kRepository = "https://mirror.ctan.org/systems/texlive/tlnet";
    // A checksum of about 160 bytes that every mirror of tlnet holds.
    constexpr std::string_view kProbe = "/tlpkg/texlive.tlpdb.sha512";

    // Follows the redirector until it leads to a mirror that answers. Each
    // request can be sent to a different one.
    std::optional<std::string> findMirror()
    {
        constexpr int kAttempts = 5;
#ifdef _WIN32
        const std::string sink = "NUL";
#else
        const std::string sink = "/dev/null";
#endif
        const std::vector<std::string> args { "curl", "--silent", "--fail", "--location",
            "--connect-timeout", "2", "--max-time", "5", "--output", sink,
            "--write-out", "%{url_effective}", std::string(kRepository) + std::string(kProbe) };
        try {
            for (int attempt = 0; attempt < kAttempts; ++attempt) {
                auto r = Process(args).wait({ .timeout = std::chrono::seconds(10) });
                std::string_view url = r.stdoutOutput;
                if (r.exitCode == 0 && url.starts_with("http") && url.ends_with(kProbe))
                    return std::string(url.substr(0, url.size() - kProbe.size()));
            }
        } catch (const std::system_error&) { // NOLINT(bugprone-empty-catch)
            // curl is not installed
        }
        return std::nullopt;
    }

} // namespace

std::string configuredRepository(const fs::path& tree)
{
    constexpr std::string_view kKey = "depend opt_location:";
    std::ifstream in(tree / "tlpkg" / "texlive.tlpdb");
    // The settings belong to the first package, 00texlive.installation.
    int packages = 0;
    for (std::string line; std::getline(in, line) && packages < 3;) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.starts_with(kKey))
            return line.substr(kKey.size());
        if (line.starts_with("name "))
            ++packages;
    }
    return { };
}

bool isCtanRedirector(std::string_view repository)
{
    return repository.contains("//mirror.ctan.org/") || repository.contains("//mirrors.ctan.org/");
}

std::vector<std::string> repositoryArguments(bool forUserTree)
{
    const auto repository = configuredRepository(kpseValue("TEXMFROOT", { }));
    if (repository.empty())
        return { };
    if (!isCtanRedirector(repository)) {
        // Several repositories ("url#main url#tag") cannot be named this way.
        if (forUserTree && repository.find_first_of(" #") == std::string::npos)
            return { "--repository", repository };
        return { };
    }
    static const auto mirror = findMirror(); // once per run of maketex
    if (!mirror)
        return { };
    return { "--repository", *mirror };
}

} // namespace maketex::cli

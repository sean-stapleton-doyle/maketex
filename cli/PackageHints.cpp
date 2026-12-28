#include "PackageHints.h"

#include "CtanMirror.h"

#include "maketex/Process.h"
#include "maketex/build/TexSystemRoots.h"
#include "maketex/diagnostics/LogLines.h"
#include "maketex/engines/EngineFactory.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    std::optional<std::string> run(std::vector<std::string> args,
        std::chrono::milliseconds timeout)
    {
        try {
            auto result = Process(args).wait({ .timeout = timeout });
            if (result.exitCode != 0)
                return std::nullopt;
            return std::move(result.stdoutOutput);
        } catch (const std::system_error&) {
            return std::nullopt; // not installed
        }
    }

    std::string trimmed(std::string s)
    {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
            s.pop_back();
        return s;
    }

    // Named anew when what is looked up for a file changes, so that answers
    // from before (packages.json: the first match, right or wrong) are not
    // used again.
    constexpr std::string_view kLookupCacheName = "packages-2.json";

    // Files and programs common enough to answer without a lookup — also
    // the offline fallback. Programs map to the package that ships them.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 40> kKnown { {
        { "biblatex.sty", "biblatex" },
        { "biber", "biber" },
        { "glossaries.sty", "glossaries" },
        { "makeglossaries", "glossaries" },
        { "makeglossaries-lite", "glossaries" },
        { "glossaries-extra.sty", "glossaries-extra" },
        { "bib2gls", "bib2gls" },
        { "xindy", "xindy" },
        { "minted.sty", "minted" },
        { "pythontex.sty", "pythontex" },
        { "pythontex", "pythontex" },
        { "pgfplots.sty", "pgfplots" },
        { "tikz.sty", "pgf" },
        { "pgf.sty", "pgf" },
        { "luacode.sty", "luacode" },
        { "fontspec.sty", "fontspec" },
        { "unicode-math.sty", "unicode-math" },
        { "polyglossia.sty", "polyglossia" },
        { "siunitx.sty", "siunitx" },
        { "booktabs.sty", "booktabs" },
        { "enumitem.sty", "enumitem" },
        { "cleveref.sty", "cleveref" },
        { "csquotes.sty", "csquotes" },
        { "microtype.sty", "microtype" },
        { "mathtools.sty", "mathtools" },
        { "subcaption.sty", "caption" },
        { "caption.sty", "caption" },
        { "tcolorbox.sty", "tcolorbox" },
        { "todonotes.sty", "todonotes" },
        { "algorithm2e.sty", "algorithm2e" },
        { "imakeidx.sty", "imakeidx" },
        { "nomencl.sty", "nomencl" },
        { "svg.sty", "svg" },
        { "epstopdf.sty", "epstopdf-pkg" },
        { "xcolor.sty", "xcolor" },
        { "geometry.sty", "geometry" },
        { "subfiles.sty", "subfiles" },
        { "makeindex", "makeindex" },
        { "bibtex", "bibtex" },
        { "latexmk", "latexmk" },
    } };

    // Not TeX packages at all.
    std::optional<std::string> nonTexHint(std::string_view missing)
    {
        if (missing == "pygmentize")
            return "minted needs Pygments: pip install pygments (or your system's "
                   "python3-pygments package)";
        if (missing == "inkscape")
            return "the svg package needs Inkscape: install it from https://inkscape.org "
                   "(or brew install --cask inkscape / apt install inkscape)";
        return std::nullopt;
    }

} // namespace

TexDistribution detectDistribution()
{
    using namespace std::chrono_literals;
    if (auto version = run({ "kpsewhich", "--version" }, 5s);
        version && version->contains("MiKTeX"))
        return TexDistribution::MiKTeX;
    auto root = run({ "kpsewhich", "-var-value=TEXMFROOT" }, 5s);
    if (!root)
        return TexDistribution::Unknown;
    // Distribution packages install under /usr/share; upstream TeX Live
    // (and MacTeX/BasicTeX) under /usr/local/texlive or a user prefix.
    if (trimmed(*root).starts_with("/usr/share")) {
        std::error_code ec;
        if (fs::exists("/etc/debian_version", ec))
            return TexDistribution::Debian;
        if (fs::exists("/etc/fedora-release", ec) || fs::exists("/etc/redhat-release", ec))
            return TexDistribution::Fedora;
        return TexDistribution::Unknown;
    }
    return TexDistribution::TexLive;
}

std::optional<std::string> packageProviding(const std::string& file,
    const PackageLookup& lookup)
{
    for (const auto& [name, package] : kKnown)
        if (name == file)
            return std::string(package);
    if (lookup)
        return lookup(file);
    return std::nullopt;
}

std::string asAdministrator(std::string_view command)
{
#ifdef _WIN32
    return std::string(command);
#else
    return std::format("sudo {}", command);
#endif
}

std::string installHint(const std::string& missing, TexDistribution distro,
    const PackageLookup& lookup)
{
    if (auto hint = nonTexHint(missing))
        return *hint;
    const bool isFile = fs::path(missing).has_extension();

    switch (distro) {
    case TexDistribution::TexLive: {
        // BasicTeX and MacTeX install under a root-owned prefix; a TeX Live
        // installed for all Windows users needs an administrator terminal.
        auto package = packageProviding(missing, lookup);
        if (package)
            return "install it: " + asAdministrator("tlmgr install " + *package);
        return std::format("find the package that provides it: "
                           "tlmgr search --global --file /{}",
            missing);
    }
    case TexDistribution::Debian:
        if (!isFile)
            return std::format("install it: sudo apt install {}", missing);
        return std::format("install it: sudo apt install texlive-latex-extra "
                           "(or find the exact package: apt-file search {})",
            missing);
    case TexDistribution::Fedora:
        return isFile ? std::format("install it: sudo dnf install 'tex({})'", missing)
                      : std::format("install it: sudo dnf install texlive-{}",
                            packageProviding(missing, { }).value_or(missing));
    case TexDistribution::MiKTeX:
        return std::format("install it: miktex packages install {}",
            packageProviding(missing, lookup).value_or(fs::path(missing).stem().string()));
    case TexDistribution::Unknown:
        break;
    }
    if (auto package = packageProviding(missing, { }))
        return std::format("install the TeX package `{}`", *package);
    // Usually no TeX at all. Saying again that it is missing helps nobody.
    if (parseEngineKind(missing))
        return "install TeX Live (MacTeX or BasicTeX on macOS), or add its bin directory to PATH; "
               "`maketex doctor` checks the installation";
    if (!isFile)
        return std::format("install {}, or add its folder to PATH", missing);
    return std::format("{} is not installed", missing);
}

std::string installHint(const std::string& missing, TexDistribution distro,
    const PackageLookup& lookup, const InstallDestination& destination)
{
    // A TeX file's package can go where an install would put it, without
    // root; programs (biber, the engines) only into the TeX installation.
    if (destination.target != InstallTarget::System && distro == TexDistribution::TexLive
        && fs::path(missing).has_extension() && packageProviding(missing, lookup))
        return destination.target == InstallTarget::Project
            ? "install it into this project: maketex --install-missing"
            : "install it: maketex --install-missing";
    return installHint(missing, distro, lookup);
}

std::optional<std::string> packageFromSearch(std::string_view output)
{
    // A "tlmgr: package repository …" line, then each package name on its
    // own line ending in ':' followed by the indented paths of its matches.
    std::string package;
    bool listsFiles = true;
    // splitLines drops the \r of tlmgr's CRLF output on Windows.
    for (const auto& line : diagnostics::splitLines(output)) {
        if (line.empty())
            continue;
        if (line.front() != ' ' && line.front() != '\t') {
            if (!listsFiles)
                return package;
            package = line.back() == ':' && !line.starts_with("tlmgr")
                ? line.substr(0, line.size() - 1)
                : std::string { };
            listsFiles = package.empty();
            continue;
        }
        listsFiles = true;
        const bool notInstalled = std::ranges::any_of(
            std::array { "texmf-dist/doc/", "texmf-dist/source/", "/latex-dev/" },
            [&](std::string_view part) { return line.contains(part); });
        if (!package.empty() && !notInstalled)
            return package;
    }
    return listsFiles ? std::nullopt : std::optional { package };
}

PackageLookup tlmgrLookup(fs::path cacheDir)
{
    return [cacheDir = std::move(cacheDir)](const std::string& file) -> std::optional<std::string> {
        using namespace std::chrono_literals;
        auto cacheFile = cacheDir.empty() ? fs::path { } : cacheDir / kLookupCacheName;
        nlohmann::json cache = nlohmann::json::object();
        if (!cacheFile.empty()) {
            std::ifstream in(cacheFile);
            cache = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
            if (!cache.is_object())
                cache = nlohmann::json::object();
            if (auto it = cache.find(file); it != cache.end()) {
                if (it->is_string())
                    return it->get<std::string>();
                if (it->is_null())
                    return std::nullopt; // looked up before: no package has it
            }
        }

        // Avoid repeating an unreachable/timed-out tlmgr search for the same
        // file within one process (e.g. buildInstallingMissing followed by
        // addInstallHints when offline), without poisoning the on-disk cache.
        static std::mutex failedMutex;
        static std::set<std::pair<fs::path, std::string>> failedThisProcess;
        {
            std::lock_guard lock(failedMutex);
            if (failedThisProcess.contains({ cacheFile, file }))
                return std::nullopt;
        }

        // Anchor with '$' because --file takes a Perl regex: without it,
        // `/foo.sty` would match `/foo.sty.bak` or doc files first.
        // tlmgr downloads the repository's package database on every search:
        // ~2s usually, but a slow mirror can take 15s+.
        // Answers are cached on disk, so the wait is paid once per file.
        std::vector<std::string> search { "tlmgr" };
        const auto repository = repositoryArguments();
        search.insert(search.end(), repository.begin(), repository.end());
        search.insert(search.end(), { "search", "--global", "--file", "/" + file + "$" });
        auto out = run(std::move(search), 30s);
        if (!out) {
            std::lock_guard lock(failedMutex);
            failedThisProcess.emplace(cacheFile, file);
            return std::nullopt;
        }
        auto package = packageFromSearch(*out);
        // tlmgr answered (it was reachable): remember the result either way,
        // so a program no package provides (pygmentize) costs one network
        // round trip, not one per build. An unreachable tlmgr caches nothing.
        if (!cacheFile.empty()) {
            cache[file] = package ? nlohmann::json(*package) : nlohmann::json(nullptr);
            std::error_code ec;
            fs::create_directories(cacheDir, ec);
            std::ofstream(cacheFile) << cache.dump(2);
        }
        return package;
    };
}

bool isInstallable(const Diagnostic& d)
{
    if (d.missingFile.empty())
        return false;
    if (d.category == "missing-tool")
        return true;
    if (d.category != "missing-file")
        return false;
    // TikZ/PGF libraries ship as *.code.tex; regular .tex files are the
    // user's own \input sources and must not be looked up in CTAN.
    if (d.missingFile.ends_with(".code.tex"))
        return true;
    static constexpr std::array<std::string_view, 16> kInstallableExts = {
        ".sty", ".cls", ".ldf", ".bbx", ".cbx", ".lbx", ".dbx", ".bst",
        ".def", ".clo", ".cfg", ".fd", ".enc", ".map", ".tfm", ".otf"
    };
    auto ext = fs::path(d.missingFile).extension().string();
    return std::ranges::find(kInstallableExts, ext) != kInstallableExts.end();
}

void addInstallHints(std::vector<Diagnostic>& diagnostics, const InstallDestination& destination)
{
    // Detected on the first diagnostic that needs it: both cost a subprocess.
    std::optional<std::pair<TexDistribution, PackageLookup>> tex;
    for (auto& d : diagnostics) {
        // A missing \input'd .tex file is the user's, not a package.
        if (!d.hint.empty() || !isInstallable(d))
            continue;
        if (!tex) {
            auto distro = detectDistribution();
            tex.emplace(distro,
                distro == TexDistribution::TexLive ? tlmgrLookup(build::defaultCacheDir()) : PackageLookup { });
        }
        d.hint = installHint(d.missingFile, tex->first, tex->second, destination);
    }
}

} // namespace maketex::cli

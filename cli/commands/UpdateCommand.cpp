#include "commands/UpdateCommand.h"

#include "CliArgs.h"
#include "PathUtil.h"
#include "Platform.h"
#include "TerminalText.h"

#include "maketex/Build.h"
#include "maketex/Process.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <random>
#include <system_error>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// windows.h first: bcrypt.h needs its types.
#include <bcrypt.h>
#else
#include <unistd.h> // mkdtemp
#endif

namespace fs = std::filesystem;

namespace maketex::cli {

std::optional<ReleaseVersion> parseReleaseVersion(std::string_view text)
{
    if (text.starts_with('v'))
        text.remove_prefix(1);
    ReleaseVersion v;
    int* parts[] = { &v.major, &v.minor, &v.patch };
    const char* p = text.data();
    const char* end = text.data() + text.size();
    for (std::size_t i = 0; i < std::size(parts); ++i) {
        if (i > 0) {
            if (p == end || *p != '.')
                return std::nullopt;
            ++p;
        }
        auto [next, ec] = std::from_chars(p, end, *parts[i]);
        if (ec != std::errc { } || *parts[i] < 0)
            return std::nullopt;
        p = next;
    }
    if (p != end)
        return std::nullopt;
    return v;
}

std::optional<std::string> platformName()
{
#if defined(__APPLE__)
    constexpr std::string_view os = "macos";
#elif defined(__linux__)
    constexpr std::string_view os = "linux";
#elif defined(_WIN32)
    constexpr std::string_view os = "windows";
#else
    constexpr std::string_view os;
#endif
#if defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
    constexpr std::string_view arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    constexpr std::string_view arch = "x86_64";
#else
    constexpr std::string_view arch;
#endif
    if (os.empty() || arch.empty())
        return std::nullopt;
    return std::format("{}-{}", os, arch);
}

std::optional<std::string> releaseTarget()
{
    // The release workflow builds every platform platformName() names.
    return platformName();
}

namespace {
    bool isWindowsTarget(std::string_view target) { return target.starts_with("windows-"); }
}

std::string releaseArchiveName(std::string_view version, std::string_view target)
{
    return std::format("maketex-{}-{}.{}", version, target, isWindowsTarget(target) ? "zip" : "tar.gz");
}

std::string_view releaseBinaryName(std::string_view target)
{
    return isWindowsTarget(target) ? "maketex.exe" : "maketex";
}

fs::path previousExecutablePath(const fs::path& exe)
{
    auto old = exe;
    old += ".old";
    return old;
}

std::expected<void, std::string> replaceExecutable(const fs::path& newBinary, const fs::path& exe)
{
    std::error_code ec;
#ifdef _WIN32
    // Replaces exe outright when nothing is running it.
    fs::rename(newBinary, exe, ec);
    if (ec && fs::is_regular_file(exe)) {
        // A running .exe refuses to be replaced or deleted, but may be
        // renamed. A previous update's leftover goes first: its process has
        // long exited.
        auto old = previousExecutablePath(exe);
        std::error_code ignored;
        fs::remove(old, ignored);
        std::error_code aside;
        fs::rename(exe, old, aside);
        if (!aside) {
            fs::rename(newBinary, exe, ec);
            if (ec)
                fs::rename(old, exe, ignored); // put the old binary back
        }
    }
#else
    fs::permissions(newBinary,
        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec
            | fs::perms::others_read | fs::perms::others_exec,
        ec);
    if (!ec)
        fs::rename(newBinary, exe, ec);
#endif
    if (ec)
        return std::unexpected(std::format("cannot replace {}: {}", exe.string(), ec.message()));
    return { };
}

std::optional<std::string> checksumFor(std::string_view sums, std::string_view file)
{
    // sha256sum format: "<hex>  <name>", or "<hex> *<name>" in binary mode.
    while (!sums.empty()) {
        auto nl = sums.find('\n');
        auto line = sums.substr(0, nl);
        sums = nl == std::string_view::npos ? std::string_view { } : sums.substr(nl + 1);
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        auto space = line.find(' ');
        if (space == std::string_view::npos)
            continue;
        auto hash = line.substr(0, space);
        auto name = line.substr(line.find_first_not_of(' ', space));
        if (name.starts_with('*'))
            name.remove_prefix(1);
        if (name == file && !hash.empty())
            return std::string(hash);
    }
    return std::nullopt;
}

std::optional<std::string> packageManagerHint(const fs::path& exe)
{
    const std::string s = exe.generic_string();
    if (s.find("/Cellar/") != std::string::npos || s.starts_with("/home/linuxbrew/"))
        return "maketex was installed with Homebrew; update it with `brew upgrade maketex`";
    if (s.starts_with("/nix/store/"))
        return "maketex was installed with Nix; update it through Nix";
    // Windows package managers, matched case-insensitively and with either
    // separator, as Windows paths are. Scoop's shim and WinGet's link both
    // start the real exe, so this is the path inside the package.
    std::string folded = s;
    std::ranges::replace(folded, '\\', '/');
    std::ranges::transform(folded, folded.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (folded.find("/scoop/apps/") != std::string::npos)
        return "maketex was installed with Scoop; update it with `scoop update maketex`";
    if (folded.find("/winget/packages/") != std::string::npos)
        return "maketex was installed with WinGet; update it with `winget upgrade maketex`";
    // The .deb, .rpm, and AUR maketex-bin packages all install here; install.sh never does.
    if (exe.parent_path() == "/usr/bin" || exe.parent_path() == "/bin")
        return "maketex in /usr/bin belongs to your system package manager (.deb, .rpm, or "
               "AUR maketex-bin); update it there";
    return std::nullopt;
}

namespace {

    // A fresh private (0700) directory inside `parent`, removed on scope exit.
    class TempDir {
    public:
        explicit TempDir(const fs::path& parent)
        {
#ifdef _WIN32
            // No mkdtemp: a random name, created exclusively (create_directory
            // is false when it already exists).
            std::random_device random;
            for (int attempt = 0; attempt < 100; ++attempt) {
                auto candidate = parent / std::format(".maketex-update-{:08x}", random());
                std::error_code ec;
                if (fs::create_directory(candidate, ec)) {
                    m_path = candidate;
                    return;
                }
                if (ec)
                    throw std::system_error(ec, "creating " + candidate.string());
            }
            throw std::system_error(std::make_error_code(std::errc::file_exists),
                "no free update directory name in " + parent.string());
#else
            auto tmpl = (parent / ".maketex-update-XXXXXX").string();
            if (::mkdtemp(tmpl.data()) == nullptr)
                throw std::system_error(errno, std::generic_category(), "mkdtemp");
            m_path = tmpl;
#endif
        }
        TempDir(const TempDir&) = delete;
        TempDir& operator=(const TempDir&) = delete;
        ~TempDir()
        {
            std::error_code ec;
            fs::remove_all(m_path, ec);
        }
        const fs::path& path() const { return m_path; }

    private:
        fs::path m_path;
    };

    std::string trimmed(std::string s)
    {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
            s.pop_back();
        return s;
    }

    std::expected<std::string, std::string> readFile(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return std::unexpected(std::format("cannot read {}", path.string()));
        return std::string(std::istreambuf_iterator<char>(in), { });
    }

    // curl.exe and tar.exe from System32 on Windows, so a GNU tar from Git
    // or MSYS earlier on PATH (which reads C:\ as a remote host) is never
    // the one used. Plain names elsewhere.
    std::string systemTool(std::string_view name)
    {
#ifdef _WIN32
        if (const char* root = std::getenv("SystemRoot"); root && *root) {
            auto tool = fs::path(root) / "System32" / (std::string(name) + ".exe");
            std::error_code ec;
            if (fs::is_regular_file(tool, ec))
                return tool.string();
        }
#endif
        return std::string(name);
    }

#ifdef _WIN32
    // SHA-256 with Windows' own CNG: no sha256sum there, and certutil's
    // output is localised.
    std::expected<std::string, std::string> windowsSha256(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            return std::unexpected(std::format("cannot read {}", file.string()));
        BCRYPT_ALG_HANDLE alg = nullptr;
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
            return std::unexpected("Windows offers no SHA-256 to verify the download");
        std::unique_ptr<void, decltype([](void* a) { BCryptCloseAlgorithmProvider(a, 0); })> algGuard(alg);
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (!BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0)))
            return std::unexpected("cannot start a SHA-256 hash");
        std::unique_ptr<void, decltype([](void* h) { BCryptDestroyHash(h); })> hashGuard(hash);

        std::vector<char> buffer(1 << 16);
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            auto got = static_cast<ULONG>(in.gcount());
            if (got > 0
                && !BCRYPT_SUCCESS(BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), got, 0)))
                return std::unexpected(std::format("cannot hash {}", file.string()));
        }
        if (in.bad())
            return std::unexpected(std::format("cannot read {}", file.string()));
        std::array<UCHAR, 32> digest { };
        if (!BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0)))
            return std::unexpected(std::format("cannot hash {}", file.string()));
        std::string hex;
        for (auto byte : digest)
            hex += std::format("{:02x}", byte);
        return hex;
    }
#endif

    class SystemUpdateEnv final : public IUpdateEnv {
    public:
        explicit SystemUpdateEnv(std::stop_token stop)
            : m_stop(std::move(stop))
        {
        }

        std::optional<fs::path> currentExecutable() override
        {
            fs::path raw;
#if defined(_WIN32)
            std::wstring buf(MAX_PATH, L'\0');
            for (;;) {
                auto n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
                if (n == 0)
                    return std::nullopt;
                if (n < buf.size()) {
                    buf.resize(n);
                    break;
                }
                buf.resize(buf.size() * 2); // truncated: try a larger buffer
            }
            raw = buf;
#elif defined(__APPLE__)
            uint32_t size = 0;
            _NSGetExecutablePath(nullptr, &size);
            std::string buf(size, '\0');
            if (_NSGetExecutablePath(buf.data(), &size) != 0)
                return std::nullopt;
            raw = buf.c_str();
#else
            raw = "/proc/self/exe";
#endif
            std::error_code ec;
            auto resolved = fs::canonical(raw, ec);
            if (ec)
                return std::nullopt;
            return resolved;
        }

        bool canDownload() override { return findProgram(systemTool("curl")).has_value(); }

        bool showsProgress() const override { return stdoutIsTerminal(); }

        std::expected<std::string, std::string> latestReleaseTag() override
        {
            // Follow the /releases/latest redirect: no API token, no rate limit.
#ifdef _WIN32
            constexpr const char* discard = "NUL";
#else
            constexpr const char* discard = "/dev/null";
#endif
            auto r = run({ systemTool("curl"), "--proto", "=https", "--tlsv1.2", "-fsSL", "-o", discard,
                             "-w", "%{url_effective}",
                             std::format("https://github.com/{}/releases/latest", kReleaseRepo) },
                std::chrono::seconds(60));
            if (!r)
                return std::unexpected(r.error());
            auto url = trimmed(r->stdoutOutput);
            auto tag = url.substr(url.rfind('/') + 1);
            if (tag.empty() || tag == "latest")
                return std::unexpected(std::format("cannot find the latest release tag in {}", url));
            return tag;
        }

        std::expected<void, std::string> download(const std::string& url, const fs::path& dest) override
        {
            auto r = run({ systemTool("curl"), "--proto", "=https", "--tlsv1.2", "-fsSL", "-o", dest.string(), url },
                std::chrono::minutes(10));
            if (!r)
                return std::unexpected(r.error());
            return { };
        }

        std::expected<std::string, std::string> sha256(const fs::path& file) override
        {
#ifdef _WIN32
            return windowsSha256(file);
#else
            std::vector<std::string> args;
            if (findProgram("sha256sum"))
                args = { "sha256sum", file.string() };
            else if (findProgram("shasum"))
                args = { "shasum", "-a", "256", file.string() };
            else
                return std::unexpected("neither sha256sum nor shasum is installed to verify the download");
            auto r = run(args, std::chrono::minutes(1));
            if (!r)
                return std::unexpected(r.error());
            auto out = r->stdoutOutput;
            return out.substr(0, out.find(' '));
#endif
        }

        std::expected<void, std::string> extract(const fs::path& archive, const fs::path& intoDir) override
        {
            // -xf: GNU tar and bsdtar both detect gzip, and bsdtar (Windows'
            // tar.exe, macOS) reads .zip too.
            auto r = run({ systemTool("tar"), "-xf", archive.string(), "-C", intoDir.string() },
                std::chrono::minutes(2));
            if (!r)
                return std::unexpected(r.error());
            return { };
        }

        std::expected<std::string, std::string> runVersion(const fs::path& binary) override
        {
            auto r = run({ binary.string(), "--version" }, std::chrono::seconds(30));
            if (!r)
                return std::unexpected(r.error());
            return trimmed(r->stdoutOutput);
        }

        std::ostream& out() override { return std::cout; }
        std::ostream& err() override { return std::cerr; }

    private:
        // Runs argv to completion; a failure carries its stderr.
        std::expected<ProcessResult, std::string> run(
            const std::vector<std::string>& args, std::chrono::milliseconds timeout)
        {
            try {
                auto r = Process(args).wait({ .timeout = timeout, .stop = m_stop });
                if (r.cancelled)
                    return std::unexpected("interrupted");
                if (r.timedOut)
                    return std::unexpected(std::format("{} timed out", args.front()));
                if (r.exitCode != 0) {
                    auto detail = trimmed(r.stderrOutput);
                    return std::unexpected(std::format("{} failed (exit {}){}{}", toolName(args.front()),
                        r.exitCode, detail.empty() ? "" : ": ", detail));
                }
                return r;
            } catch (const std::system_error& e) {
                return std::unexpected(std::format("cannot run {}: {}", args.front(), e.what()));
            }
        }

        // "tar" for C:\Windows\System32\tar.exe, so messages read the same everywhere.
        static std::string toolName(const std::string& program)
        {
            auto name = fs::path(program).stem().string();
            return name == "curl" || name == "tar" ? name : program;
        }

        std::stop_token m_stop;
    };

    // Downloads url to dest, showing on a terminal how much has arrived.
    std::expected<void, std::string> downloadWithProgress(
        IUpdateEnv& env, const std::string& url, const fs::path& dest)
    {
        if (!env.showsProgress())
            return env.download(url, dest);
        std::size_t shown = 0;
        std::expected<void, std::string> result;
        {
            // Only this thread writes to out() while the download runs.
            std::jthread meter([&](const std::stop_token& done) {
                std::mutex mutex;
                std::condition_variable_any wake;
                std::unique_lock lock(mutex);
                while (!wake.wait_for(lock, done, std::chrono::milliseconds(250),
                    [&done] { return done.stop_requested(); })) {
                    std::error_code ec;
                    const auto bytes = fs::file_size(dest, ec);
                    if (ec)
                        continue;
                    const auto line = std::format("  {:.1f} MB received", static_cast<double>(bytes) / 1e6);
                    env.out() << "\r" << line << std::flush;
                    shown = std::max(shown, line.size());
                }
            });
            result = env.download(url, dest);
        }
        if (shown > 0)
            env.out() << "\r" << std::string(shown, ' ') << "\r" << std::flush;
        return result;
    }

} // namespace

int runUpdateCommand(const UpdateOptions& options, IUpdateEnv& env)
{
    auto fail = [&env](const std::string& message) {
        env.err() << "maketex: update: " << terminalSafe(message) << "\n";
        return kExitEnvironment;
    };
    const std::string repo = std::format("https://github.com/{}", kReleaseRepo);
    // A failure with what to do about it, unless the user ended the update.
    auto failWithHint = [&](const std::string& message, std::string_view hint) {
        const int code = fail(message);
        if (!options.stop.stop_requested())
            env.err() << "  hint: " << hint << "\n";
        return code;
    };
    const std::string checkConnection
        = std::format("check your network connection and try again, or download maketex from {}/releases", repo);
    const std::string tryAgain = std::format("try again, or download maketex from {}/releases", repo);
    const std::string reportIt = std::format("try again; if it keeps failing, report it at {}/issues", repo);

    auto target = releaseTarget();
    if (!target)
        return fail("no prebuilt release exists for this platform; build from source instead");
    auto exe = env.currentExecutable();
    if (!exe)
        return fail("cannot locate the running maketex executable");

    // Refuse before touching the network when the binary can't be replaced.
    auto managed = packageManagerHint(*exe);
    if (!options.checkOnly) {
        if (managed)
            return fail(*managed);
        if (!isWritableDirectory(exe->parent_path())) {
#ifdef _WIN32
            constexpr std::string_view rerun = "rerun `maketex update` from an administrator terminal";
#else
            constexpr std::string_view rerun = "rerun as `sudo maketex update`";
#endif
            return fail(std::format("{} is not writable; {}", exe->parent_path().string(), rerun));
        }
    }

    if (!env.canDownload())
        return failWithHint("curl, which downloads the release, is not installed", std::format("install curl and try again, or download maketex from {}/releases", repo));

    const std::string currentText(maketex::version());
    auto tag = env.latestReleaseTag();
    if (!tag)
        return failWithHint("cannot look up the latest release: " + tag.error(), checkConnection);
    auto latest = parseReleaseVersion(*tag);
    if (!latest)
        return fail(std::format("the latest release tag `{}` is not a version", *tag));
    const std::string latestText = std::format("{}.{}.{}", latest->major, latest->minor, latest->patch);

    // An unparseable current version (a dev build) always counts as older.
    auto current = parseReleaseVersion(currentText);
    bool newer = !current || *latest > *current;

    if (!newer && !options.force) {
        env.out() << "maketex " << currentText << " is up to date\n";
        return kExitSuccess;
    }
    if (options.checkOnly) {
        if (newer)
            env.out() << "maketex " << latestText << " is available (installed: " << currentText
                      << ")\n"
                      << (managed ? *managed : std::string("run `maketex update` to install it"))
                      << "\n";
        else
            env.out() << "maketex " << currentText << " is up to date\n";
        return kExitSuccess;
    }
    const std::string archive = releaseArchiveName(latestText, *target);
    const std::string base = std::format("https://github.com/{}/releases/download/{}", kReleaseRepo, *tag);

    try {
        // Beside the binary, not in the shared /tmp: the download never sits
        // in a world-writable directory, and the final rename stays on one
        // filesystem.
        TempDir tmp(exe->parent_path());
        env.out() << "Downloading maketex " << latestText << " (" << *target << ")...\n"
                  << std::flush;
        for (const auto& file : { std::string("SHA256SUMS.txt"), archive })
            if (auto r = downloadWithProgress(env, std::format("{}/{}", base, file), tmp.path() / file); !r)
                return failWithHint(std::format("cannot download {}: {}", file, r.error()), checkConnection);

        auto sums = readFile(tmp.path() / "SHA256SUMS.txt");
        if (!sums)
            return failWithHint(sums.error(), tryAgain);
        auto expected = checksumFor(*sums, archive);
        if (!expected)
            return failWithHint(std::format("{} is not listed in SHA256SUMS.txt", archive), reportIt);
        auto actual = env.sha256(tmp.path() / archive);
        if (!actual)
            return failWithHint("cannot verify the download: " + actual.error(), tryAgain);
        if (*actual != *expected)
            return failWithHint(std::format("checksum mismatch for {} (expected {}, got {})", archive,
                                    *expected, *actual),
                reportIt);

        if (auto r = env.extract(tmp.path() / archive, tmp.path()); !r)
            return failWithHint(r.error(), tryAgain);
        auto binaryName = releaseBinaryName(*target);
        auto newBinary = tmp.path() / std::format("maketex-{}-{}", latestText, *target) / "bin" / binaryName;
        if (!fs::is_regular_file(newBinary))
            return failWithHint(std::format("{} has no bin/{}", archive, binaryName), reportIt);
        auto reported = env.runVersion(newBinary);
        if (!reported)
            return failWithHint(std::format("the downloaded binary does not run: {}", reported.error()),
                std::format("this system may be too old for it; build maketex from source: {}", repo));

        if (auto r = replaceExecutable(newBinary, *exe); !r)
            return failWithHint(r.error(), tryAgain);
    } catch (const std::system_error& e) {
        return failWithHint(e.what(), tryAgain);
    }

    if (newer)
        env.out() << "Updated maketex " << currentText << " -> " << latestText << " (" << exe->string() << ")\n";
    else
        env.out() << "Installed maketex " << latestText << " (" << exe->string() << ")\n";
    return kExitSuccess;
}

std::unique_ptr<IUpdateEnv> makeSystemUpdateEnv(std::stop_token stop)
{
    return std::make_unique<SystemUpdateEnv>(std::move(stop));
}

int runUpdateCommand(const UpdateOptions& options)
{
    return runUpdateCommand(options, *makeSystemUpdateEnv(options.stop));
}

} // namespace maketex::cli

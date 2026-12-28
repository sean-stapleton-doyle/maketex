#include "commands/UpdateCommand.h"

#include "CliArgs.h"
#include "test_utils.h"

#include "maketex/Build.h"
#include "maketex/Process.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using maketex::cli::checksumFor;
using maketex::cli::IUpdateEnv;
using maketex::cli::kExitEnvironment;
using maketex::cli::kExitSuccess;
using maketex::cli::makeSystemUpdateEnv;
using maketex::cli::packageManagerHint;
using maketex::cli::parseReleaseVersion;
using maketex::cli::platformName;
using maketex::cli::previousExecutablePath;
using maketex::cli::releaseArchiveName;
using maketex::cli::releaseBinaryName;
using maketex::cli::releaseTarget;
using maketex::cli::ReleaseVersion;
using maketex::cli::replaceExecutable;
using maketex::cli::runUpdateCommand;

TEST(ParseReleaseVersion, acceptsTagsAndPlainVersions)
{
    EXPECT_EQ(parseReleaseVersion("v0.2.3"), (ReleaseVersion { 0, 2, 3 }));
    EXPECT_EQ(parseReleaseVersion("10.20.30"), (ReleaseVersion { 10, 20, 30 }));
}

TEST(ParseReleaseVersion, rejectsAnythingElse)
{
    for (const char* bad : { "", "v", "1.2", "1.2.3.4.5", "1.2.3-rc1", "latest", "v1..2", "1.-2.3" })
        EXPECT_FALSE(parseReleaseVersion(bad)) << bad;
}

TEST(ParseReleaseVersion, comparesNumerically)
{
    EXPECT_GT(*parseReleaseVersion("0.10.0"), *parseReleaseVersion("0.9.9"));
    EXPECT_GT(*parseReleaseVersion("1.0.0"), *parseReleaseVersion("0.99.99"));
    EXPECT_EQ(*parseReleaseVersion("v1.2.3"), *parseReleaseVersion("1.2.3"));
}

TEST(ReleaseTarget, matchesAReleasedPlatform)
{
    auto platform = platformName();
    ASSERT_TRUE(platform);
    auto target = releaseTarget();
    ASSERT_TRUE(target);
    EXPECT_EQ(*target, *platform);
    EXPECT_TRUE(*target == "macos-arm64" || *target == "macos-x86_64"
        || *target == "linux-x86_64" || *target == "linux-arm64"
        || *target == "windows-x86_64" || *target == "windows-arm64")
        << *target;
}

TEST(ReleaseArchiveName, matchesTheReleaseWorkflow)
{
    EXPECT_EQ(releaseArchiveName("0.2.3", "linux-arm64"), "maketex-0.2.3-linux-arm64.tar.gz");
    EXPECT_EQ(releaseArchiveName("0.2.3", "macos-x86_64"), "maketex-0.2.3-macos-x86_64.tar.gz");
    EXPECT_EQ(releaseArchiveName("0.2.3", "windows-arm64"), "maketex-0.2.3-windows-arm64.zip");
}

TEST(ReleaseBinaryName, isAnExeOnWindowsOnly)
{
    EXPECT_EQ(releaseBinaryName("linux-x86_64"), "maketex");
    EXPECT_EQ(releaseBinaryName("macos-arm64"), "maketex");
    EXPECT_EQ(releaseBinaryName("windows-x86_64"), "maketex.exe");
}

TEST(ChecksumFor, findsTheMatchingLine)
{
    std::string sums = "aaa  maketex-0.2.3-linux-x86_64.tar.gz\n"
                       "bbb *maketex-0.2.3-macos-arm64.tar.gz\r\n"
                       "ccc  maketex_0.2.3_amd64.deb\n";
    EXPECT_EQ(checksumFor(sums, "maketex-0.2.3-linux-x86_64.tar.gz"), "aaa");
    EXPECT_EQ(checksumFor(sums, "maketex-0.2.3-macos-arm64.tar.gz"), "bbb");
    EXPECT_FALSE(checksumFor(sums, "maketex-0.2.3-linux-arm64.tar.gz"));
    EXPECT_FALSE(checksumFor(sums, "maketex-0.2.3"));
}

TEST(PackageManagerHint, recognisesPackageManagedPaths)
{
    auto brew = packageManagerHint("/opt/homebrew/Cellar/maketex/0.2.3/bin/maketex");
    ASSERT_TRUE(brew);
    EXPECT_NE(brew->find("brew upgrade maketex"), std::string::npos);
    EXPECT_TRUE(packageManagerHint("/usr/local/Cellar/maketex/0.2.3/bin/maketex"));
    EXPECT_TRUE(packageManagerHint("/usr/bin/maketex"));
    EXPECT_TRUE(packageManagerHint("/nix/store/abc-maketex/bin/maketex"));
}

TEST(PackageManagerHint, recognisesWindowsPackageManagers)
{
    auto scoop = packageManagerHint(
        "C:\\Users\\me\\scoop\\apps\\maketex\\1.3.0\\bin\\maketex.exe");
    ASSERT_TRUE(scoop);
    EXPECT_NE(scoop->find("scoop update maketex"), std::string::npos);
    EXPECT_TRUE(packageManagerHint("C:\\ProgramData\\scoop\\apps\\maketex\\current\\bin\\maketex.exe"));

    auto winget = packageManagerHint("C:\\Users\\me\\AppData\\Local\\Microsoft\\WinGet\\Packages\\"
                                     "SeanStapletonDoyle.maketex_Microsoft.Winget.Source_8wekyb3d8bbwe\\"
                                     "maketex-1.3.0-windows-x86_64\\bin\\maketex.exe");
    ASSERT_TRUE(winget);
    EXPECT_NE(winget->find("winget upgrade maketex"), std::string::npos);
    EXPECT_TRUE(packageManagerHint("C:/Program Files/WinGet/Packages/SeanStapletonDoyle.maketex/bin/maketex.exe"));

    // install.ps1's own location stays self-updating.
    EXPECT_FALSE(packageManagerHint("C:\\Users\\me\\AppData\\Local\\Programs\\maketex\\bin\\maketex.exe"));
}

TEST(PackageManagerHint, allowsSelfInstalledPaths)
{
    EXPECT_FALSE(packageManagerHint("/home/me/.local/bin/maketex"));
    EXPECT_FALSE(packageManagerHint("/usr/local/bin/maketex"));
}

namespace {

// Serves a "release" from files on disk: download copies them, extract and
// sha256 run the real tools on them.
class FakeUpdateEnv : public IUpdateEnv {
public:
    explicit FakeUpdateEnv(std::optional<fs::path> exe)
        : exe(std::move(exe))
    {
    }

    // Checksums and archives are handled for real, as on this platform.
    std::unique_ptr<IUpdateEnv> real = makeSystemUpdateEnv({ });

    std::optional<fs::path> exe;
    std::expected<std::string, std::string> latestTag = "v99.0.0";
    int tagLookups = 0;
    bool sha256Fails = false;
    bool extractFails = false;
    std::map<std::string, fs::path> files; // url -> source file
    std::vector<std::string> downloaded;
    std::vector<fs::path> downloadedTo;
    bool newBinaryRuns = true;
    bool curlInstalled = true;
    bool terminal = false;
    std::chrono::milliseconds downloadTime { 0 };
    std::ostringstream outStream;
    std::ostringstream errStream;

    std::optional<fs::path> currentExecutable() override { return exe; }
    bool canDownload() override { return curlInstalled; }
    bool showsProgress() const override { return terminal; }
    std::expected<std::string, std::string> latestReleaseTag() override
    {
        ++tagLookups;
        return latestTag;
    }

    std::expected<void, std::string> download(const std::string& url, const fs::path& dest) override
    {
        downloaded.push_back(url);
        downloadedTo.push_back(dest);
        auto it = files.find(url);
        if (it == files.end())
            return std::unexpected("404 " + url);
        fs::copy_file(it->second, dest);
        std::this_thread::sleep_for(downloadTime);
        return { };
    }

    std::expected<std::string, std::string> sha256(const fs::path& file) override
    {
        if (sha256Fails)
            return std::unexpected("shasum is broken");
        return real->sha256(file);
    }

    std::expected<void, std::string> extract(const fs::path& archive, const fs::path& intoDir) override
    {
        if (extractFails)
            return std::unexpected("tar is broken");
        return real->extract(archive, intoDir);
    }

    std::expected<std::string, std::string> runVersion(const fs::path&) override
    {
        if (!newBinaryRuns)
            return std::unexpected("exec format error");
        return "99.0.0";
    }

    std::ostream& out() override { return outStream; }
    std::ostream& err() override { return errStream; }
};

void writeFile(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

std::string readFile(const fs::path& p)
{
    std::ifstream in(p);
    return { std::istreambuf_iterator<char>(in), { } };
}

// Packs dir/name into `archive` the way the release workflow does: a .zip
// for Windows (bsdtar picks the format from the name with -a), a .tar.gz
// elsewhere.
void makeArchive(const fs::path& archive, const fs::path& dir, const std::string& name)
{
    std::vector<std::string> args { "tar", archive.extension() == ".zip" ? "-a" : "-z", "-cf",
        archive.string(), "-C", dir.string(), name };
    auto r = maketex::Process(args).wait();
    ASSERT_EQ(r.exitCode, 0) << r.stderrOutput;
}

class UpdateCommandTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        root = maketex::test_utils::uniqueTempDir("maketex_update");
        fs::remove_all(root);
        auto released = releaseTarget();
        ASSERT_TRUE(released);
        target = *released;
        installDir = root / "bin";
        exe = installDir / releaseBinaryName(target);
        writeFile(exe, "old binary");
    }

    void TearDown() override { fs::remove_all(root); }

    // A release archive for `version` holding `binaryText` as
    // bin/maketex(.exe), registered with env under the URLs runUpdateCommand
    // fetches.
    void publishRelease(FakeUpdateEnv& env, const std::string& version, const std::string& binaryText,
        bool corruptChecksum = false, std::string binaryPath = { })
    {
        if (binaryPath.empty())
            binaryPath = "bin/" + std::string(releaseBinaryName(target));
        auto pkg = "maketex-" + version + "-" + target;
        auto stage = root / "stage";
        writeFile(stage / pkg / binaryPath, binaryText);
        auto archiveName = releaseArchiveName(version, target);
        auto archive = root / "dist" / archiveName;
        fs::create_directories(archive.parent_path());
        makeArchive(archive, stage, pkg);
        auto hash = env.sha256(archive).value();
        if (corruptChecksum)
            hash = std::string(hash.size(), '0');
        auto sums = root / "dist" / "SHA256SUMS.txt";
        writeFile(sums, hash + "  " + archiveName + "\n");
        auto base = "https://github.com/sean-stapleton-doyle/maketex/releases/download/v" + version;
        env.files[base + "/" + archiveName] = archive;
        env.files[base + "/SHA256SUMS.txt"] = sums;
    }

    fs::path root;
    fs::path installDir;
    fs::path exe;
    std::string target;
};

} // namespace

TEST_F(UpdateCommandTest, replacesTheBinaryWithTheLatestRelease)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitSuccess) << env.errStream.str();
    EXPECT_EQ(readFile(exe), "new binary");
    EXPECT_EQ(fs::status(exe).permissions() & fs::perms::owner_exec, fs::perms::owner_exec);
    EXPECT_NE(env.outStream.str().find("-> 99.0.0"), std::string::npos) << env.outStream.str();
    // Staged in a private directory beside the binary, never the shared temp dir.
    ASSERT_FALSE(env.downloadedTo.empty());
    for (const auto& dest : env.downloadedTo) {
        EXPECT_EQ(dest.parent_path().parent_path(), installDir) << dest;
        EXPECT_TRUE(dest.parent_path().filename().string().starts_with(".maketex-update-")) << dest;
    }
    // No staging file left behind.
    EXPECT_EQ(std::distance(fs::directory_iterator(installDir), fs::directory_iterator { }), 1);
}

TEST_F(UpdateCommandTest, upToDateDownloadsNothing)
{
    FakeUpdateEnv env(exe);
    env.latestTag = "v" + std::string(maketex::version());

    EXPECT_EQ(runUpdateCommand({ }, env), kExitSuccess);
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.outStream.str().find("is up to date"), std::string::npos);
}

TEST_F(UpdateCommandTest, forceReinstallsTheCurrentRelease)
{
    FakeUpdateEnv env(exe);
    std::string current(maketex::version());
    env.latestTag = "v" + current;
    publishRelease(env, current, "same version, fresh copy");

    EXPECT_EQ(runUpdateCommand({ .force = true }, env), kExitSuccess) << env.errStream.str();
    EXPECT_EQ(readFile(exe), "same version, fresh copy");
}

TEST_F(UpdateCommandTest, checkOnlyReportsWithoutDownloading)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");

    EXPECT_EQ(runUpdateCommand({ .checkOnly = true }, env), kExitSuccess);
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.outStream.str().find("99.0.0 is available"), std::string::npos);
}

TEST_F(UpdateCommandTest, checksumMismatchKeepsTheOldBinary)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "tampered binary", /*corruptChecksum=*/true);

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("checksum mismatch"), std::string::npos);
}

TEST_F(UpdateCommandTest, brokenDownloadKeepsTheOldBinary)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    env.newBinaryRuns = false;

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("does not run"), std::string::npos);
}

TEST_F(UpdateCommandTest, missingArchiveFails)
{
    FakeUpdateEnv env(exe); // no files published

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("404"), std::string::npos);
}

TEST_F(UpdateCommandTest, packageManagedInstallsAreLeftAlone)
{
    FakeUpdateEnv env("/opt/homebrew/Cellar/maketex/0.0.1/bin/maketex");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(env.tagLookups, 0);
    EXPECT_NE(env.errStream.str().find("brew upgrade maketex"), std::string::npos);
}

TEST_F(UpdateCommandTest, checkOnlyNamesThePackageManagerToUse)
{
    FakeUpdateEnv env("/opt/homebrew/Cellar/maketex/0.0.1/bin/maketex");

    EXPECT_EQ(runUpdateCommand({ .checkOnly = true }, env), kExitSuccess);
    EXPECT_NE(env.outStream.str().find("99.0.0 is available"), std::string::npos);
    EXPECT_NE(env.outStream.str().find("brew upgrade maketex"), std::string::npos);
}

TEST_F(UpdateCommandTest, checkOnlyWithForceStillReportsUpToDate)
{
    FakeUpdateEnv env(exe);
    env.latestTag = "v" + std::string(maketex::version());

    EXPECT_EQ(runUpdateCommand({ .checkOnly = true, .force = true }, env), kExitSuccess);
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_NE(env.outStream.str().find("is up to date"), std::string::npos);
}

TEST_F(UpdateCommandTest, unknownExecutableFails)
{
    FakeUpdateEnv env(std::nullopt);

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("cannot locate"), std::string::npos);
}

TEST_F(UpdateCommandTest, tagLookupFailureIsReported)
{
    FakeUpdateEnv env(exe);
    env.latestTag = std::unexpected("curl failed (exit 6): could not resolve host");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("could not resolve host"), std::string::npos);
    EXPECT_NE(env.errStream.str().find("hint: check your network connection"), std::string::npos)
        << env.errStream.str();
    EXPECT_NE(env.errStream.str().find("https://github.com/sean-stapleton-doyle/maketex/releases"), std::string::npos)
        << env.errStream.str();
}

TEST_F(UpdateCommandTest, aFailedDownloadNamesTheFileAndANextStep)
{
    FakeUpdateEnv env(exe); // no files published

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("cannot download SHA256SUMS.txt: 404"), std::string::npos)
        << env.errStream.str();
    EXPECT_NE(env.errStream.str().find("hint: check your network connection"), std::string::npos)
        << env.errStream.str();

    // Ended by Ctrl-C: nothing went wrong, so nothing to advise.
    FakeUpdateEnv stopped(exe);
    std::stop_source stop;
    stop.request_stop();
    EXPECT_EQ(runUpdateCommand({ .stop = stop.get_token() }, stopped), kExitEnvironment);
    EXPECT_EQ(stopped.errStream.str().find("hint:"), std::string::npos) << stopped.errStream.str();
}

TEST_F(UpdateCommandTest, withoutCurlItSaysToInstallIt)
{
    FakeUpdateEnv env(exe);
    env.curlInstalled = false;

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(env.tagLookups, 0);
    EXPECT_NE(env.errStream.str().find("hint: install curl"), std::string::npos) << env.errStream.str();
}

TEST_F(UpdateCommandTest, downloadsShowProgressOnATerminalOnly)
{
    for (bool terminal : { true, false }) {
        FakeUpdateEnv env(exe);
        publishRelease(env, "99.0.0", "new binary");
        env.terminal = terminal;
        env.downloadTime = std::chrono::milliseconds(700);

        EXPECT_EQ(runUpdateCommand({ }, env), kExitSuccess) << env.errStream.str();
        EXPECT_EQ(env.outStream.str().find("MB received") != std::string::npos, terminal)
            << env.outStream.str();
        EXPECT_EQ(env.outStream.str().find('\r') != std::string::npos, terminal);
    }
}

TEST_F(UpdateCommandTest, nonVersionTagIsRejected)
{
    FakeUpdateEnv env(exe);
    env.latestTag = "nightly";

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("`nightly` is not a version"), std::string::npos);
}

TEST_F(UpdateCommandTest, aReleaseTagFromTheNetworkCannotSendTheTerminalEscapes)
{
    FakeUpdateEnv env(exe);
    env.latestTag = "v1\x1b]0;pwned\x07";

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(env.errStream.str().find('\x1b'), std::string::npos) << env.errStream.str();
    EXPECT_NE(env.errStream.str().find("`v1\\x1b]0;pwned\\x07` is not a version"), std::string::npos)
        << env.errStream.str();
}

TEST_F(UpdateCommandTest, archiveMissingFromChecksumsFails)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    writeFile(root / "dist" / "SHA256SUMS.txt", "abc  some-other-file.tar.gz\n");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("not listed in SHA256SUMS.txt"), std::string::npos);
}

TEST_F(UpdateCommandTest, checksumToolFailureKeepsTheOldBinary)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    env.sha256Fails = true;

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("shasum is broken"), std::string::npos);
}

TEST_F(UpdateCommandTest, extractFailureKeepsTheOldBinary)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    env.extractFails = true;

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("tar is broken"), std::string::npos);
}

TEST_F(UpdateCommandTest, archiveWithoutBinaryFails)
{
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "misplaced binary", false, "maketex");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_EQ(readFile(exe), "old binary");
    EXPECT_NE(env.errStream.str().find("has no bin/maketex"), std::string::npos);
}

TEST_F(UpdateCommandTest, failedReplaceLeavesNoStagingFile)
{
    // A non-empty directory where the binary should be: rename can't replace it.
    fs::remove(exe);
    writeFile(exe / "occupied", "x");
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("cannot replace"), std::string::npos);
    EXPECT_EQ(std::distance(fs::directory_iterator(installDir), fs::directory_iterator { }), 1);
}

TEST_F(UpdateCommandTest, unwritableDirectoryFailsBeforeDownloading)
{
#ifdef _WIN32
    GTEST_SKIP() << "Windows has no read-only directories to test with";
#endif
    if (maketex::test_utils::runningAsRoot())
        GTEST_SKIP() << "root can write anywhere";
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    fs::permissions(installDir, fs::perms::owner_read | fs::perms::owner_exec);

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    fs::permissions(installDir, fs::perms::owner_all);
    EXPECT_EQ(env.tagLookups, 0);
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_NE(env.errStream.str().find("sudo maketex update"), std::string::npos);
}

namespace {

// The real environment, minus the network: curl, tar, and the checksum
// tool run for real on local files.
class SystemUpdateEnvTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        root = maketex::test_utils::uniqueTempDir("maketex_sysupdate");
        fs::remove_all(root);
        fs::create_directories(root);
    }

    void TearDown() override { fs::remove_all(root); }

    // A program running `posix` as a shell script, or `windows` as a batch
    // file on Windows.
    fs::path script(const std::string& name, const std::string& posix, const std::string& windows)
    {
#ifdef _WIN32
        auto path = root / (name + ".bat");
        writeFile(path, "@echo off\n" + windows + "\n");
        (void)posix;
#else
        auto path = root / name;
        writeFile(path, "#!/bin/sh\n" + posix + "\n");
        fs::permissions(path, fs::perms::owner_all);
        (void)windows;
#endif
        return path;
    }

    fs::path root;
    std::unique_ptr<IUpdateEnv> env = makeSystemUpdateEnv({ });
};

} // namespace

TEST_F(SystemUpdateEnvTest, currentExecutableIsThisBinary)
{
    auto exe = env->currentExecutable();
    ASSERT_TRUE(exe);
    EXPECT_TRUE(exe->is_absolute());
    EXPECT_TRUE(fs::is_regular_file(*exe));
    EXPECT_EQ(exe->stem(), "maketex_tests");
}

TEST_F(SystemUpdateEnvTest, sha256MatchesKnownDigest)
{
    writeFile(root / "abc", "abc");
    EXPECT_EQ(env->sha256(root / "abc"),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_F(SystemUpdateEnvTest, extractUnpacksAnArchive)
{
    writeFile(root / "src" / "pkg" / "hello.txt", "hi");
    makeArchive(root / "a.tar.gz", root / "src", "pkg");
    fs::create_directories(root / "out");

    ASSERT_TRUE(env->extract(root / "a.tar.gz", root / "out"));
    EXPECT_EQ(readFile(root / "out" / "pkg" / "hello.txt"), "hi");
}

#ifdef _WIN32
TEST_F(SystemUpdateEnvTest, extractUnpacksAWindowsReleaseZip)
{
    writeFile(root / "src" / "pkg" / "bin" / "maketex.exe", "exe");
    makeArchive(root / "a.zip", root / "src", "pkg");
    fs::create_directories(root / "out");

    ASSERT_TRUE(env->extract(root / "a.zip", root / "out"));
    EXPECT_EQ(readFile(root / "out" / "pkg" / "bin" / "maketex.exe"), "exe");
}
#endif

TEST_F(SystemUpdateEnvTest, extractReportsACorruptArchive)
{
    writeFile(root / "bad.tar.gz", "not gzip");
    auto r = env->extract(root / "bad.tar.gz", root);
    ASSERT_FALSE(r);
    EXPECT_NE(r.error().find("tar failed"), std::string::npos) << r.error();
}

TEST_F(SystemUpdateEnvTest, runVersionReturnsTrimmedOutput)
{
    EXPECT_EQ(env->runVersion(script("ok", "echo 9.9.9", "echo 9.9.9")), "9.9.9");
}

TEST_F(SystemUpdateEnvTest, runVersionReportsAFailingBinary)
{
    auto r = env->runVersion(script("broken", "echo 'dyld: missing symbol' >&2; exit 4",
        "echo dyld: missing symbol 1>&2\nexit /b 4"));
    ASSERT_FALSE(r);
    EXPECT_NE(r.error().find("exit 4"), std::string::npos) << r.error();
    EXPECT_NE(r.error().find("dyld: missing symbol"), std::string::npos) << r.error();
}

TEST_F(SystemUpdateEnvTest, runVersionReportsAMissingBinary)
{
    auto r = env->runVersion(root / "absent");
    ASSERT_FALSE(r);
    EXPECT_NE(r.error().find("cannot run"), std::string::npos) << r.error();
}

TEST_F(SystemUpdateEnvTest, downloadRefusesPlainHttp)
{
    // --proto =https: curl refuses before opening any connection.
    auto r = env->download("http://127.0.0.1:9/maketex.tar.gz", root / "x");
    ASSERT_FALSE(r);
    EXPECT_NE(r.error().find("curl failed"), std::string::npos) << r.error();
    EXPECT_FALSE(fs::exists(root / "x"));
}

TEST_F(SystemUpdateEnvTest, stopInterruptsARunningTool)
{
    std::stop_source stop;
    auto stoppable = makeSystemUpdateEnv(stop.get_token());
    stop.request_stop();
    auto r = stoppable->runVersion(script("slow", "sleep 30", "ping -n 31 127.0.0.1 >nul"));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), "interrupted");
}

// ── replaceExecutable ────────────────────────────────────────────────────────

TEST(ReplaceExecutable, replacesAnIdleBinary)
{
    maketex::test_utils::ScopedTempDir tmp("maketex_replace");
    auto exe = tmp.path() / "app";
    writeFile(exe, "old");
    writeFile(tmp.path() / "new", "new");

    ASSERT_TRUE(replaceExecutable(tmp.path() / "new", exe));
    EXPECT_EQ(readFile(exe), "new");
    EXPECT_FALSE(fs::exists(tmp.path() / "new"));
    EXPECT_FALSE(fs::exists(previousExecutablePath(exe)));
}

#ifdef MAKETEX_PROCESS_CHILD
TEST(ReplaceExecutable, replacesABinaryThatIsRunning)
{
    // `maketex update` replaces the very binary that runs it. Windows
    // refuses to overwrite a running .exe, so this is the case that matters.
    maketex::test_utils::ScopedTempDir tmp("maketex_replace_running");
    auto exe = tmp.path() / fs::path(MAKETEX_PROCESS_CHILD).filename();
    fs::copy_file(MAKETEX_PROCESS_CHILD, exe);
    writeFile(tmp.path() / "new", "new");
    // A leftover from an earlier update is cleared out of the way.
    writeFile(previousExecutablePath(exe), "stale");

    std::vector<std::string> args { exe.string(), "sleep", "3000" };
    maketex::Process running(args);
    auto replaced = replaceExecutable(tmp.path() / "new", exe);
    std::stop_source stop;
    stop.request_stop();
    running.wait({ .stop = stop.get_token() });

    ASSERT_TRUE(replaced) << replaced.error();
    EXPECT_EQ(readFile(exe), "new");
}
#endif

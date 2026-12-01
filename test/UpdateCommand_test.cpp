#include "commands/UpdateCommand.h"

#include "CliArgs.h"
#include "test_utils.h"

#include "maketex/Build.h"
#include "maketex/Process.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stop_token>
#include <string>

namespace fs = std::filesystem;
using maketex::cli::checksumFor;
using maketex::cli::IUpdateEnv;
using maketex::cli::kExitEnvironment;
using maketex::cli::kExitSuccess;
using maketex::cli::makeSystemUpdateEnv;
using maketex::cli::packageManagerHint;
using maketex::cli::parseReleaseVersion;
using maketex::cli::platformName;
using maketex::cli::releaseArchiveName;
using maketex::cli::releaseTarget;
using maketex::cli::ReleaseVersion;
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
#ifdef _WIN32
    // No Windows release archives yet: named, but nothing to download.
    EXPECT_TRUE(*platform == "windows-arm64" || *platform == "windows-x86_64") << *platform;
    EXPECT_FALSE(target);
#else
    ASSERT_TRUE(target);
    EXPECT_EQ(*target, *platform);
    EXPECT_TRUE(*target == "macos-arm64" || *target == "macos-x86_64"
        || *target == "linux-x86_64" || *target == "linux-arm64")
        << *target;
#endif
}

TEST(ReleaseArchiveName, matchesTheReleaseWorkflow)
{
    EXPECT_EQ(releaseArchiveName("0.2.3", "linux-arm64"), "maketex-0.2.3-linux-arm64.tar.gz");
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

    std::optional<fs::path> exe;
    std::expected<std::string, std::string> latestTag = "v99.0.0";
    int tagLookups = 0;
    bool sha256Fails = false;
    bool extractFails = false;
    std::map<std::string, fs::path> files; // url -> source file
    std::vector<std::string> downloaded;
    std::vector<fs::path> downloadedTo;
    bool newBinaryRuns = true;
    std::ostringstream outStream;
    std::ostringstream errStream;

    std::optional<fs::path> currentExecutable() override { return exe; }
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
        return { };
    }

    std::expected<std::string, std::string> sha256(const fs::path& file) override
    {
        if (sha256Fails)
            return std::unexpected("shasum is broken");
        auto r = run({ "sh", "-c", "sha256sum \"$1\" 2>/dev/null || shasum -a 256 \"$1\"", "sh", file.string() });
        if (!r)
            return r;
        return r->substr(0, r->find(' '));
    }

    std::expected<void, std::string> extract(const fs::path& archive, const fs::path& intoDir) override
    {
        if (extractFails)
            return std::unexpected("tar is broken");
        if (auto r = run({ "tar", "-xzf", archive.string(), "-C", intoDir.string() }); !r)
            return std::unexpected(r.error());
        return { };
    }

    std::expected<std::string, std::string> runVersion(const fs::path&) override
    {
        if (!newBinaryRuns)
            return std::unexpected("exec format error");
        return "99.0.0";
    }

    std::ostream& out() override { return outStream; }
    std::ostream& err() override { return errStream; }

private:
    static std::expected<std::string, std::string> run(const std::vector<std::string>& args)
    {
        auto r = maketex::Process(args).wait();
        if (r.exitCode != 0)
            return std::unexpected(args.front() + " failed: " + r.stderrOutput);
        return r.stdoutOutput;
    }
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

TEST(UpdateCommand, unreleasedPlatformSaysToBuildFromSource)
{
    if (releaseTarget())
        GTEST_SKIP() << "release archives exist for " << *releaseTarget();
    FakeUpdateEnv env(fs::path("maketex"));
    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("no prebuilt release exists for this platform"), std::string::npos)
        << env.errStream.str();
}

class UpdateCommandTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        root = maketex::test_utils::uniqueTempDir("maketex_update");
        fs::remove_all(root);
        installDir = root / "bin";
        exe = installDir / "maketex";
        writeFile(exe, "old binary");
        auto released = releaseTarget();
        if (!released)
            GTEST_SKIP() << "no release archives are built for " << platformName().value_or("this platform");
        target = *released;
    }

    void TearDown() override { fs::remove_all(root); }

    // A release archive for `version` holding `binaryText` as bin/maketex,
    // registered with env under the URLs runUpdateCommand fetches.
    void publishRelease(FakeUpdateEnv& env, const std::string& version, const std::string& binaryText,
        bool corruptChecksum = false, const std::string& binaryPath = "bin/maketex")
    {
        auto pkg = "maketex-" + version + "-" + target;
        auto stage = root / "stage";
        writeFile(stage / pkg / binaryPath, binaryText);
        auto archive = root / "dist" / (pkg + ".tar.gz");
        fs::create_directories(archive.parent_path());
        auto tar = maketex::Process(std::vector<std::string> { "tar", "-czf", archive.string(), "-C", stage.string(), pkg }).wait();
        ASSERT_EQ(tar.exitCode, 0) << tar.stderrOutput;
        auto hash = env.sha256(archive).value();
        if (corruptChecksum)
            hash = std::string(hash.size(), '0');
        auto sums = root / "dist" / "SHA256SUMS.txt";
        writeFile(sums, hash + "  " + pkg + ".tar.gz\n");
        auto base = "https://github.com/sean-stapleton-doyle/maketex/releases/download/v" + version;
        env.files[base + "/" + pkg + ".tar.gz"] = archive;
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
}

TEST_F(UpdateCommandTest, nonVersionTagIsRejected)
{
    FakeUpdateEnv env(exe);
    env.latestTag = "nightly";

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    EXPECT_NE(env.errStream.str().find("`nightly` is not a version"), std::string::npos);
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
        // The real download/checksum/extract tools serve an update, which
        // needs a release archive: none exists for Windows yet.
        if (!releaseTarget())
            GTEST_SKIP() << "no release archives are built for " << platformName().value_or("this platform");
        root = maketex::test_utils::uniqueTempDir("maketex_sysupdate");
        fs::remove_all(root);
        fs::create_directories(root);
    }

    void TearDown() override { fs::remove_all(root); }

    fs::path script(const std::string& name, const std::string& body)
    {
        auto path = root / name;
        writeFile(path, "#!/bin/sh\n" + body + "\n");
        fs::permissions(path, fs::perms::owner_all);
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
    EXPECT_EQ(exe->filename(), "maketex_tests");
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
    auto tar = maketex::Process(std::vector<std::string> { "tar", "-czf", (root / "a.tar.gz").string(),
                                    "-C", (root / "src").string(), "pkg" })
                   .wait();
    ASSERT_EQ(tar.exitCode, 0) << tar.stderrOutput;
    fs::create_directories(root / "out");

    ASSERT_TRUE(env->extract(root / "a.tar.gz", root / "out"));
    EXPECT_EQ(readFile(root / "out" / "pkg" / "hello.txt"), "hi");
}

TEST_F(SystemUpdateEnvTest, extractReportsACorruptArchive)
{
    writeFile(root / "bad.tar.gz", "not gzip");
    auto r = env->extract(root / "bad.tar.gz", root);
    ASSERT_FALSE(r);
    EXPECT_NE(r.error().find("tar failed"), std::string::npos) << r.error();
}

TEST_F(SystemUpdateEnvTest, runVersionReturnsTrimmedOutput)
{
    EXPECT_EQ(env->runVersion(script("ok", "echo 9.9.9")), "9.9.9");
}

TEST_F(SystemUpdateEnvTest, runVersionReportsAFailingBinary)
{
    auto r = env->runVersion(script("broken", "echo 'dyld: missing symbol' >&2; exit 4"));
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
    auto r = stoppable->runVersion(script("slow", "sleep 30"));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), "interrupted");
}

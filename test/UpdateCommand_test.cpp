#include "commands/UpdateCommand.h"

#include "CliArgs.h"

#include "maketex/Build.h"
#include "maketex/Process.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using maketex::cli::checksumFor;
using maketex::cli::IUpdateEnv;
using maketex::cli::kExitEnvironment;
using maketex::cli::kExitSuccess;
using maketex::cli::packageManagerHint;
using maketex::cli::parseReleaseVersion;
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
    for (const char* bad : { "", "v", "1.2", "1.2.3.4", "1.2.3-rc1", "latest", "v1..2", "1.-2.3" })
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
    auto target = releaseTarget();
    ASSERT_TRUE(target);
    EXPECT_TRUE(*target == "macos-arm64" || *target == "macos-x86_64"
        || *target == "linux-x86_64" || *target == "linux-arm64")
        << *target;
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
    explicit FakeUpdateEnv(fs::path exe)
        : exe(std::move(exe))
    {
    }

    fs::path exe;
    std::string latestTag = "v99.0.0";
    std::map<std::string, fs::path> files; // url -> source file
    std::vector<std::string> downloaded;
    bool newBinaryRuns = true;
    std::ostringstream outStream;
    std::ostringstream errStream;

    std::optional<fs::path> currentExecutable() override { return exe; }
    std::expected<std::string, std::string> latestReleaseTag() override { return latestTag; }

    std::expected<void, std::string> download(const std::string& url, const fs::path& dest) override
    {
        downloaded.push_back(url);
        auto it = files.find(url);
        if (it == files.end())
            return std::unexpected("404 " + url);
        fs::copy_file(it->second, dest);
        return { };
    }

    std::expected<std::string, std::string> sha256(const fs::path& file) override
    {
        auto r = run({ "sh", "-c", "sha256sum \"$1\" 2>/dev/null || shasum -a 256 \"$1\"", "sh", file.string() });
        if (!r)
            return r;
        return r->substr(0, r->find(' '));
    }

    std::expected<void, std::string> extract(const fs::path& archive, const fs::path& intoDir) override
    {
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

class UpdateCommandTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root = fs::temp_directory_path()
            / (std::string("maketex_update_") + info->name() + "_" + std::to_string(::getpid()));
        fs::remove_all(root);
        installDir = root / "bin";
        exe = installDir / "maketex";
        writeFile(exe, "old binary");
        target = *releaseTarget();
    }

    void TearDown() override { fs::remove_all(root); }

    // A release archive for `version` holding `binaryText` as bin/maketex,
    // registered with env under the URLs runUpdateCommand fetches.
    void publishRelease(FakeUpdateEnv& env, const std::string& version, const std::string& binaryText,
        bool corruptChecksum = false)
    {
        auto pkg = "maketex-" + version + "-" + target;
        auto stage = root / "stage";
        writeFile(stage / pkg / "bin" / "maketex", binaryText);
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
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_NE(env.errStream.str().find("brew upgrade maketex"), std::string::npos);
}

TEST_F(UpdateCommandTest, unwritableDirectoryFailsBeforeDownloading)
{
    if (::geteuid() == 0)
        GTEST_SKIP() << "root can write anywhere";
    FakeUpdateEnv env(exe);
    publishRelease(env, "99.0.0", "new binary");
    fs::permissions(installDir, fs::perms::owner_read | fs::perms::owner_exec);

    EXPECT_EQ(runUpdateCommand({ }, env), kExitEnvironment);
    fs::permissions(installDir, fs::perms::owner_all);
    EXPECT_TRUE(env.downloaded.empty());
    EXPECT_NE(env.errStream.str().find("sudo maketex update"), std::string::npos);
}

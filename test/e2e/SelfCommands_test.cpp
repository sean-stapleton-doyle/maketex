#include "../test_utils.h"
#include "CliRunner.h"

#include "maketex/Process.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using maketex::e2e::CliRunner;
using maketex::e2e::contains;

// Commands about maketex itself. All run offline: `update` refuses before
// any network access when it can't replace itself.
TEST(UpdateCli, unwritableInstallDirectoryFailsWithoutDownloading)
{
#ifdef _WIN32
    GTEST_SKIP() << "Windows has no read-only directories to test with";
#endif
    if (maketex::test_utils::runningAsRoot())
        GTEST_SKIP() << "root can write anywhere";
    auto dir = maketex::test_utils::uniqueTempDir("maketex_e2e_update");
    fs::create_directories(dir / "bin");
    auto exe = dir / "bin" / "maketex";
    fs::copy_file(CliRunner::binary(), exe);
    auto before = fs::file_size(exe);
    fs::permissions(dir / "bin", fs::perms::owner_read | fs::perms::owner_exec);

    auto r = maketex::Process(std::vector<std::string> { exe.string(), "update" })
                 .wait({ .timeout = std::chrono::seconds(30) });

    fs::permissions(dir / "bin", fs::perms::owner_all);
    EXPECT_EQ(r.exitCode, 3) << r.stdoutOutput << r.stderrOutput;
    EXPECT_TRUE(contains(r.stderrOutput, "is not writable")) << r.stderrOutput;
    EXPECT_TRUE(contains(r.stderrOutput, "sudo maketex update")) << r.stderrOutput;
    EXPECT_FALSE(contains(r.stdoutOutput, "Downloading")) << r.stdoutOutput;
    EXPECT_EQ(fs::file_size(exe), before);
    fs::remove_all(dir);
}

TEST(VersionCli, printsVersionAndPlatform)
{
    auto r = maketex::Process(std::vector<std::string> { CliRunner::binary().string(), "version" })
                 .wait({ .timeout = std::chrono::seconds(30) });
    EXPECT_EQ(r.exitCode, 0) << r.stderrOutput;
    EXPECT_EQ(r.stdoutOutput.rfind("maketex ", 0), 0u) << r.stdoutOutput;
    EXPECT_TRUE(contains(r.stdoutOutput, "(")) << r.stdoutOutput;

    // --version stays the bare number scripts parse.
    auto bare = maketex::Process(std::vector<std::string> { CliRunner::binary().string(), "--version" })
                    .wait({ .timeout = std::chrono::seconds(30) });
    EXPECT_EQ(bare.exitCode, 0);
    EXPECT_FALSE(contains(bare.stdoutOutput, "maketex")) << bare.stdoutOutput;
    // The first line, without the \r of Windows' text-mode stdout.
    EXPECT_TRUE(contains(r.stdoutOutput, bare.stdoutOutput.substr(0, bare.stdoutOutput.find_first_of("\r\n"))))
        << r.stdoutOutput << " vs " << bare.stdoutOutput;
}

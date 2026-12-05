#include "maketex/ReadGuard.h"
#include "maketex/RegularFile.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cstdio>
#include <unistd.h>
#endif

using maketex::ReadGuard;
using maketex::RegularFile;
namespace fs = std::filesystem;

namespace {

std::string contents(std::istream& in)
{
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

#ifndef _WIN32
// Keeps replacing link, atomically, with a symlink to each of targets in
// turn, until destroyed.
class SwappingLink {
public:
    SwappingLink(fs::path link, std::vector<fs::path> targets)
        : m_link(std::move(link))
        , m_targets(std::move(targets))
        , m_thread([this] { swap(); })
    {
    }

    SwappingLink(const SwappingLink&) = delete;
    SwappingLink& operator=(const SwappingLink&) = delete;

    ~SwappingLink()
    {
        m_stop = true;
        m_thread.join();
    }

private:
    void swap()
    {
        auto staged = m_link.string() + ".next";
        for (std::size_t i = 0; !m_stop; ++i) {
            ::unlink(staged.c_str());
            if (::symlink(m_targets[i % m_targets.size()].c_str(), staged.c_str()) == 0)
                (void)std::rename(staged.c_str(), m_link.c_str()); // a failed swap is tried again
        }
    }

    fs::path m_link;
    std::vector<fs::path> m_targets;
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
};

struct RaceOutcome {
    int read = 0; // opened, and read what the swap's allowed target holds
    int refused = 0;
    int wrong = 0; // opened, but read anything else
};

// Opens path over and over while it is being swapped.
RaceOutcome race(const fs::path& path, const ReadGuard& guard, const std::string& allowedContent)
{
    RaceOutcome outcome;
    for (int i = 0; i < 20000; ++i) {
        auto file = RegularFile::open(path, guard);
        if (!file)
            ++outcome.refused;
        else if (contents(file->stream()) == allowedContent)
            ++outcome.read;
        else
            ++outcome.wrong;
    }
    return outcome;
}
#endif

class RegularFileTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_regular_file_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        fs::create_directories(m_project);
        fs::create_directories(m_dir / "other");
        m_guard = ReadGuard({ m_project });
    }

    // Symlinks need a privilege on Windows that tests may not have.
    void linkOrSkip(const fs::path& target, const fs::path& link)
    {
        std::error_code ec;
        fs::create_symlink(target, link, ec);
        if (ec)
            GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    }

    std::string read(const fs::path& path, const ReadGuard& guard = { })
    {
        auto file = RegularFile::open(path, guard);
        EXPECT_TRUE(file.has_value()) << path << ": " << (file ? "" : file.error().message());
        return file ? contents(file->stream()) : std::string();
    }

    std::error_code refusal(const fs::path& path, const ReadGuard& guard = { })
    {
        auto file = RegularFile::open(path, guard);
        EXPECT_FALSE(file.has_value()) << path << " was opened";
        return file ? std::error_code() : file.error();
    }

    fs::path m_project;
    ReadGuard m_guard;
};

} // namespace

TEST_F(RegularFileTest, readsARegularFile)
{
    auto path = writeFile("project/main.tex", "\\documentclass{article}\n");
    EXPECT_EQ(read(path), "\\documentclass{article}\n");
    EXPECT_EQ(read(path, m_guard), "\\documentclass{article}\n");
}

TEST_F(RegularFileTest, readsAFileLargerThanItsBuffer)
{
    std::string big;
    for (int i = 0; big.size() < std::size_t { 300 } * 1024; ++i)
        big += "line " + std::to_string(i) + "\n";
    auto path = m_project / "big.log";
    std::ofstream(path, std::ios::binary) << big;
    EXPECT_EQ(read(path), big);
}

TEST_F(RegularFileTest, readsTextAndBinaryAsIfstreamDoes)
{
    auto path = m_project / "crlf.tex";
    std::ofstream(path, std::ios::binary) << "one\r\ntwo\r\n";
    std::ifstream text(path);
    std::ifstream binary(path, std::ios::binary);

    auto asText = RegularFile::open(path, { }, RegularFile::Mode::Text);
    auto asBinary = RegularFile::open(path, { }, RegularFile::Mode::Binary);
    ASSERT_TRUE(asText && asBinary);
    EXPECT_EQ(contents(asText->stream()), contents(text));
    EXPECT_EQ(contents(asBinary->stream()), contents(binary));
}

TEST_F(RegularFileTest, aMissingFileIsTheOpensOwnError)
{
    EXPECT_EQ(refusal(m_project / "missing.tex"), std::errc::no_such_file_or_directory);
}

TEST_F(RegularFileTest, aDirectoryIsRefused)
{
    EXPECT_EQ(refusal(m_project), std::errc::is_a_directory);
}

#ifndef _WIN32
TEST_F(RegularFileTest, aDeviceIsRefused)
{
    EXPECT_EQ(refusal("/dev/null"), std::errc::not_supported);
}

// Opening a FIFO with nobody writing would block; RegularFile must refuse
// it without blocking and without reading it.
TEST_F(RegularFileTest, aFifoIsRefusedWithoutBlockingOrReading)
{
    maketex::test_utils::WaitingFifo fifo(m_project / "pipe.tex", "fifo content\n");
    EXPECT_EQ(refusal(fifo.path()), std::errc::not_supported);
    EXPECT_FALSE(fifo.openedWithin(std::chrono::milliseconds(100)));
}
#endif

TEST_F(RegularFileTest, confinedAFileOutsideTheGuardIsRefused)
{
    auto outside = writeFile("other/secret.tex", "s3cret\n");
    EXPECT_EQ(refusal(outside, m_guard), std::errc::permission_denied);
    // Unconfined, the same file is read.
    EXPECT_EQ(read(outside), "s3cret\n");
}

// The check is on the file the open reached: a link inside the project
// that leads out of it is refused, whatever its own path says.
TEST_F(RegularFileTest, confinedALinkLeadingOutOfTheGuardIsRefused)
{
    auto outside = writeFile("other/secret.tex", "s3cret\n");
    linkOrSkip(outside, m_project / "chapter.tex");
    if (IsSkipped())
        return;
    EXPECT_EQ(refusal(m_project / "chapter.tex", m_guard), std::errc::permission_denied);
    EXPECT_EQ(read(m_project / "chapter.tex"), "s3cret\n");
}

TEST_F(RegularFileTest, confinedALinkStayingInsideTheGuardIsRead)
{
    auto target = writeFile("project/real.tex", "inside\n");
    linkOrSkip(target, m_project / "alias.tex");
    if (IsSkipped())
        return;
    EXPECT_EQ(read(m_project / "alias.tex", m_guard), "inside\n");
}

#ifndef _WIN32
// The checks are on what the open reached, not on the path: however a swap
// falls between checking and opening, nothing outside the guard is read.
TEST_F(RegularFileTest, aLinkSwappedDuringTheOpenNeverReadsOutsideTheGuard)
{
    auto inside = writeFile("project/real.tex", "inside\n");
    auto outside = writeFile("other/secret.tex", "s3cret\n");
    linkOrSkip(inside, m_project / "chapter.tex");
    if (IsSkipped())
        return;

    RaceOutcome outcome;
    {
        SwappingLink swapping(m_project / "chapter.tex", { inside, outside });
        outcome = race(m_project / "chapter.tex", m_guard, "inside\n");
    }

    EXPECT_EQ(outcome.wrong, 0) << "read secret.tex through a swapped link";
    // The swap did race the opens: both targets were reached.
    EXPECT_GT(outcome.read, 0);
    EXPECT_GT(outcome.refused, 0);
}

// Likewise a device swapped in after the check before the open.
TEST_F(RegularFileTest, aDeviceSwappedInDuringTheOpenIsNeverRead)
{
    auto inside = writeFile("project/real.tex", "inside\n");
    linkOrSkip(inside, m_project / "chapter.tex");
    if (IsSkipped())
        return;

    RaceOutcome outcome;
    {
        SwappingLink swapping(m_project / "chapter.tex", { inside, "/dev/null" });
        outcome = race(m_project / "chapter.tex", { }, "inside\n");
    }

    EXPECT_EQ(outcome.wrong, 0) << "read /dev/null through a swapped link";
    EXPECT_GT(outcome.read, 0);
    EXPECT_GT(outcome.refused, 0);
}
#endif

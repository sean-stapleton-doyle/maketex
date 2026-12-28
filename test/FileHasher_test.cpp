#include "maketex/Blake3Hasher.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using maketex::Blake3Hasher;
using maketex::Hash;

namespace fs = std::filesystem;

namespace {

class FileHasherTest : public ::testing::Test {
protected:
    fs::path m_dir;

    void SetUp() override
    {
        m_dir = maketex::test_utils::uniqueTempDir("maketex_hasher_test");
        fs::create_directories(m_dir);
    }

    void TearDown() override { fs::remove_all(m_dir); }

    fs::path write(const std::string& name, const std::string& content)
    {
        fs::path p = m_dir / name;
        std::ofstream(p, std::ios::binary) << content; // the exact bytes, on Windows too
        return p;
    }
};

} // namespace

TEST_F(FileHasherTest, sameContentSameHash)
{
    Blake3Hasher h;
    auto a = write("a.tex", "hello world");
    auto b = write("b.tex", "hello world");
    auto ha = h.hashFile(a);
    auto hb = h.hashFile(b);
    ASSERT_TRUE(ha.has_value());
    ASSERT_TRUE(hb.has_value());
    EXPECT_EQ(ha.value(), hb.value());
}

TEST_F(FileHasherTest, differentContentDifferentHash)
{
    Blake3Hasher h;
    auto a = write("a.tex", "hello");
    auto b = write("b.tex", "world");
    auto ha = h.hashFile(a);
    auto hb = h.hashFile(b);
    ASSERT_TRUE(ha.has_value());
    ASSERT_TRUE(hb.has_value());
    EXPECT_NE(ha.value(), hb.value());
}

TEST_F(FileHasherTest, emptyFileHasValidHash)
{
    Blake3Hasher h;
    auto p = write("empty.tex", "");
    auto result = h.hashFile(p);
    EXPECT_TRUE(result.has_value());
}

TEST_F(FileHasherTest, missingFileReturnsError)
{
    Blake3Hasher h;
    auto result = h.hashFile(m_dir / "nonexistent.tex");
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), std::errc::no_such_file_or_directory);
}

TEST_F(FileHasherTest, ignorePatternExcludesMatchingLines)
{
    Blake3Hasher h;
    std::regex creationDate { R"(^%%CreationDate: )" };

    // Two EPS files identical except for the creation date line.
    auto a = write("a.eps", "%%CreationDate: Mon Jan  1 00:00:00 2024\n%%Content\n");
    auto b = write("b.eps", "%%CreationDate: Fri Dec 31 23:59:59 2024\n%%Content\n");

    auto ha = h.hashFile(a, creationDate);
    auto hb = h.hashFile(b, creationDate);
    ASSERT_TRUE(ha.has_value());
    ASSERT_TRUE(hb.has_value());
    EXPECT_EQ(ha.value(), hb.value());
}

TEST_F(FileHasherTest, crlfFilesHashTheirBytesAndStillMatchIgnorePatterns)
{
    // Windows editors and tools write \r\n. Text mode must hash the same
    // bytes binary mode does, and `$` must still match before the \r.
    Blake3Hasher h;
    auto crlf = write("crlf.txt", "hello\r\nworld\r\n");
    auto never = h.hashFile(crlf, std::regex { "NEVER" });
    ASSERT_TRUE(never && h.hashFile(crlf));
    EXPECT_EQ(never.value(), h.hashFile(crlf).value());

    auto stamped = write("stamped.txt", "% CreationDate: 1\r\nbody\r\n");
    auto restamped = write("restamped.txt", "% CreationDate: 2\r\nbody\r\n");
    std::regex stamp { R"(^% CreationDate:.*$)" };
    EXPECT_EQ(h.hashFile(stamped, stamp).value(), h.hashFile(restamped, stamp).value());
}

TEST_F(FileHasherTest, textModeMatchesBinaryWhenNoLinesIgnored)
{
    // When the ignore pattern matches nothing, text-mode hashing must produce
    // the same digest as binary mode — for files with AND without a trailing
    // newline. Previously the text-mode loop unconditionally appended "\n"
    // after every getline, so files without a trailing newline diverged.
    Blake3Hasher h;
    std::regex never { R"(NEVER_MATCHES_ANYTHING)" };

    auto withNewline = write("a.txt", "hello\nworld\n");
    auto withoutNewline = write("b.txt", "hello\nworld");

    auto bin1 = h.hashFile(withNewline);
    auto txt1 = h.hashFile(withNewline, never);
    auto bin2 = h.hashFile(withoutNewline);
    auto txt2 = h.hashFile(withoutNewline, never);
    ASSERT_TRUE(bin1.has_value() && txt1.has_value() && bin2.has_value() && txt2.has_value());

    EXPECT_EQ(bin1.value(), txt1.value());
    EXPECT_EQ(bin2.value(), txt2.value());
}

TEST_F(FileHasherTest, textModeNoTrailingNewline_differsFromTrailingNewline)
{
    Blake3Hasher h;
    std::regex never { R"(NEVER_MATCHES_ANYTHING)" };

    auto a = write("a.txt", "hello");
    auto b = write("b.txt", "hello\n");

    auto ha = h.hashFile(a, never);
    auto hb = h.hashFile(b, never);
    ASSERT_TRUE(ha.has_value() && hb.has_value());
    EXPECT_NE(ha.value(), hb.value());
}

TEST_F(FileHasherTest, ignorePatternDistinguishesNonMatchingDifferences)
{
    Blake3Hasher h;
    std::regex creationDate { R"(^%%CreationDate: )" };

    auto a = write("a.eps", "%%CreationDate: Mon Jan 1 2024\n%%Content A\n");
    auto b = write("b.eps", "%%CreationDate: Mon Jan 1 2024\n%%Content B\n");

    auto ha = h.hashFile(a, creationDate);
    auto hb = h.hashFile(b, creationDate);
    ASSERT_TRUE(ha.has_value());
    ASSERT_TRUE(hb.has_value());
    EXPECT_NE(ha.value(), hb.value());
}

#ifdef __linux__
TEST(Blake3HasherTest, aReadErrorIsNotTheEndOfTheFile)
{
    // A regular file whose first page cannot be read.
    const maketex::Blake3Hasher hasher;
    EXPECT_FALSE(hasher.hashFile("/proc/self/mem").has_value());
    EXPECT_FALSE(hasher.hashFile("/proc/self/mem", std::regex("x")).has_value());
}
#endif

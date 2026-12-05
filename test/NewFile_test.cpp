#include "maketex/NewFile.h"
#include "maketex/ReadGuard.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

using maketex::NewFile;
using maketex::ReadGuard;
namespace fs = std::filesystem;

namespace {

class NewFileTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_new_file_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        m_other = m_dir / "other";
        fs::create_directories(m_project);
        fs::create_directories(m_other);
        m_guard = ReadGuard({ m_project });
    }

    // Symlinks need a privilege on Windows that tests may not have.
    void linkOrSkip(const fs::path& target, const fs::path& link)
    {
        std::error_code ec;
        if (fs::is_directory(target))
            fs::create_directory_symlink(target, link, ec);
        else
            fs::create_symlink(target, link, ec);
        if (ec)
            GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    }

    static std::string slurp(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }

    static std::error_code write(const fs::path& path, const std::string& content,
        const ReadGuard& guard = { }, NewFile::IfExists ifExists = NewFile::IfExists::Replace)
    {
        auto file = NewFile::create(path, guard, ifExists);
        if (!file)
            return file.error();
        file->stream() << content;
        return file->close();
    }

    fs::path m_project;
    fs::path m_other;
    ReadGuard m_guard;
};

} // namespace

TEST_F(NewFileTest, writesANewFile)
{
    EXPECT_FALSE(write(m_project / "a.txt", "hello\r\n"));
    // Binary on every platform.
    EXPECT_EQ(slurp(m_project / "a.txt"), "hello\r\n");
}

TEST_F(NewFileTest, replacingReplacesAFileThere)
{
    writeBinaryFile("project/a.txt", "old\n");
    EXPECT_FALSE(write(m_project / "a.txt", "new\n"));
    EXPECT_EQ(slurp(m_project / "a.txt"), "new\n");
}

TEST_F(NewFileTest, replacingRemovesALinkThereNotWhatItLeadsTo)
{
    auto secret = writeBinaryFile("other/secret.txt", "s3cret\n");
    linkOrSkip(secret, m_project / "a.txt");
    if (IsSkipped())
        return;
    // The control: until now, the name leads to the outside file.
    ASSERT_EQ(slurp(m_project / "a.txt"), "s3cret\n");

    EXPECT_FALSE(write(m_project / "a.txt", "mine\n"));

    EXPECT_EQ(slurp(secret), "s3cret\n");
    EXPECT_FALSE(fs::is_symlink(m_project / "a.txt"));
    EXPECT_EQ(slurp(m_project / "a.txt"), "mine\n");
}

TEST_F(NewFileTest, keepingLeavesAFileThereAlone)
{
    writeBinaryFile("project/.gitignore", "the user's own\n");
    EXPECT_EQ(write(m_project / ".gitignore", "*\n", { }, NewFile::IfExists::Keep), std::errc::file_exists);
    EXPECT_EQ(slurp(m_project / ".gitignore"), "the user's own\n");
}

TEST_F(NewFileTest, keepingNeverMakesWhatADanglingLinkLeadsTo)
{
    auto planted = m_other / "planted.txt";
    linkOrSkip(planted, m_project / ".gitignore");
    if (IsSkipped())
        return;
    EXPECT_EQ(write(m_project / ".gitignore", "*\n", { }, NewFile::IfExists::Keep), std::errc::file_exists);
    EXPECT_FALSE(fs::exists(planted));
}

TEST_F(NewFileTest, aDirectoryThereIsNotRemoved)
{
    fs::create_directories(m_project / "sub" / "inner");
    EXPECT_TRUE(write(m_project / "sub", "x"));
    EXPECT_TRUE(fs::is_directory(m_project / "sub" / "inner"));
}

TEST_F(NewFileTest, confinedADirectoryOutsideTheGuardIsRefused)
{
    EXPECT_EQ(write(m_other / "x.txt", "x", m_guard), std::errc::permission_denied);
    EXPECT_FALSE(fs::exists(m_other / "x.txt"));
    // The control: unconfined, it is made there.
    EXPECT_FALSE(write(m_other / "x.txt", "x"));
    EXPECT_TRUE(fs::exists(m_other / "x.txt"));
}

TEST_F(NewFileTest, confinedALinkedDirectoryLeadingOutIsRefused)
{
    linkOrSkip(m_other, m_project / "out");
    if (IsSkipped())
        return;
    EXPECT_EQ(write(m_project / "out" / "x.txt", "x", m_guard), std::errc::permission_denied);
    EXPECT_FALSE(fs::exists(m_other / "x.txt"));
    EXPECT_FALSE(write(m_project / "out" / "x.txt", "x"));
    EXPECT_TRUE(fs::exists(m_other / "x.txt"));
}

TEST_F(NewFileTest, renamingReplacesALinkAtTheNewNameNotWhatItLeadsTo)
{
    auto secret = writeBinaryFile("other/secret.txt", "s3cret\n");
    linkOrSkip(secret, m_project / "main.pdf");
    if (IsSkipped())
        return;
    auto file = NewFile::create(m_project / "main.pdf.tmp");
    ASSERT_TRUE(file.has_value());
    file->stream() << "%PDF-1.5\n";

    EXPECT_FALSE(file->renameTo("main.pdf"));

    EXPECT_EQ(slurp(secret), "s3cret\n");
    EXPECT_FALSE(fs::is_symlink(m_project / "main.pdf"));
    EXPECT_EQ(slurp(m_project / "main.pdf"), "%PDF-1.5\n");
    EXPECT_FALSE(fs::exists(m_project / "main.pdf.tmp"));
}

TEST_F(NewFileTest, aFailedRenameRemovesTheFile)
{
    // A directory, not empty, cannot be renamed over.
    fs::create_directories(m_project / "main.pdf" / "inner");
    auto file = NewFile::create(m_project / "main.pdf.tmp");
    ASSERT_TRUE(file.has_value());
    file->stream() << "x";

    EXPECT_TRUE(file->renameTo("main.pdf"));

    EXPECT_FALSE(fs::exists(m_project / "main.pdf.tmp"));
    EXPECT_TRUE(fs::is_directory(m_project / "main.pdf" / "inner"));
}

#ifndef _WIN32
// The directory is checked as opened, and the file made in that directory:
// however a swap falls, nothing is made outside the guard.
TEST_F(NewFileTest, aDirectorySwappedDuringTheCreateNeverReceivesAFileOutsideTheGuard)
{
    fs::create_directories(m_project / "real-out");
    linkOrSkip(m_project / "real-out", m_project / "out");
    if (IsSkipped())
        return;

    int made = 0;
    int refused = 0;
    {
        maketex::test_utils::SwappingLink swapping(m_project / "out", { m_project / "real-out", m_other });
        for (int i = 0; i < 5000; ++i) {
            if (NewFile::create(m_project / "out" / ("f" + std::to_string(i)), m_guard))
                ++made;
            else
                ++refused;
        }
    }

    EXPECT_TRUE(fs::is_empty(m_other)) << "a file was made outside the project";
    // The swap did race the creates: both directories were reached.
    EXPECT_GT(made, 0);
    EXPECT_GT(refused, 0);
}
#endif

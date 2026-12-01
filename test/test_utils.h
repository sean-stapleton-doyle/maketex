#pragma once

#include "maketex/IFileHasher.h"
#include "maketex/PathList.h"
#include "maketex/StateDatabase.h"

#include <gtest/gtest.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h> // _getpid
#include <stdlib.h> // _putenv_s
#else
#include <unistd.h>
#endif

namespace maketex::test_utils {

namespace fs = std::filesystem;

inline std::unique_ptr<SQLite::Database> makeMemoryDb()
{
    return std::make_unique<SQLite::Database>(
        ":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
}

// IFileHasher fake: returns a preset hash and counts invocations.
class MockHasher : public IFileHasher {
public:
    std::expected<Hash, std::error_code> hashFile(
        const fs::path&, const std::optional<std::regex>&) const override
    {
        std::lock_guard lock(m_mutex);
        ++m_callCount;
        return returnHash;
    }

    Hash hashBytes(std::string_view) const override { return returnHash; }

    int callCount() const
    {
        std::lock_guard lock(m_mutex);
        return m_callCount;
    }

    Hash returnHash { };

private:
    mutable std::mutex m_mutex;
    mutable int m_callCount = 0;
};

// Process-environment and identity helpers that read the same on POSIX and
// Windows.
using maketex::kPathListSeparator;
#ifdef _WIN32
inline int processId() { return ::_getpid(); }
inline void setEnv(const char* name, const std::string& value) { ::_putenv_s(name, value.c_str()); }
inline void unsetEnv(const char* name) { ::_putenv_s(name, ""); }
// Windows administrators are still bound by ACLs; nothing can write anywhere.
inline bool runningAsRoot() { return false; }
#else
inline int processId() { return static_cast<int>(::getpid()); }
inline void setEnv(const char* name, const std::string& value) { ::setenv(name, value.c_str(), 1); }
inline void unsetEnv(const char* name) { ::unsetenv(name); }
inline bool runningAsRoot() { return ::geteuid() == 0; }
#endif

// An absolute path written POSIX-style: "/usr/x" as is, and "C:/usr/x" on
// Windows, where a path without a drive is not absolute (and where TeX
// records C:/... paths in .fls files).
inline std::string absolutePath(std::string_view posix)
{
#ifdef _WIN32
    return "C:" + std::string(posix);
#else
    return std::string(posix);
#endif
}

#ifdef MAKETEX_PROCESS_CHILD
// argv running test/support/process_child (the unit tests' stand-in for
// /bin/sh, echo and friends, the same on every platform).
inline std::vector<std::string> processChild(std::vector<std::string> args)
{
    args.insert(args.begin(), MAKETEX_PROCESS_CHILD);
    return args;
}
#endif

// A temp path unique to the running test: ctest runs every discovered test
// in its own process, in parallel under -j, so a per-fixture name would let
// one test's TearDown delete a sibling's files mid-run.
inline fs::path uniqueTempDir(const std::string& stem)
{
    std::string name = stem;
    if (const auto* info = ::testing::UnitTest::GetInstance()->current_test_info()) {
        name += '-';
        name += info->test_suite_name();
        name += '.';
        name += info->name();
    }
    name += '-' + std::to_string(processId());
    return fs::temp_directory_path() / name;
}

// uniqueTempDir(stem), created now and removed on scope exit. Declare it
// before anything that keeps files in it open: Windows cannot delete an
// open file, so the directory must outlive them.
// Sets (or, with nullopt, unsets) an environment variable for one scope,
// restoring what was there before.
class ScopedEnv {
public:
    ScopedEnv(const char* name, std::optional<std::string> value)
        : m_name(name)
    {
        if (const char* old = std::getenv(name))
            m_saved = old;
        if (value)
            setEnv(name, *value);
        else
            unsetEnv(name);
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ~ScopedEnv()
    {
        if (m_saved)
            setEnv(m_name, *m_saved);
        else
            unsetEnv(m_name);
    }

private:
    const char* m_name;
    std::optional<std::string> m_saved;
};

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& stem)
        : m_path(uniqueTempDir(stem))
    {
        fs::remove_all(m_path);
        fs::create_directories(m_path);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ~ScopedTempDir()
    {
        std::error_code ec;
        fs::remove_all(m_path, ec);
    }
    const fs::path& path() const { return m_path; }

private:
    fs::path m_path;
};

// GoogleTest fixture base providing a per-test temp directory under
// std::filesystem::temp_directory_path(), named from dirName() plus the
// running test. Subclasses implement dirName() to pick a stem.
class TempDirFixture : public ::testing::Test {
protected:
    fs::path m_dir;

    virtual const char* dirName() const = 0;

    void SetUp() override
    {
        m_dir = uniqueTempDir(dirName());
        fs::create_directories(m_dir);
    }

    void TearDown() override { fs::remove_all(m_dir); }

    fs::path writeFile(const std::string& name, const std::string& content) const
    {
        fs::path p = m_dir / name;
        p.make_preferred(); // "sub/x" -> sub\x on Windows, as maketex prints it
        std::ofstream(p) << content;
        return p;
    }
};

} // namespace maketex::test_utils

#pragma once

#include "maketex/IFileHasher.h"
#include "maketex/PathList.h"
#include "maketex/StateDatabase.h"

#include <gtest/gtest.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h> // _getpid
#include <stdlib.h> // _putenv_s
#else
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace maketex::test_utils {

namespace fs = std::filesystem;

inline std::unique_ptr<SQLite::Database> makeMemoryDb()
{
    return std::make_unique<SQLite::Database>(
        ":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
}

// IFileHasher fake: returns a preset hash and records what it was asked
// to hash.
class MockHasher : public IFileHasher {
public:
    std::expected<Hash, std::error_code> hashFile(
        const fs::path& path, const std::optional<std::regex>&) const override
    {
        std::lock_guard lock(m_mutex);
        ++m_callCount;
        m_hashedPaths.push_back(path);
        return returnHash;
    }

    Hash hashBytes(std::string_view) const override { return returnHash; }

    int callCount() const
    {
        std::lock_guard lock(m_mutex);
        return m_callCount;
    }

    std::vector<fs::path> hashedPaths() const
    {
        std::lock_guard lock(m_mutex);
        return m_hashedPaths;
    }

    Hash returnHash { };

private:
    mutable std::mutex m_mutex;
    mutable int m_callCount = 0;
    mutable std::vector<fs::path> m_hashedPaths;
};

#ifndef _WIN32
// A FIFO with a writer waiting on its other end, for checking that code
// never opens one. Opening it for reading lets the writer through: it
// writes content and closes, so a reader that should have refused sees
// content (and opened() is true) instead of blocking the test forever.
// The destructor releases a writer nobody read from.
class WaitingFifo {
public:
    WaitingFifo(fs::path path, std::string content)
        : m_path(std::move(path))
    {
        if (::mkfifo(m_path.c_str(), 0600) != 0)
            throw std::system_error(errno, std::generic_category(), "mkfifo");
        m_writer = std::thread([this, content = std::move(content)] {
            // A reader that opened and closed again leaves nobody to write
            // to: the write fails with EPIPE instead of killing the tests.
            // Linux signals the writing thread, macOS the whole process.
            sigset_t pipeSignal;
            sigemptyset(&pipeSignal);
            sigaddset(&pipeSignal, SIGPIPE);
            pthread_sigmask(SIG_BLOCK, &pipeSignal, nullptr);
            m_waiting = true;
            int fd = ::open(m_path.c_str(), O_WRONLY | O_CLOEXEC); // until a reader opens
            if (fd < 0)
                return;
#ifdef F_SETNOSIGPIPE
            ::fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
            if (!m_releasing)
                m_opened = true;
            (void)::write(fd, content.data(), content.size());
            ::close(fd);
        });
        // Not before the writer waits in open(): a reader that opened before
        // it got there would release nothing.
        while (!m_waiting)
            std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    WaitingFifo(const WaitingFifo&) = delete;
    WaitingFifo& operator=(const WaitingFifo&) = delete;

    ~WaitingFifo()
    {
        m_releasing = true;
        int fd = ::open(m_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        m_writer.join(); // before closing: the writer may still be writing
        if (fd >= 0)
            ::close(fd);
    }

    const fs::path& path() const { return m_path; }
    bool opened() const { return m_opened; }
    // Whether a reader opened it within timeout. A reader that opens and
    // closes again at once still releases the writer, on Linux and macOS
    // alike, but the writer notices only once it is scheduled.
    bool openedWithin(std::chrono::milliseconds timeout) const
    {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!m_opened && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return m_opened;
    }

private:
    fs::path m_path;
    std::atomic<bool> m_opened { false };
    std::atomic<bool> m_releasing { false };
    std::atomic<bool> m_waiting { false };
    std::thread m_writer;
};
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
#endif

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
// The process's umask: setting it is the only way to read it.
inline std::filesystem::perms currentUmask()
{
    mode_t mask = ::umask(0);
    ::umask(mask);
    return static_cast<std::filesystem::perms>(mask);
}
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

    // As given on every platform: "\n" is not written as "\r\n".
    fs::path writeBinaryFile(const std::string& name, const std::string& content) const
    {
        fs::path p = m_dir / name;
        p.make_preferred();
        std::ofstream(p, std::ios::binary) << content;
        return p;
    }

    // Symlinks need a privilege on Windows that tests may not have: skips
    // the test then, so a caller checks IsSkipped() after it.
    void linkOrSkip(const fs::path& target, const fs::path& link) const
    {
        std::error_code ec;
        if (fs::is_directory(target))
            fs::create_directory_symlink(target, link, ec);
        else
            fs::create_symlink(target, link, ec);
        if (ec)
            GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    }

    // The file's bytes, as they are on disk.
    static std::string slurp(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }
};

} // namespace maketex::test_utils

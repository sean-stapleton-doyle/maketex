#pragma once

#include "../test_utils.h"
#include "CliRunner.h"
#include "FixtureHarness.h"

#include "maketex/PathList.h"
#include "maketex/Process.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace maketex::e2e {

// Base fixture: a sandbox directory, a CliRunner isolated in it, and a skip
// when the engine the tests use isn't installed.
class E2eTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (!integration::hasProgram("pdflatex"))
            GTEST_SKIP() << "not installed: pdflatex";
        m_sandbox = test_utils::uniqueTempDir("maketex_e2e");
        std::filesystem::create_directories(m_sandbox);
        m_sandbox = std::filesystem::canonical(m_sandbox);
        m_cli = std::make_unique<CliRunner>(m_sandbox / "env");
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(m_sandbox, ec);
    }

    // A directory of the sandbox holding the given files.
    std::filesystem::path project(const std::string& name) const
    {
        auto dir = m_sandbox / name;
        std::filesystem::create_directories(dir);
        return dir;
    }

    static void write(const std::filesystem::path& file, const std::string& content)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary | std::ios::trunc) << content;
    }

    static constexpr const char* kHello
        = "\\documentclass{article}\n\\begin{document}\nHello.\n\\end{document}\n";

    std::filesystem::path m_sandbox;
    std::unique_ptr<CliRunner> m_cli;
};

// Ends maketex itself, not the processes it started, the way something
// outside it would: SIGTERM on POSIX (a supervisor or editor plugin), a
// forced termination on Windows (Task Manager's End task), which maketex
// cannot intercept at all.
inline void stopMaketexAlone(maketex::Process& process)
{
#ifdef _WIN32
    auto pid = std::to_string(process.id());
    maketex::Process(std::vector<std::string> { "taskkill", "/F", "/PID", pid }).wait();
#else
    process.kill();
#endif
}

// The exit status stopMaketexAlone leaves: 128+SIGTERM from maketex's own
// handler on POSIX; 1, set by taskkill, on Windows.
inline int stoppedExitCode()
{
#ifdef _WIN32
    return 1;
#else
    return 128 + 15; // SIGTERM
#endif
}

// Whether any TeX engine process mentions dir on its command line.
inline bool engineRunningIn(const std::filesystem::path& dir)
{
#ifdef _WIN32
    auto query = "@(Get-CimInstance Win32_Process | Where-Object { $_.Name -like '*latex*' -and "
                 "$_.CommandLine -like '*"
        + dir.string() + "*' }).Count";
    auto r = maketex::Process(std::vector<std::string> { "powershell", "-NoProfile", "-Command", query }).wait();
    return r.stdoutOutput.find_first_not_of("0\r\n") != std::string::npos;
#else
    auto r = maketex::Process(std::vector<std::string> { "pgrep", "-f", "latex.*" + dir.string() }).wait();
    return r.exitCode == 0;
#endif
}

// The `--usermode` branch of a fake tlmgr's `case "$1"`: it keeps a package
// database as tlmgr does, and like tlmgr refuses a package that cannot live
// outside the TeX installation (here, maketexsystempkg) yet exits 0.
inline std::string fakeUserModeTlmgr()
{
    return "  --usermode) tree=$3; shift 3; db=$tree/tlpkg/texlive.tlpdb\n"
           "    case \"$1\" in\n"
           "      init-usertree) mkdir -p \"$tree/tlpkg\"; echo 'name 00texlive.installation' > \"$db\" ;;\n"
           "      install) shift; for p in \"$@\"; do\n"
           "        if [ \"$p\" = maketexsystempkg ]; then\n"
           "          echo \"tlmgr: package $p is not relocatable, cannot install it in user mode!\"\n"
           "        else\n"
           "          mkdir -p \"$tree/tex/latex/$p\"; echo \"name $p\" >> \"$db\"\n"
           "          printf '\\\\ProvidesPackage{%s}\\n' \"$p\" > \"$tree/tex/latex/$p/$p.sty\"\n"
           "        fi; done ;;\n"
           "    esac ;;\n";
}

// A search-path list holding only dir: kpathsea adds the default path
// after the trailing separator.
inline std::string searchPathWith(const std::filesystem::path& dir)
{
    return dir.string() + maketex::kPathListSeparator;
}

} // namespace maketex::e2e

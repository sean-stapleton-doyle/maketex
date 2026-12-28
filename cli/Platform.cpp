#include "Platform.h"

#include <cstdlib>
#include <format>
#include <fstream>
#include <string_view>

#ifdef _WIN32
#include <io.h> // _isatty
#include <process.h> // _getpid
#include <stdio.h> // _fileno
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace maketex::cli {

#ifdef _WIN32

bool stdinIsTerminal() { return ::_isatty(::_fileno(stdin)) != 0; }
bool stdoutIsTerminal() { return ::_isatty(::_fileno(stdout)) != 0; }
bool stderrIsTerminal() { return ::_isatty(::_fileno(stderr)) != 0; }

bool isWritableDirectory(const fs::path& dir)
{
    auto probe = dir / std::format(".maketex-write-test-{}", processId());
    bool writable = std::ofstream(probe).good();
    std::error_code ec;
    fs::remove(probe, ec);
    return writable;
}

int processId() { return ::_getpid(); }

#else

bool stdinIsTerminal() { return ::isatty(STDIN_FILENO) == 1; }
bool stdoutIsTerminal() { return ::isatty(STDOUT_FILENO) == 1; }
bool stderrIsTerminal() { return ::isatty(STDERR_FILENO) == 1; }

bool isWritableDirectory(const fs::path& dir)
{
    return ::access(dir.c_str(), W_OK) == 0;
}

int processId() { return static_cast<int>(::getpid()); }

#endif

namespace {
    fs::path fromEnv(const char* name)
    {
        const char* value = std::getenv(name);
        return value && *value ? fs::path(value) : fs::path { };
    }
}

bool colorUnwanted()
{
    const char* term = std::getenv("TERM");
    return std::getenv("NO_COLOR") != nullptr
        || (term && std::string_view(term) == "dumb");
}

fs::path homeDirectory()
{
    auto home = fromEnv("HOME");
#ifdef _WIN32
    if (home.empty())
        home = fromEnv("USERPROFILE");
#endif
    return home;
}

} // namespace maketex::cli

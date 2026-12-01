// Windows implementation of maketex::Process.
//
// Not written yet: every spawn throws, so the rest of maketex can build and
// its other platform gaps show up. The real version needs CreateProcessW
// with pipes for stdout/stderr, NUL for stdin, a Job Object so children
// die with the build, and argv quoting for the Windows command line.

#include "maketex/Process.h"

#include <stdexcept>
#include <system_error>

namespace maketex {

struct Process::Impl { };

Process::Process(std::span<const std::string> argv,
    const std::filesystem::path& /*workingDir*/,
    std::span<const std::pair<std::string, std::string>> /*extraEnv*/)
{
    if (argv.empty())
        throw std::invalid_argument("Process: argv must not be empty");
    throw std::system_error(std::make_error_code(std::errc::function_not_supported),
        "running " + argv.front() + ": maketex cannot start processes on Windows yet");
}

Process::Process(Process&&) noexcept = default;
Process& Process::operator=(Process&&) noexcept = default;
Process::~Process() = default;

ProcessResult Process::wait(const WaitLimits& /*limits*/)
{
    throw std::system_error(std::make_error_code(std::errc::function_not_supported),
        "maketex cannot start processes on Windows yet");
}

void Process::kill() noexcept { }

} // namespace maketex

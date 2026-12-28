#include "maketex/ProcessRunner.h"

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdint>
#include <format>
#include <string_view>

namespace maketex {

namespace {

    struct EndName {
        std::uint32_t code;
        std::string_view text;
    };

    constexpr auto kSignals = std::to_array<EndName>({
        { SIGSEGV, "crashed (segmentation fault)" },
        { SIGABRT, "crashed (it aborted)" },
        { SIGFPE, "crashed (arithmetic error)" },
        { SIGILL, "crashed (illegal instruction)" },
#ifdef SIGBUS
        { SIGBUS, "crashed (bus error)" },
#endif
#ifdef SIGKILL
        { SIGKILL, "was killed (signal 9, possibly because memory ran out)" },
#endif
    });

    // The NTSTATUS values a crashed Windows program exits with.
    constexpr auto kCrashCodes = std::to_array<EndName>({
        { 0xC0000005U, "access violation" },
        { 0xC0000017U, "out of memory" },
        { 0xC000001DU, "illegal instruction" },
        { 0xC0000094U, "division by zero" },
        { 0xC00000FDU, "stack overflow" },
        { 0xC0000135U, "a DLL it needs was not found" },
        { 0xC0000374U, "heap corruption" },
        { 0xC0000409U, "it aborted" },
    });

    // NTSTATUS values of severity "error"; no POSIX exit code is that large.
    bool isCrashCode(int exitCode)
    {
        return static_cast<std::uint32_t>(exitCode) >> 28U == 0xCU;
    }

} // namespace

bool endedAbnormally(int exitCode, std::optional<int> termSignal)
{
    return termSignal.has_value() || isCrashCode(exitCode);
}

std::string describeExit(int exitCode, std::optional<int> termSignal)
{
    if (termSignal) {
        const auto known = std::ranges::find(kSignals, static_cast<std::uint32_t>(*termSignal), &EndName::code);
        return known != kSignals.end() ? std::string(known->text)
                                       : std::format("was stopped by signal {}", *termSignal);
    }
    if (isCrashCode(exitCode)) {
        const auto code = static_cast<std::uint32_t>(exitCode);
        const auto known = std::ranges::find(kCrashCodes, code, &EndName::code);
        return known != kCrashCodes.end() ? std::format("crashed ({}, 0x{:X})", known->text, code)
                                          : std::format("crashed (0x{:X})", code);
    }
    return std::format("exited with code {}", exitCode);
}

ProcessResult runSystemProcess(const ProcessLaunchSpec& spec)
{
    return Process(spec.argv, spec.workingDir, spec.extraEnv, spec.inheritEnvironment)
        .wait(spec.limits);
}

} // namespace maketex

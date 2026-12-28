#include "Tlmgr.h"

#include "CtanMirror.h"
#include "TerminalText.h"

#include "maketex/Process.h"
#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <regex>
#include <system_error>
#include <utility>

namespace maketex::cli {

namespace {

    std::string lowered(std::string_view text)
    {
        std::string out(text);
        std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    }

    // The line of output that says what went wrong: the first that reads
    // like an error, else the last one.
    std::string tellingLine(std::string_view output)
    {
        static constexpr std::array<std::string_view, 9> kSigns {
            "cannot", "can't", "could not", "unable", "not present", "denied", "not writable", "error", "fail"
        };
        std::string last;
        for (const auto& line : diagnostics::splitLines(output)) {
            const auto start = line.find_first_not_of(" \t");
            if (start == std::string::npos)
                continue;
            last = line.substr(start);
            const auto text = lowered(last);
            // "An error has occurred. See above messages. Exiting."
            const bool pointsElsewhere = text.contains("see above");
            if (!pointsElsewhere && std::ranges::any_of(kSigns, [&](std::string_view sign) { return text.contains(sign); }))
                return last;
        }
        return last;
    }

    // tlmgr has three ways to refuse a repository made for another year.
    bool readReleases(const std::string& output, TlmgrFailure& failure)
    {
        static const std::regex kOlder(
            R"(Local TeX Live \((\d{4})\) is older than remote repository \((\d{4})\))");
        static const std::regex kOutOfRange(
            R"(\(\d{4}--(\d{4})\)\s+do not include the version of the local installation\s+\((\d{4})\))");
        static const std::regex kIncompatible(R"(local:\s*(\d{4})\s+repository:\s*(\d{4}))");
        std::smatch match;
        if (std::regex_search(output, match, kOlder) || std::regex_search(output, match, kIncompatible)) {
            failure.localYear = std::stoi(match[1]);
            failure.repositoryYear = std::stoi(match[2]);
            return true;
        }
        if (std::regex_search(output, match, kOutOfRange)) {
            failure.localYear = std::stoi(match[2]);
            failure.repositoryYear = std::stoi(match[1]);
            return true;
        }
        return false;
    }

    std::string duration(std::chrono::milliseconds time)
    {
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time).count();
        if (seconds >= 60 && seconds % 60 == 0)
            return std::format("{} minute{}", seconds / 60, seconds == 60 ? "" : "s");
        return std::format("{} second{}", seconds, seconds == 1 ? "" : "s");
    }

} // namespace

TlmgrFailure tlmgrFailure(std::string_view output)
{
    using Kind = TlmgrFailure::Kind;
    TlmgrFailure failure { .output = terminalSafe(output) };
    if (readReleases(failure.output, failure)) {
        failure.kind = Kind::OtherRelease;
        failure.detail = std::format("this TeX Live ({}) is {} than its package repository ({})", failure.localYear,
            failure.localYear < failure.repositoryYear ? "older" : "newer", failure.repositoryYear);
        return failure;
    }
    // What tlmgr says when it cannot download the repository's database.
    if (std::ranges::any_of(std::array { "Cannot load TeX Live database from", "could not get texlive.tlpdb from",
                                "Unable to download the checksum of the remote" },
            [&](std::string_view sign) { return output.contains(sign); })) {
        failure.kind = Kind::Unreachable;
        failure.detail = "tlmgr could not reach the package repository";
        return failure;
    }
    failure.detail = tellingLine(failure.output);
    if (failure.detail.empty())
        failure.detail = "tlmgr failed without saying why";
    return failure;
}

Tlmgr::Tlmgr(std::stop_token stop)
    : m_stop(std::move(stop))
{
}

Tlmgr::Tlmgr(const std::filesystem::path& tree, std::vector<std::pair<std::string, std::string>> env,
    std::stop_token stop)
    : m_mode { "--usermode", "--usertree", tree.generic_string() }
    , m_env(std::move(env))
    , m_stop(std::move(stop))
{
}

std::vector<std::string> Tlmgr::arguments(const std::vector<std::string>& args) const
{
    auto all = m_mode;
    const auto repository = repositoryArguments(/*forUserTree=*/!m_mode.empty(), m_stop);
    all.insert(all.end(), repository.begin(), repository.end());
    all.insert(all.end(), args.begin(), args.end());
    return all;
}

std::expected<std::string, TlmgrFailure> Tlmgr::run(const std::vector<std::string>& args,
    std::chrono::milliseconds timeout) const
{
    return launch(arguments(args), timeout);
}

std::expected<std::string, TlmgrFailure> Tlmgr::initializeTree() const
{
    auto args = m_mode;
    args.emplace_back("init-usertree");
    return launch(std::move(args), kInstallTimeout);
}

std::expected<std::string, TlmgrFailure> Tlmgr::launch(std::vector<std::string> args,
    std::chrono::milliseconds timeout) const
{
    using Kind = TlmgrFailure::Kind;
    if (m_stop.stop_requested())
        return std::unexpected(TlmgrFailure { .kind = Kind::Stopped, .detail = "stopped before tlmgr ran" });
    args.insert(args.begin(), "tlmgr");
    try {
        auto r = Process(args, { }, m_env).wait({ .timeout = timeout, .stop = m_stop });
        if (r.exitCode == 0)
            return std::move(r.stdoutOutput);
        const auto output = r.stdoutOutput + r.stderrOutput;
        if (r.cancelled)
            return std::unexpected(TlmgrFailure { .kind = Kind::Stopped,
                .detail = "tlmgr was stopped before it finished",
                .output = terminalSafe(output),
                .interrupted = true });
        if (r.timedOut)
            return std::unexpected(TlmgrFailure { .kind = Kind::TimedOut,
                .detail = std::format("tlmgr did not finish within {}, so maketex stopped it", duration(timeout)),
                .output = terminalSafe(output),
                .interrupted = true });
        return std::unexpected(tlmgrFailure(output));
    } catch (const std::system_error& e) {
        return std::unexpected(TlmgrFailure { .kind = Kind::CannotRun,
            .detail = std::format("cannot run tlmgr: {}", terminalSafe(e.what())) });
    }
}

void logFailure(const TlmgrFailure& failure, std::ostream& log)
{
    log << failure.output;
    if (failure.output.empty() && !failure.detail.empty())
        log << "maketex: " << failure.detail << "\n";
}

std::string lastLines(std::string_view output)
{
    constexpr int kLines = 20;
    while (output.ends_with('\n'))
        output.remove_suffix(1);
    auto start = output.size();
    for (int line = 0; line < kLines && start != std::string_view::npos && start > 0; ++line)
        start = output.rfind('\n', start - 1);
    return std::string(start == std::string_view::npos || start == 0 ? output : output.substr(start + 1));
}

} // namespace maketex::cli

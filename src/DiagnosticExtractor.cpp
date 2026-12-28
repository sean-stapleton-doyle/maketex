#include "maketex/DiagnosticExtractor.h"

#include "maketex/InvokerKind.h"
#include "maketex/Process.h"
#include "maketex/diagnostics/LatexErrors.h"
#include "maketex/diagnostics/LatexWarnings.h"
#include "maketex/diagnostics/SourceResolver.h"
#include "maketex/diagnostics/ToolOutput.h"

#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace maketex::diagnostics {

namespace {

    // For messages when the run did not record its argv[0].
    std::string_view toolName(InvokerKind kind)
    {
        switch (kind) {
        case InvokerKind::Xdvipdfmx:
            return "xdvipdfmx";
        case InvokerKind::Bibtex:
            return "bibtex";
        case InvokerKind::Biber:
            return "biber";
        case InvokerKind::Makeindex:
            return "makeindex";
        case InvokerKind::Makeglossaries:
            return "makeglossaries";
        case InvokerKind::Bib2gls:
            return "bib2gls";
        case InvokerKind::Pythontex:
            return "pythontex";
        case InvokerKind::PdfLaTeX:
        case InvokerKind::XeLaTeX:
        case InvokerKind::LuaLaTeX:
        case InvokerKind::Custom:
            break;
        }
        return "the tool";
    }

    std::string_view trimmed(std::string_view s)
    {
        auto first = s.find_first_not_of(" \t\r");
        if (first == std::string_view::npos)
            return { };
        return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
    }

    // Lines TeX prints around every run, success or not: none of them says
    // why a run failed.
    bool isBoilerplate(std::string_view line)
    {
        constexpr std::array<std::string_view, 12> kPrefixes = { "This is ", "restricted \\write18",
            "\\write18 enabled", "entering extended mode", "Transcript written on",
            "No pages of output", "Output written on", "Emergency stop", "(see the transcript file",
            "LaTeX Warning: ", "Package natbib Warning: ",
            "avail lists:" }; // LuaTeX's memory report
        while (!line.empty() && (line.front() == ' ' || line.front() == '*'))
            line.remove_prefix(1);
        // "!  ==> Fatal error", and with a file and line in front of it.
        if (line.contains(" ==> Fatal error occurred") || line.contains("words of node memory still in use")
            || line.contains(" hlist, "))
            return true;
        return line.empty() || line.front() == '(' || line.front() == ')' || line.front() == '<'
            || std::ranges::any_of(kPrefixes, [&](auto p) { return line.starts_with(p); });
    }

    // How a run ended that did not say what was wrong.
    template <typename Inv>
    std::string endedSilently(const RunResult<Inv>& result, std::string_view fallbackName)
    {
        return std::format("{} {}{}", result.program.empty() ? fallbackName : std::string_view { result.program },
            describeExit(result.exitCode, result.termSignal),
            endedAbnormally(result.exitCode, result.termSignal) ? "" : " without reporting an error");
    }

    template <typename Inv>
    bool crashed(const RunResult<Inv>& result)
    {
        return endedAbnormally(result.exitCode, result.termSignal);
    }

    // An engine failure no parser recognised: the last line that is not
    // boilerplate is usually TeX's own last word ("Ouch---my internal
    // constants have been clobbered!"); the log holds the rest.
    Diagnostic engineFallback(const RunResult<EngineInvocation>& result)
    {
        Diagnostic d {
            .severity = Diagnostic::Severity::Error,
            .rawContext = result.stdoutOutput,
        };
        auto lines = splitLines(result.stdoutOutput);
        auto last = std::ranges::find_if(lines.rbegin(), lines.rend(),
            [](const std::string& line) { return !isBoilerplate(line); });
        // A crash cuts the output anywhere: its last line explains nothing.
        const bool crash = crashed(result);
        d.message = !crash && last != lines.rend() ? std::string(trimmed(*last))
                                                   : endedSilently(result, "the TeX engine");
        if (crash)
            d.category = "crash";
        auto log = result.invocation.jobFile(".log");
        if (auto texDir = result.invocation.texFile.parent_path(); !texDir.empty() && log.is_absolute())
            log = log.lexically_relative(texDir);
        d.hint = "full log: " + log.generic_string();
        return d;
    }

    Diagnostic toolFallback(const RunResult<ToolInvocation>& result, const std::string& output)
    {
        return Diagnostic {
            .severity = Diagnostic::Severity::Error,
            .message = endedSilently(result, toolName(result.kind)),
            .category = crashed(result) ? "crash" : "",
            .rawContext = output,
        };
    }

    // A run that never really happened (program missing) or was cut short has
    // no log worth parsing; say what happened instead.
    std::optional<Diagnostic> abnormalRun(
        const std::string& program, bool notFound, bool timedOut, bool cancelled)
    {
        if (notFound)
            return Diagnostic {
                .severity = Diagnostic::Severity::Error,
                .message = program + " is not installed (not found on PATH)",
                .category = "missing-tool",
                .missingFile = program,
            };
        if (timedOut)
            return Diagnostic {
                .severity = Diagnostic::Severity::Error,
                .message = program + " was stopped: it ran longer than the timeout",
                .category = "timeout",
            };
        if (cancelled)
            return Diagnostic {
                .severity = Diagnostic::Severity::Info,
                .message = "build cancelled",
                .category = "cancelled",
            };
        return std::nullopt;
    }

} // namespace

bool producedNoPages(const RunResult<EngineInvocation>& result)
{
    return result.success()
        && std::ranges::any_of(splitLines(result.stdoutOutput),
            [](const std::string& line) {
                return line.starts_with("No pages of output")
                    || line.starts_with("warning  (pdf backend): no pages of output"); // LuaTeX
            });
}

bool rejectedFormat(const RunResult<EngineInvocation>& result)
{
    return !result.success()
        && std::ranges::any_of(splitLines(result.stdoutOutput),
            [](const std::string& line) {
                return line.starts_with("(Fatal format file error")
                    || line.contains("I can't find the format file");
            });
}

std::vector<Diagnostic> extract(const RunResult<EngineInvocation>& result)
{
    return extract(result, filesystemResolver());
}

std::vector<Diagnostic> extract(
    const RunResult<EngineInvocation>& result, const ISourceResolver& resolver)
{
    if (auto abnormal = abnormalRun(
            result.program, result.notFound, result.timedOut, result.cancelled))
        return { *abnormal };

    std::vector<Diagnostic> diags;
    switch (result.kind) {
    case InvokerKind::PdfLaTeX:
    case InvokerKind::XeLaTeX:
    case InvokerKind::LuaLaTeX:
        if (result.success()) {
            diags = extractLatexWarnings(
                result.stdoutOutput, result.invocation.texFile, resolver);
            if (producedNoPages(result))
                diags.push_back(Diagnostic {
                    .severity = Diagnostic::Severity::Warning,
                    .message = result.invocation.texFile.filename().string()
                        + " produced no pages, so there is no PDF",
                    .category = "no-output",
                });
        } else {
            // Errors first, then the warnings that may explain them. Box
            // layout does not, and whether a reference or citation is defined
            // is not known yet: LaTeX and the bibliography tool settle that
            // only after a pass that succeeds, so on a first build every one
            // would be reported, the correct ones included.
            diags = extractLatexErrors(
                result.stdoutOutput, result.invocation.texFile, resolver);
            for (auto& w : extractLatexWarnings(
                     result.stdoutOutput, result.invocation.texFile, resolver))
                if (!w.category.starts_with("overfull-")
                    && !w.category.starts_with("underfull-")
                    && w.category != "undefined-reference"
                    && w.category != "undefined-citation")
                    diags.push_back(std::move(w));
        }
        break;
    default:
        break;
    }

    if (!result.success() && (diags.empty() || crashed(result)))
        diags.insert(diags.begin(), engineFallback(result));

    return diags;
}

std::vector<Diagnostic> extract(const RunResult<ToolInvocation>& result)
{
    if (auto abnormal = abnormalRun(
            result.program, result.notFound, result.timedOut, result.cancelled))
        return { *abnormal };

    // Tools split their reports between the streams (makeindex writes to
    // stderr); parse both.
    std::string output = result.stdoutOutput;
    if (!result.stderrOutput.empty()) {
        if (!output.empty() && output.back() != '\n')
            output += '\n';
        output += result.stderrOutput;
    }

    auto diags = extractToolOutput(result.kind, output);

    // A successful run still reports its warnings (a citation with no database
    // entry), but nothing that claims it failed.
    if (result.success()) {
        std::erase_if(diags, [](const Diagnostic& d) {
            return d.severity == Diagnostic::Severity::Error;
        });
        return diags;
    }
    if (std::ranges::none_of(diags, [](const Diagnostic& d) {
            return d.severity == Diagnostic::Severity::Error;
        }))
        diags.insert(diags.begin(), toolFallback(result, output));
    return diags;
}

} // namespace maketex::diagnostics

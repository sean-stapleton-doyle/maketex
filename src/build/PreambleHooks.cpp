#include "maketex/build/PreambleHooks.h"

#include "maketex/DocumentProbe.h"
#include "maketex/RegularFile.h"
#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex::build {

namespace {

    // source without its comments: from an unescaped % to the end of its line.
    std::string withoutComments(std::string_view source)
    {
        std::string code;
        code.reserve(source.size());
        std::size_t i = 0;
        while (i < source.size()) {
            if (source[i] == '%') {
                i = std::min(source.find('\n', i), source.size());
                continue;
            }
            // \% is a percent sign, not a comment.
            const std::size_t length = source[i] == '\\' && i + 1 < source.size() ? 2 : 1;
            code.append(source.substr(i, length));
            i += length;
        }
        return code;
    }

    // Whether code sets TikZ's `system call` key itself (`system call = ...`).
    bool setsSystemCall(std::string_view code)
    {
        constexpr std::string_view key = "system call";
        for (auto at = code.find(key); at != std::string_view::npos; at = code.find(key, at + 1)) {
            auto rest = code.substr(at + key.size());
            auto next = rest.find_first_not_of(" \t\r\n");
            if (next != std::string_view::npos && rest[next] == '=')
                return true;
        }
        return false;
    }

    std::string detectMintedV2Hook(std::string_view relOutDir,
        const ProcessRunner& runner)
    {
        std::string sty;
        try {
            ProcessLaunchSpec spec {
                .argv = { "kpsewhich", "minted.sty" },
                .limits = { .timeout = kKpsewhichTimeout },
            };
            auto r = runner ? runner(spec) : runSystemProcess(spec);
            // The first line, without the \r Windows' kpsewhich ends it with.
            if (auto lines = diagnostics::splitLines(r.stdoutOutput); !lines.empty())
                sty = lines.front();
        } catch (const std::system_error&) {
            return { }; // no kpsewhich: no minted.sty to check
        }
        auto file = RegularFile::open(sty);
        if (!file)
            return { };
        auto& in = file->stream();
        std::string head;
        std::string line;
        for (int i = 0; i < 60 && std::getline(in, line); ++i) {
            head += line;
            head += '\n';
        }
        if (auto major = parseMintedMajorVersion(head); major && *major < 3)
            return mintedOutputDirHook(relOutDir);
        return { };
    }

} // namespace

std::optional<int> parseMintedMajorVersion(std::string_view styHead)
{
    std::size_t start = 0;
    for (int i = 0; i < 60 && start < styHead.size(); ++i) {
        auto nl = styHead.find('\n', start);
        std::string_view line = nl == std::string_view::npos
            ? styHead.substr(start)
            : styHead.substr(start, nl - start);
        start = nl == std::string_view::npos ? styHead.size() : nl + 1;
        if (auto v = line.find(" v");
            line.contains("Yet another Pygments shim") && v != std::string_view::npos) {
            int major = 0;
            const char* first = line.data() + v + 2;
            const char* last = line.data() + line.size();
            auto [ptr, parseEc] = std::from_chars(first, last, major);
            if (parseEc == std::errc { })
                return major;
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::string mintedOutputDirHook(std::string_view relOutDir)
{
    return "\\PassOptionsToPackage{outputdir=" + std::string(relOutDir) + "}{minted}";
}

std::string tikzExternalHook(std::string_view source,
    std::string_view engineBin, std::string_view relOutDir)
{
    const auto code = withoutComments(source);
    if ((code.contains("\\tikzexternalize") || code.contains("\\usetikzlibrary{external}"))
        && !setsSystemCall(code)) {
        return "\\AtBeginDocument{\\ifdefined\\tikzset\\tikzset{external/system call={"
            + std::string(engineBin)
            + " \\tikzexternalcheckshellescape -halt-on-error -interaction=batchmode"
              " -output-directory=\""
            + std::string(relOutDir) + "\" -jobname \"\\image\" \"\\texsource\"}}\\fi}";
    }
    return { };
}

std::string buildPreambleHooks(const BuildContext& context)
{
    const auto& texFile = context.options.texFile;
    const auto& outDir = context.outDir;
    std::error_code ec;
    if (fs::equivalent(texFile.parent_path(), outDir, ec))
        return { };

    auto rel = fs::relative(outDir, texFile.parent_path(), ec).generic_string();
    if (ec || rel.empty() || rel == ".")
        return { };

    std::string preamble;
    auto req = analyzeRequirements(texFile, context.options.projectRoot);
    if (std::ranges::find(req.packages, "minted") != req.packages.end())
        preamble += detectMintedV2Hook(rel, context.options.processRunner);

    // TikZ externalization: pass -output-directory into the child engine
    // call when the user hasn't customized `system call` themselves.
    if (context.options.shellEscape) {
        std::string source;
        if (auto file = RegularFile::open(texFile))
            source.assign(std::istreambuf_iterator<char>(file->stream()), { });
        const auto& program = context.options.engineArguments.program;
        std::string bin = program.empty() ? std::string(engineKindName(context.engine)) : program;
        preamble += tikzExternalHook(source, bin, rel);
    }
    return preamble;
}

} // namespace maketex::build

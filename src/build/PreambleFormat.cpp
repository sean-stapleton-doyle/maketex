#include "maketex/build/PreambleFormat.h"

#include "maketex/build/TexSystemRoots.h"

#include "maketex/NewFile.h"
#include "maketex/RegularFile.h"
#include "maketex/parsers/FlsParser.h"

#include <array>
#include <cctype>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex::build {

namespace {

    std::vector<std::pair<std::string, std::string>> collectPreambleInputDigests(
        const fs::path& projectRoot,
        const fs::path& fmtFls,
        const fs::path& preambleTex,
        IFileHasher& hasher,
        std::optional<std::span<const fs::path>> systemRoots,
        const ReadGuard& guard)
    {
        std::vector<std::pair<std::string, std::string>> digests;
        std::error_code ec;
        if (!fs::is_regular_file(fmtFls, ec))
            return digests;

        std::vector<fs::path> roots = systemRoots
            ? std::vector<fs::path>(systemRoots->begin(), systemRoots->end())
            : texSystemRoots();
        auto rec = projectFlsParser(projectRoot, roots, guard).parse(fmtFls);
        if (!rec)
            return digests;

        auto selfCanon = fs::weakly_canonical(preambleTex, ec);
        for (const auto& inp : rec->inputs) {
            if (fs::weakly_canonical(inp, ec) == selfCanon)
                continue;
            // Never opened: a FIFO would block, a device never end, and a
            // path outside the guard is not this build's to read. Recorded
            // like a missing file, so the key still changes if one appears.
            if (!guard.allows(inp) || !fs::is_regular_file(inp, ec)) {
                digests.emplace_back(inp.string(), "MISSING");
                continue;
            }
            if (auto h = hasher.hashFile(inp, std::nullopt))
                digests.emplace_back(inp.string(), hexDigest(*h));
            else
                digests.emplace_back(inp.string(), "MISSING");
        }
        return digests;
    }

    // Whether the preamble's code, outside comments, opens a file for TeX to
    // write while the document is typeset: \openout itself, or a command
    // that runs it, such as \makeindex. A format dumped from that preamble
    // opened the file in the dump's own job, so the build's run would write
    // its index, glossary or nomenclature entries nowhere, and the tool that
    // reads them would never run. A package that opens a file as it loads
    // isn't seen here.
    bool opensOutputFile(std::string_view preamble)
    {
        static constexpr std::array<std::string_view, 6> kCommands = {
            "\\openout",
            "\\makeindex",
            "\\makeglossary",
            "\\makeglossaries",
            "\\makenoidxglossaries",
            "\\makenomenclature",
        };
        std::size_t start = 0;
        while (start < preamble.size()) {
            auto nl = preamble.find('\n', start);
            auto line = preamble.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
            start = nl == std::string_view::npos ? preamble.size() : nl + 1;
            auto code = line.substr(0, line.find('%'));
            for (auto command : kCommands) {
                for (auto at = code.find(command); at != std::string_view::npos; at = code.find(command, at + 1)) {
                    auto end = at + command.size();
                    if (end == code.size() || std::isalpha(static_cast<unsigned char>(code[end])) == 0)
                        return true;
                }
            }
        }
        return false;
    }

    // The program's real path, size and time: a TeX Live upgrade changes
    // them. Empty when it isn't found, as with a runner that runs it
    // elsewhere.
    std::string programStamp(const std::string& program)
    {
        auto found = findOnPath(program.empty() ? "pdflatex" : program);
        if (!found)
            return { };
        std::error_code ec;
        auto real = fs::canonical(*found, ec);
        if (ec)
            return { };
        return real.string() + ":" + fileStampToken(real);
    }

    // Whether the same dump would fail again. A missing file may be
    // installed, which no input recorded so far would show.
    bool failsForGood(const ProcessResult& result)
    {
        return !result.timedOut && !result.cancelled && !result.termSignal
            && !result.stdoutOutput.contains("not found");
    }

} // namespace

std::optional<std::string> extractDumpablePreambleText(std::string_view texSource)
{
    std::string preamble;
    bool foundBeginDoc = false;
    std::size_t start = 0;
    while (start < texSource.size()) {
        auto nl = texSource.find('\n', start);
        std::string_view line = nl == std::string_view::npos
            ? texSource.substr(start)
            : texSource.substr(start, nl - start);
        start = nl == std::string_view::npos ? texSource.size() : nl + 1;

        auto pct = line.find('%');
        auto code = line.substr(0, pct);
        auto pos = code.find("\\begin{document}");
        if (pos != std::string_view::npos) {
            preamble += code.substr(0, pos);
            foundBeginDoc = true;
            break;
        }
        if (code.contains("\\begin{"))
            return std::nullopt; // preamble uses \begin{...}; skip safely
        preamble += line;
        preamble += '\n';
    }
    if (!foundBeginDoc || preamble.empty())
        return std::nullopt;
    // minted runs shell-escape hooks during package load; skip .fmt cache.
    if (preamble.contains("{minted}"))
        return std::nullopt;
    if (opensOutputFile(preamble))
        return std::nullopt;
    return preamble;
}

std::optional<std::string> extractDumpablePreamble(const fs::path& texFile)
{
    auto file = RegularFile::open(texFile);
    if (!file)
        return std::nullopt;
    std::string content((std::istreambuf_iterator<char>(file->stream())), { });
    if (file->readError())
        return std::nullopt;
    return extractDumpablePreambleText(content);
}

std::string hexDigest(const Hash& h)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(h.size() * 2);
    for (uint8_t b : h) {
        out.push_back(kHex[b >> 4U]);
        out.push_back(kHex[b & 0x0FU]);
    }
    return out;
}

std::string preambleCacheMaterial(std::string_view program,
    std::string_view programStamp,
    bool shellEscape,
    std::span<const std::string> extraOptions,
    std::span<const std::pair<std::string, std::string>> extraEnv,
    std::string_view preambleText,
    std::span<const std::pair<std::string, std::string>> inputDigests)
{
    std::string material = "fmt-v2\n";
    material += program;
    material += '\n';
    material += programStamp;
    material += '\n';
    material += shellEscape ? "1\n" : "0\n";
    for (const auto& opt : extraOptions) {
        material += opt;
        material += '\n';
    }
    for (const auto& [k, v] : extraEnv) {
        material += k;
        material += '=';
        material += v;
        material += '\n';
    }
    material += "---\n";
    material += preambleText;
    material += "\n---\n";
    for (const auto& [path, digest] : inputDigests) {
        material += path;
        material += '=';
        material += digest;
        material += '\n';
    }
    return material;
}

std::vector<std::string> formatDumpArgs(std::string_view bin,
    const fs::path& outDir,
    std::string_view fmtName,
    bool shellEscape,
    const fs::path& preambleTex)
{
    std::string program = bin.empty() ? std::string("pdflatex") : std::string(bin);
    std::vector<std::string> args {
        std::move(program),
        "-ini",
        "-recorder",
        "-interaction=nonstopmode",
        "-halt-on-error",
        "-output-directory=" + outDir.string(),
        "-jobname=" + std::string(fmtName),
    };
    if (shellEscape)
        args.emplace_back("-shell-escape");
    args.emplace_back("&pdflatex");
    // By file name alone, which TeX looks for in the output directory
    // first. TeX Live 2023's openin_any = p or r refuses a name with any
    // part starting with a dot, and the output directory is usually
    // `.maketex`.
    args.emplace_back("\\input{\"" + preambleTex.filename().generic_string() + "\"}");
    return args;
}

std::string preparePreambleFormat(const BuildOptions& options,
    const EngineArguments& engineArguments,
    const fs::path& outDir,
    const std::string& resolvedJob,
    const std::vector<std::pair<std::string, std::string>>& extraEnv,
    StateDatabase& stateDb,
    IFileHasher& hasher,
    const ProcessRunner& runner,
    std::optional<std::span<const fs::path>> systemRoots)
{
    auto preambleText = extractDumpablePreamble(options.texFile);
    if (!preambleText)
        return { };

    std::string fmtName = resolvedJob + "-preamble";
    const fs::path fmtPath = outDir / (fmtName + ".fmt");
    const fs::path fmtFls = outDir / (fmtName + ".fls");
    // Without a leading dot, so TeX may read it (formatDumpArgs), and named
    // for maketex: TeX looks in the output directory before the project, so
    // a document's \input{<job>-preamble} mustn't find it.
    const fs::path preambleTex = outDir / ("maketex-" + resolvedJob + "-preamble.tex");

    const ReadGuard guard = readGuardFor(options);
    const std::string stamp = programStamp(engineArguments.program);
    auto computeKey = [&] {
        auto digests = collectPreambleInputDigests(
            options.texFile.parent_path(), fmtFls, preambleTex, hasher,
            systemRoots                  ? systemRoots
                : options.texSystemRoots ? std::optional<std::span<const fs::path>>(*options.texSystemRoots)
                                         : std::nullopt,
            guard);
        auto material = preambleCacheMaterial(engineArguments.program, stamp, options.shellEscape,
            engineArguments.extraOptions, extraEnv, *preambleText, digests);
        return hexDigest(hasher.hashBytes(material));
    };

    std::error_code ec;
    const std::string keyBefore = computeKey();
    if (fs::is_regular_file(fmtPath, ec) && fs::is_regular_file(fmtFls, ec)) {
        if (auto stored = stateDb.getJobMeta(resolvedJob, "preamble_fmt_key");
            stored && *stored == keyBefore)
            return fmtName;
    }
    if (!options.forceRebuild && stateDb.getJobMeta(resolvedJob, "preamble_fmt_failed") == keyBefore)
        return { };

    // Write preamble wrapper + \dump and run `pdflatex -ini`. Made afresh,
    // never written through a link left at its name.
    {
        auto out = NewFile::create(preambleTex, guard);
        if (!out)
            return { };
        out->stream() << *preambleText << "\n\\dump\n";
        if (out->close())
            return { };
    }
    ProcessLaunchSpec spec {
        .argv = formatDumpArgs(
            engineArguments.program, outDir, fmtName, options.shellEscape, preambleTex),
        .workingDir = options.texFile.parent_path(),
        .extraEnv = extraEnv,
        .limits = WaitLimits {
            .timeout = options.processTimeout,
            .stop = options.stopToken,
        },
    };

    try {
        auto r = runner ? runner(spec) : runSystemProcess(spec);
        if (r.exitCode != 0 || !fs::is_regular_file(fmtPath, ec)) {
            fs::remove(fmtPath, ec);
            if (failsForGood(r))
                stateDb.setJobMeta(resolvedJob, "preamble_fmt_failed", computeKey());
            return { };
        }
    } catch (const std::system_error&) {
        return { };
    }

    stateDb.setJobMeta(resolvedJob, "preamble_fmt_key", computeKey());
    return fmtName;
}

} // namespace maketex::build

#include "maketex/DocumentProbe.h"

#include "maketex/RegularFile.h"
#include "maketex/build/Containment.h"
#include "maketex/parsers/TexSource.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
#include <sstream>
#include <string_view>

namespace maketex {

namespace fs = std::filesystem;

namespace {

    // Editors only look at the first lines for magic comments; so do we.
    constexpr int kMagicCommentLines = 20;
    // A preamble longer than this is not plausible; stop reading there.
    constexpr std::size_t kMaxPreambleBytes = std::size_t { 256 } * 1024;
    constexpr int kMaxRootHops = 8;

    std::string lowercase(std::string_view s)
    {
        std::string out(s);
        std::ranges::transform(out, out.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    }

    std::string_view trim(std::string_view s)
    {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.remove_suffix(1);
        return s;
    }

    // Drops the UTF-8 byte order mark some Windows editors start a file with.
    std::string_view withoutByteOrderMark(std::string_view line)
    {
        constexpr std::string_view kMark = "\xEF\xBB\xBF";
        if (line.starts_with(kMark))
            line.remove_prefix(kMark.size());
        return line;
    }

    // The preamble of file (up to \begin{document}) with comments removed,
    // read through guard (see RegularFile); empty if it cannot be.
    std::string readPreamble(const fs::path& file, const ReadGuard& guard)
    {
        auto opened = RegularFile::open(file, guard);
        if (!opened)
            return { };
        auto& in = opened->stream();
        std::string preamble;
        std::string line;
        while (std::getline(in, line) && preamble.size() < kMaxPreambleBytes) {
            auto code = stripTexComment(line);
            auto begin = code.find("\\begin{document}");
            preamble += code.substr(0, begin);
            preamble += '\n';
            if (begin != std::string_view::npos)
                break;
        }
        return preamble;
    }

    // Brace groups following each occurrence of command in text (skipping
    // an optional [...] argument), e.g. the {a,b} of \usepackage[x]{a,b}.
    std::vector<std::string> argumentsOf(std::string_view text, std::string_view command)
    {
        std::vector<std::string> args;
        std::size_t pos = 0;
        while ((pos = text.find(command, pos)) != std::string_view::npos) {
            pos += command.size();
            // \usepackage must not match \usepackageX.
            if (pos < text.size() && std::isalpha(static_cast<unsigned char>(text[pos])))
                continue;
            auto rest = text.substr(pos);
            auto lead = rest.find_first_not_of(" \t\n");
            if (lead == std::string_view::npos)
                break;
            rest.remove_prefix(lead);
            if (rest.starts_with('[')) {
                auto close = rest.find(']');
                if (close == std::string_view::npos)
                    break;
                rest.remove_prefix(close + 1);
                lead = rest.find_first_not_of(" \t\n");
                if (lead == std::string_view::npos)
                    break;
                rest.remove_prefix(lead);
            }
            if (!rest.starts_with('{'))
                continue;
            auto close = rest.find('}');
            if (close == std::string_view::npos)
                break;
            args.emplace_back(rest.substr(1, close - 1));
        }
        return args;
    }

    void addPackages(std::set<std::string>& packages, std::string_view preamble)
    {
        for (auto command : { std::string_view { "\\usepackage" },
                 std::string_view { "\\RequirePackage" } }) {
            for (const auto& list : argumentsOf(preamble, command)) {
                std::string_view rest = list;
                while (!rest.empty()) {
                    auto comma = rest.find(',');
                    auto name = trim(rest.substr(0, comma));
                    if (!name.empty())
                        packages.emplace(name);
                    if (comma == std::string_view::npos)
                        break;
                    rest.remove_prefix(comma + 1);
                }
            }
        }
    }

    void addCommaSeparated(std::set<std::string>& dst, const std::vector<std::string>& lists)
    {
        for (const auto& list : lists) {
            std::string_view rest = list;
            while (!rest.empty()) {
                auto comma = rest.find(',');
                auto name = trim(rest.substr(0, comma));
                if (!name.empty())
                    dst.emplace(name);
                if (comma == std::string_view::npos)
                    break;
                rest.remove_prefix(comma + 1);
            }
        }
    }

    bool startsDocument(const fs::path& file)
    {
        auto opened = RegularFile::open(file);
        if (!opened)
            return false;
        auto& in = opened->stream();
        std::string line;
        // \documentclass comes first in practice; magic comments, a license
        // header, \DocumentMetadata, or \RequirePackage{…} lines may precede it.
        // Files using the `subfiles` class are child chapters, not root documents.
        for (int i = 0; i < 200 && std::getline(in, line); ++i) {
            auto code = trim(stripTexComment(i == 0 ? withoutByteOrderMark(line) : line));
            if (code.starts_with("\\documentclass")) {
                auto cls = argumentsOf(code, "\\documentclass");
                if (!cls.empty() && trim(cls.front()) == "subfiles")
                    return false;
                return true;
            }
            if (code.starts_with("\\begin{document}"))
                return false;
        }
        return false;
    }

    // The engine a TeXstudio command runs: "txs:///xelatex", or latexmk with
    // an engine flag ("txs:///latexmk/{-pdf} -xelatex", "{-pdfxe}").
    std::optional<EngineKind> texstudioEngine(std::string_view command)
    {
        auto has = [&](std::string_view word) { return command.contains(word); };
        if (has("xelatex") || has("-pdfxe"))
            return EngineKind::XeLaTeX;
        if (has("lualatex") || has("-pdflua"))
            return EngineKind::LuaLaTeX;
        if (has("pdflatex"))
            return EngineKind::PdfLaTeX;
        return std::nullopt;
    }

    // The letters of the control sequence whose backslash is at text[pos].
    std::string_view controlWord(std::string_view text, std::size_t pos)
    {
        auto end = pos + 1;
        while (end < text.size() && std::isalpha(static_cast<unsigned char>(text[end])))
            ++end;
        return text.substr(pos + 1, end - pos - 1);
    }

    // The preamble without its engine-test blocks (\ifxetex ... \fi and
    // friends): a document that tests the engine already works under each,
    // so what it loads there says nothing about which engine it needs.
    std::string withoutEngineConditionals(std::string_view text)
    {
        constexpr std::array<std::string_view, 9> kEngineTests = { "ifxetex", "ifluatex",
            "ifxetexorluatex", "iftutex", "ifXeTeX", "ifLuaTeX", "ifPDFTeX", "ifpdftex", "ifpdf" };
        std::string out;
        std::size_t i = 0;
        while (i < text.size()) {
            auto bs = text.find('\\', i);
            if (bs == std::string_view::npos) {
                out += text.substr(i);
                break;
            }
            out += text.substr(i, bs - i);
            auto word = controlWord(text, bs);
            if (std::ranges::find(kEngineTests, word) == kEngineTests.end()) {
                // A control symbol (\\, \{) is two characters; keep both.
                auto len = word.empty() ? std::min<std::size_t>(2, text.size() - bs) : word.size() + 1;
                out += text.substr(bs, len);
                i = bs + len;
                continue;
            }
            // Skip to the matching \fi. \newif\iffoo declares, not opens.
            int depth = 1;
            std::size_t j = bs + word.size() + 1;
            while (depth > 0) {
                j = text.find('\\', j);
                if (j == std::string_view::npos)
                    break; // unterminated: the rest of the text is skipped
                auto inner = controlWord(text, j);
                j += std::max<std::size_t>(inner.size(), 1) + 1;
                if (inner == "newif") {
                    if (j < text.size() && text[j] == '\\')
                        j += controlWord(text, j).size() + 1;
                } else if (inner == "fi") {
                    --depth;
                } else if (inner.starts_with("if")) {
                    ++depth;
                }
            }
            i = j == std::string_view::npos ? text.size() : j;
        }
        return out;
    }

} // namespace

MagicComments readMagicComments(const fs::path& texFile)
{
    MagicComments magic;
    std::optional<EngineKind> texstudio;
    auto opened = RegularFile::open(texFile);
    std::istringstream unreadable;
    std::istream& in = opened ? opened->stream() : unreadable;
    std::string line;
    for (int i = 0; i < kMagicCommentLines && std::getline(in, line); ++i) {
        auto text = trim(i == 0 ? withoutByteOrderMark(line) : line);
        auto body = text.find_first_not_of('%');
        if (!text.starts_with('%') || body == std::string_view::npos)
            continue;
        text = trim(text.substr(body));
        if (!text.starts_with('!'))
            continue;
        auto eq = text.find('=');
        if (eq == std::string_view::npos)
            continue;
        auto keyText = lowercase(trim(text.substr(1, eq - 1)));
        auto value = trim(text.substr(eq + 1));
        if (keyText == "tex root" && !magic.root) {
            magic.root = (texFile.parent_path() / fs::path(value)).lexically_normal();
            magic.rootText = value;
            magic.rootLine = i + 1;
        } else if ((keyText == "tex program" || keyText == "tex ts-program") && !magic.program) {
            magic.program = parseEngineKind(lowercase(value));
            if (magic.program) {
                magic.programComment = "% !TeX program";
            } else if (magic.unknownProgram.empty()) {
                magic.unknownProgram = value;
                magic.unknownProgramLine = i + 1;
            }
        } else if ((keyText == "tex txs-program:compile" || keyText == "tex txs-program:quick")
            && !texstudio) {
            texstudio = texstudioEngine(lowercase(value));
        }
    }
    if (!magic.program && texstudio) {
        magic.program = texstudio;
        magic.programComment = "% !TeX TXS-program";
    }
    if (magic.program)
        magic.unknownProgram.clear();
    return magic;
}

namespace {

    struct RootDocument {
        fs::path file;
        std::optional<MagicCommentProblem> problem; // what ended the chain early
    };

    RootDocument followRoots(const fs::path& texFile, const std::optional<fs::path>& within)
    {
        fs::path current = texFile;
        std::set<fs::path> seen { fs::weakly_canonical(current) };
        for (int hop = 0; hop < kMaxRootHops; ++hop) {
            auto magic = readMagicComments(current);
            if (!magic.root)
                break;
            MagicCommentProblem problem {
                .file = current,
                .line = magic.rootLine,
                .value = std::move(magic.rootText),
            };
            std::error_code ec;
            if (!fs::is_regular_file(*magic.root, ec))
                return { .file = std::move(current), .problem = std::move(problem) };
            if (within && !build::isWithin(*magic.root, *within))
                break; // never follow a root out of the project
            auto canonical = fs::weakly_canonical(*magic.root);
            if (canonical == fs::weakly_canonical(current))
                break; // a root document that names itself
            if (!seen.insert(std::move(canonical)).second) {
                // A cycle names no real root.
                problem.kind = MagicCommentProblem::Kind::RootCycle;
                return { .file = texFile, .problem = std::move(problem) };
            }
            current = *magic.root;
        }
        return { .file = std::move(current), .problem = std::nullopt };
    }

} // namespace

fs::path resolveRootDocument(const fs::path& texFile, const std::optional<fs::path>& within)
{
    return followRoots(texFile, within).file;
}

std::vector<MagicCommentProblem> magicCommentProblems(
    const fs::path& texFile, const std::optional<fs::path>& within)
{
    std::vector<MagicCommentProblem> problems;
    auto root = followRoots(texFile, within);
    if (root.problem)
        problems.push_back(std::move(*root.problem));
    auto magic = readMagicComments(root.file);
    if (!magic.unknownProgram.empty())
        problems.push_back({
            .kind = MagicCommentProblem::Kind::UnknownProgram,
            .file = std::move(root.file),
            .line = magic.unknownProgramLine,
            .value = std::move(magic.unknownProgram),
        });
    return problems;
}

std::vector<fs::path> findRootDocuments(const fs::path& dir)
{
    std::vector<fs::path> roots;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".tex" && entry.is_regular_file(ec)
            && startsDocument(entry.path()))
            roots.push_back(entry.path());
    }
    std::ranges::sort(roots);
    return roots;
}

EngineChoice detectEngine(const fs::path& texFile, const std::optional<fs::path>& within)
{
    if (auto magic = readMagicComments(texFile); magic.program)
        return { .kind = *magic.program, .reason = magic.programComment };

    // Only the project's own files, when it has one.
    ReadGuard guard = within ? ReadGuard({ *within }) : ReadGuard { };
    auto preamble = readPreamble(texFile, guard);
    // Shared preambles are commonly \input from a file next to the root.
    for (const auto& name : argumentsOf(preamble, "\\input")) {
        fs::path included = texFile.parent_path() / trim(name);
        if (!included.has_extension())
            included += ".tex";
        if (!within || build::isWithin(included, *within))
            preamble += readPreamble(included, guard);
    }
    preamble = withoutEngineConditionals(preamble);
    std::set<std::string> packages;
    addPackages(packages, preamble);

    constexpr std::array kLuaOnly = { "luacode", "luatexbase", "luaotfload",
        "luatextra", "luamplib", "luatexja", "luatexja-fontspec", "luacolor",
        "lua-ul", "selnolig", "lua-visual-debug" };
    constexpr std::array kXeOnly = { "xeCJK", "xltxtra", "xunicode", "mathspec",
        "xgreek", "zhspacing", "bidi" };
    constexpr std::array kUnicode = { "fontspec", "unicode-math", "polyglossia",
        "fontsetup" };

    for (const char* pkg : kLuaOnly)
        if (packages.contains(pkg))
            return { .kind = EngineKind::LuaLaTeX, .reason = std::string("loads ") + pkg };
    if (preamble.contains("\\directlua"))
        return { .kind = EngineKind::LuaLaTeX, .reason = "uses \\directlua" };
    std::set<std::string> tikzLibs;
    addCommaSeparated(tikzLibs, argumentsOf(preamble, "\\usetikzlibrary"));
    if (tikzLibs.contains("graphdrawing"))
        return { .kind = EngineKind::LuaLaTeX, .reason = "uses tikz graphdrawing library" };
    for (const char* pkg : kXeOnly)
        if (packages.contains(pkg))
            return { .kind = EngineKind::XeLaTeX, .reason = std::string("loads ") + pkg };
    for (const char* pkg : kUnicode)
        if (packages.contains(pkg))
            return { .kind = EngineKind::LuaLaTeX, .reason = std::string("loads ") + pkg };
    return { };
}

namespace {

    // Options in the [...] before {name} on a \usepackage line, if any.
    std::string packageOptions(std::string_view text, std::string_view name)
    {
        for (auto command : { std::string_view { "\\usepackage" }, std::string_view { "\\RequirePackage" } }) {
            std::size_t pos = 0;
            while ((pos = text.find(command, pos)) != std::string_view::npos) {
                pos += command.size();
                auto rest = text.substr(pos);
                if (!rest.starts_with('['))
                    continue;
                auto close = rest.find(']');
                auto brace = rest.find('{', close);
                auto end = rest.find('}', brace);
                if (close == std::string_view::npos || brace == std::string_view::npos
                    || end == std::string_view::npos)
                    continue;
                if (rest.substr(brace + 1, end - brace - 1).contains(name))
                    return std::string(rest.substr(1, close - 1));
            }
        }
        return { };
    }

} // namespace

DocumentRequirements analyzeRequirements(const fs::path& texFile, const std::optional<fs::path>& within)
{
    DocumentRequirements req;
    req.engine = detectEngine(texFile, within);

    // The root plus the files it pulls in directly: chapters often hold
    // the \bibliography or \printindex.
    ReadGuard guard = within ? ReadGuard({ *within }) : ReadGuard { };
    std::string text = readTexSource(texFile, guard);
    for (auto command : { std::string_view { "\\input" }, std::string_view { "\\include" } }) {
        // argumentsOf returns copies, made before the loop appends to text.
        for (const auto& name : argumentsOf(text, command)) {
            fs::path child = texFile.parent_path() / trim(name);
            if (!child.has_extension())
                child += ".tex";
            if (!within || build::isWithin(child, *within))
                text += readTexSource(child, guard);
        }
    }

    if (auto cls = argumentsOf(text, "\\documentclass"); !cls.empty())
        req.documentClass = std::string(trim(cls.front()));
    std::set<std::string> packages;
    addPackages(packages, text);
    req.packages.assign(packages.begin(), packages.end());

    auto uses = [&](std::string_view pkg) { return packages.contains(std::string(pkg)); };
    auto need = [&](std::string program, std::string why) {
        for (const auto& [p, w] : req.programs)
            if (p == program)
                return;
        req.programs.emplace_back(std::move(program), std::move(why));
    };

    if (uses("biblatex")) {
        auto opts = packageOptions(text, "biblatex");
        if (opts.contains("backend=bibtex"))
            need("bibtex", "biblatex with backend=bibtex");
        else
            need("biber", "loads biblatex");
    }
    if (text.contains("\\bibliography{"))
        need("bibtex", "uses \\bibliography");
    if (uses("makeidx") || uses("imakeidx") || text.contains("\\makeindex"))
        need("makeindex", uses("imakeidx") ? "loads imakeidx" : "makes an index");
    if (uses("nomencl") || text.contains("\\makenomenclature"))
        need("makeindex", "loads nomencl");
    if (uses("glossaries-extra")
        && (text.contains("\\GlsXtrLoadResources")
            || packageOptions(text, "glossaries-extra").contains("record"))) {
        need("bib2gls", "uses bib2gls");
    } else if (uses("glossaries") || uses("glossaries-extra")) {
        need("makeglossaries", uses("glossaries") ? "loads glossaries" : "loads glossaries-extra");
    }
    if (uses("pythontex"))
        need("pythontex", "loads pythontex");
    if (uses("minted")) {
        need("pygmentize", "loads minted");
        req.needsShellEscape = true;
    }
    if (uses("svg")) {
        need("inkscape", "loads svg");
        req.needsShellEscape = true;
    }
    std::set<std::string> tikzLibs;
    addCommaSeparated(tikzLibs, argumentsOf(text, "\\usetikzlibrary"));
    if (tikzLibs.contains("external") || text.contains("\\tikzexternalize"))
        req.needsShellEscape = true;
    return req;
}

} // namespace maketex

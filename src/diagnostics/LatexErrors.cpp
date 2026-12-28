#include "maketex/diagnostics/LatexErrors.h"

#include "maketex/diagnostics/Categorize.h"
#include "maketex/diagnostics/FileStack.h"
#include "maketex/diagnostics/LogLines.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <regex>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::diagnostics {

std::optional<FileLineError> parseFileLineError(std::string_view line,
    const fs::path& workingDir, const ISourceResolver& resolver)
{
    for (std::size_t pos = line.find(':'); pos != std::string_view::npos;
        pos = line.find(':', pos + 1)) {
        std::size_t d = pos + 1;
        while (d < line.size() && std::isdigit(static_cast<unsigned char>(line[d])))
            ++d;
        if (d == pos + 1 || d + 1 >= line.size() || line[d] != ':' || line[d + 1] != ' ')
            continue;

        auto fileToken = line.substr(0, pos);
        if (fileToken.size() >= 2 && fileToken.front() == '"' && fileToken.back() == '"')
            fileToken = fileToken.substr(1, fileToken.size() - 2);
        if (fileToken.empty())
            continue;

        fs::path candidate { std::string(fileToken) };
        bool exists = resolver.isFile(
            candidate.is_absolute() ? candidate : workingDir / candidate);
        // A token with spaces is only a file name if the file exists —
        // otherwise prose like "Error at x.tex:3: …" would match.
        bool hasSpace = fileToken.find_first_of(" \t") != std::string_view::npos;
        if (hasSpace ? !exists : (!hasTexSourceExtension(candidate) && !exists))
            continue;

        auto num = tryParseInt(line.substr(pos + 1, d - pos - 1));
        if (!num.has_value())
            continue;

        // A second space after the colon marks a continuation, not a new
        // error — the "file:line:  ==> Fatal error occurred" summary is
        // the `!  ==>` line in -file-line-error form.
        if (d + 2 < line.size() && line[d + 2] == ' ')
            return std::nullopt;

        return FileLineError {
            .fileToken = std::string(fileToken),
            .line = num.value(),
            .message = std::string(line.substr(d + 2)),
        };
    }
    return std::nullopt;
}

ContextResult gatherContext(std::span<const std::string> lines, std::size_t index,
    const fs::path& workingDir, const ISourceResolver& resolver)
{
    constexpr std::size_t kContextBefore = 7;
    constexpr std::size_t kLookAhead = 8;

    ContextResult out;
    if (index >= lines.size())
        return out;

    for (std::size_t j = index - std::min(index, kContextBefore); j <= index; ++j)
        out.rawCtx += lines[j] + "\n";

    for (std::size_t j = index + 1; j < lines.size() && j <= index + kLookAhead; ++j) {
        if (lines[j].starts_with("! ") || parseFileLineError(lines[j], workingDir, resolver))
            break; // next error owns its own context
        out.rawCtx += lines[j] + "\n";
        if (lines[j].starts_with("l.")) {
            auto space = lines[j].find(' ');
            auto numStr = std::string_view(lines[j]).substr(2,
                space == std::string_view::npos ? std::string_view::npos : space - 2);
            if (auto n = tryParseInt(numStr); n.has_value()) {
                out.line = n.value();
                return out;
            }
            break;
        }
    }
    return out;
}

namespace {

    std::string_view trimmed(std::string_view s)
    {
        const auto first = s.find_first_not_of(" \t");
        if (first == std::string_view::npos)
            return { };
        return s.substr(first, s.find_last_not_of(" \t") - first + 1);
    }

    // Letters of a command name; bytes of a UTF-8 letter count, for the
    // engines that allow them.
    bool isCommandLetter(char c)
    {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalpha(byte) || byte >= 0x80 || c == '@' || c == '_' || c == ':';
    }

    // The 1-based line of the only place `needle` occurs in text, or -1.
    // Spaces and line ends are equal, as they are to TeX.
    int onlyLineOf(std::string_view text, std::string_view needle)
    {
        std::string flat;
        std::vector<int> lineAt;
        int line = 1;
        for (char c : text) {
            const bool space = c == ' ' || c == '\t' || c == '\r' || c == '\n';
            if (!space || (!flat.empty() && flat.back() != ' ')) {
                flat += space ? ' ' : c;
                lineAt.push_back(line);
            }
            if (c == '\n')
                ++line;
        }
        const auto at = flat.find(needle);
        if (at == std::string::npos || flat.find(needle, at + 1) != std::string::npos)
            return -1;
        return lineAt[at];
    }

} // namespace

std::optional<FileLineError> parseLuaError(std::string_view line)
{
    std::size_t end = std::string_view::npos; // of the chunk name
    if (line.starts_with("[\\")) {
        end = line.find("]:");
    } else if (!line.empty() && line.front() != ' ' && line.front() != '\t') {
        end = line.find(".lua:");
        if (end != std::string_view::npos)
            end += 3;
    }
    if (end == std::string_view::npos)
        return std::nullopt;
    ++end;
    const auto chunk = line.substr(0, end);
    if (chunk.contains(" | ")) // luaotfload's own messages
        return std::nullopt;
    const auto close = line.find(": ", end + 1);
    if (close == std::string_view::npos)
        return std::nullopt;
    const auto number = tryParseInt(line.substr(end + 1, close - end - 1));
    if (!number)
        return std::nullopt;
    return FileLineError {
        .fileToken = std::string(chunk),
        .line = *number,
        .message = std::string(line.substr(close + 2)),
    };
}

std::string_view undefinedCommand(std::string_view contextLine)
{
    const auto text = trimmed(contextLine);
    const auto slash = text.rfind('\\');
    if (slash == std::string_view::npos || slash + 1 == text.size())
        return { };
    const auto name = text.substr(slash + 1);
    return name.size() == 1 || std::ranges::all_of(name, isCommandLetter) ? text.substr(slash)
                                                                          : std::string_view { };
}

int runawayLine(std::string_view text, std::string_view command, std::string_view argument)
{
    constexpr std::size_t kEnough = 40;
    if (!argument.starts_with('{'))
        return -1;
    // Up to the first command: TeX prints those with spacing of its own.
    auto start = argument.substr(0, std::min(argument.find('\\'), kEnough));
    while (start.ends_with(' '))
        start.remove_suffix(1);
    if (const int line = onlyLineOf(text, std::string(command) + std::string(start)); line > 0)
        return line;
    // The command may be one that the document's own calls (\mbox in \makebox).
    return start.size() > 1 ? onlyLineOf(text, start) : -1;
}

std::string foldContinuation(std::string message,
    std::span<const std::string> lines, std::size_t next)
{
    static const std::regex kContinuation { R"(^\(([A-Za-z][\w.-]*)\)\s+(.*)$)" };
    if (message.starts_with("LaTeX Error: ")) {
        for (std::size_t j = next; j < lines.size() && !message.ends_with('.'); ++j) {
            const auto text = trimmed(lines[j]);
            if (text.empty() || !lines[j].starts_with(' '))
                break;
            message += ' ';
            message += text;
        }
        return message;
    }
    for (std::size_t j = next; j < lines.size(); ++j) {
        std::smatch m;
        if (!std::regex_match(lines[j], m, kContinuation))
            break;
        auto text = m[2].str();
        if (text.empty())
            continue;
        if (!message.empty() && message.back() != ' ')
            message += ' ';
        message += text;
    }
    return message;
}

int loadingLine(std::string_view text, const fs::path& name)
{
    const auto stem = name.stem().string();
    const bool isClass = name.extension() == ".cls";
    const bool isPackage = name.extension() == ".sty";
    // \input{chapters/intro} may be written with or without ".tex".
    const auto withoutTex = name.extension() == ".tex"
        ? fs::path(name).replace_extension().generic_string()
        : name.generic_string();
    const auto fullName = name.generic_string();

    const auto lines = splitLines(text);
    for (std::size_t idx = 0; idx < lines.size(); ++idx) {
        auto code = std::string_view(lines[idx]).substr(0, lines[idx].find('%'));
        bool loads = isClass ? code.contains("\\documentclass")
            : isPackage      ? (code.contains("\\usepackage") || code.contains("\\RequirePackage"))
                             : (code.contains("\\input") || code.contains("\\include"));
        if (!loads)
            continue;
        // The name as a whole entry of the brace list.
        auto brace = code.find('{');
        if (brace == std::string_view::npos)
            continue;
        auto list = code.substr(brace + 1, code.find('}', brace) - brace - 1);
        while (!list.empty()) {
            auto comma = list.find(',');
            auto entry = list.substr(0, comma);
            while (!entry.empty() && entry.front() == ' ')
                entry.remove_prefix(1);
            while (!entry.empty() && entry.back() == ' ')
                entry.remove_suffix(1);
            if (isClass || isPackage ? entry == stem
                                     : (entry == withoutTex || entry == fullName))
                return static_cast<int>(idx) + 1;
            if (comma == std::string_view::npos)
                break;
            list.remove_prefix(comma + 1);
        }
    }
    return -1;
}

void refineErrors(std::vector<Diagnostic>& diags, const fs::path& texFile,
    const ISourceResolver& resolver)
{
    auto isNoise = [](const Diagnostic& d) {
        return d.message.starts_with("Emergency stop")
            || d.message.starts_with("==> Fatal error occurred");
    };
    // With nothing else wrong, TeX stopped because it ran out of input: it
    // names the command line ("<*> main") where it would name a line.
    for (auto& d : diags) {
        if (d.message == "Emergency stop" && d.rawContext.contains("! Emergency stop.\n<*> ")
            && std::ranges::all_of(diags, isNoise)) {
            d.message = "the file ended before \\end{document}";
            d.category = "missing-end-document";
            d.hint = "add \\end{document}, or look for an unfinished \\if or a stray \\endinput";
            break;
        }
    }
    if (std::ranges::any_of(diags, [&](const Diagnostic& d) { return !isNoise(d); }))
        std::erase_if(diags, isNoise);

    for (auto& d : diags) {
        if (d.category == "missing-file") {
            d.missingFile = quotedName(d.message);
            fs::path name { d.missingFile };
            if (!name.empty()) {
                auto source = d.sourcePath.empty() ? texFile : d.sourcePath;
                if (auto text = resolver.readText(source)) {
                    if (int line = loadingLine(*text, name); line > 0) {
                        d.line = line;
                        if (d.sourcePath.empty()) {
                            d.sourcePath = texFile;
                            d.file = texFile.filename().string();
                        }
                    }
                }
            }
        } else if (d.hint.empty()) {
            d.hint = classifyError(d.message).hint;
        }
    }
}

namespace {

    // TeX's "Runaway argument?": the argument it was still reading at the
    // error that follows.
    void explainRunaway(Diagnostic& d, std::string_view argument, const FileStack& stack,
        const ISourceResolver& resolver)
    {
        constexpr std::size_t kShown = 30;
        if (d.category != "runaway-argument" || !argument.starts_with('{'))
            return;
        auto shown = trimmed(argument.substr(0, argument.find("\\par")));
        const bool cut = shown.size() < trimmed(argument).size() || shown.size() > kShown;
        if (shown.size() > kShown) {
            auto end = shown.find_last_of(' ', kShown);
            if (end == std::string_view::npos) {
                // Never inside a UTF-8 character.
                for (end = kShown; end > 1 && (static_cast<unsigned char>(shown[end]) & 0xC0U) == 0x80U;)
                    --end;
            }
            shown = shown.substr(0, end);
        }
        d.hint = std::format("a {{ is never closed; the argument starts \"{}{}\"", shown, cut ? " ..." : "");

        // "File ended while scanning use of \textbf ."
        const auto slash = d.message.find('\\');
        const auto command = slash == std::string::npos
            ? std::string { }
            : d.message.substr(slash, d.message.find(' ', slash) - slash);
        const SourceRef* found = nullptr;
        int line = -1;
        for (const auto& source : stack.projectSources()) {
            const auto text = source.abs.empty() ? std::nullopt : resolver.readText(source.abs);
            const int at = text ? runawayLine(*text, command, argument) : -1;
            if (at < 0)
                continue;
            if (found)
                return; // could be either
            found = &source;
            line = at;
        }
        if (found) {
            d.file = found->display;
            d.sourcePath = found->abs;
            d.line = line;
        }
    }

    // An error raised inside a package says little at its own location: point
    // at the line of the project that loads the package.
    void pointAtLoadingLine(Diagnostic& d, const FileStack& stack, const ISourceResolver& resolver)
    {
        const fs::path raisedIn { d.file };
        if (isProjectFile({ d.file, d.sourcePath }) || raisedIn.extension() == ".tex"
            || d.category == "missing-file")
            return;
        auto [from, loaded] = stack.loading();
        const auto name = loaded.display.empty() ? raisedIn.filename() : fs::path(loaded.display).filename();
        const auto text = from.abs.empty() ? std::nullopt : resolver.readText(from.abs);
        const int line = text ? loadingLine(*text, name) : -1;
        if (line < 0)
            return;
        // The general advice on an undefined command is for the user's own.
        if (classifyError(d.message).hint.empty() || d.category == "undefined-macro") {
            d.hint = "raised in " + raisedIn.filename().string();
            if (d.line > 0)
                d.hint += std::format(", line {}", d.line);
            if (name != raisedIn.filename())
                d.hint += ", while loading " + name.string();
        }
        d.file = std::move(from.display);
        d.sourcePath = std::move(from.abs);
        d.line = line;
    }

    // The line "l.N" that ends a Lua error's traceback, or -1.
    int documentLine(std::span<const std::string> lines, std::size_t next)
    {
        constexpr std::size_t kLongestTraceback = 60;
        for (std::size_t j = next; j < lines.size() && j < next + kLongestTraceback; ++j) {
            const std::string_view line = lines[j];
            if (line.starts_with("! ") || parseLuaError(line))
                break;
            if (line.starts_with("l."))
                return tryParseInt(line.substr(2, line.find(' ') - 2)).value_or(-1);
        }
        return -1;
    }

    Diagnostic luaDiagnostic(const FileLineError& error, std::span<const std::string> lines,
        std::size_t index, const FileStack& stack, const fs::path& workingDir, const ISourceResolver& resolver)
    {
        const auto& document = stack.current();
        const int line = documentLine(lines, index + 1);
        Diagnostic d {
            .severity = Diagnostic::Severity::Error,
            .file = document.display,
            .sourcePath = document.abs,
            .line = line,
            .message = "Lua error: " + cleanErrorMessage(error.message),
            .category = "lua",
            .rawContext = gatherContext(lines, index, workingDir, resolver).rawCtx,
        };
        if (!error.fileToken.ends_with(".lua"))
            return d;
        const auto script = resolveToken(error.fileToken, workingDir, resolver);
        if (script && isProjectFile(*script)) {
            d.file = script->display;
            d.sourcePath = script->abs;
            d.line = error.line;
            if (line > 0)
                d.hint = std::format("reached from {}, line {}", document.display, line);
        } else {
            d.hint = std::format("raised in {}, line {}",
                fs::path(error.fileToken).filename().string(), error.line);
        }
        return d;
    }

    std::string errorMessage(std::string message, std::span<const std::string> lines, std::size_t index)
    {
        message = cleanErrorMessage(foldContinuation(std::move(message), lines, index + 1));
        // What follows in parentheses are the bytes themselves.
        constexpr std::string_view kInvalidBytes = "Invalid UTF-8 byte sequence";
        if (message.starts_with(kInvalidBytes))
            message.resize(kInvalidBytes.size());
        if (message == "Undefined control sequence" && index + 1 < lines.size())
            if (const auto command = undefinedCommand(lines[index + 1]); !command.empty())
                message += " " + std::string(command);
        return message;
    }

} // namespace

std::vector<Diagnostic> extractLatexErrors(const std::string& output,
    const fs::path& texFile, const ISourceResolver& resolver)
{
    std::vector<Diagnostic> diags;
    const fs::path workingDir = texFile.parent_path();
    FileStack stack(workingDir, texFile, resolver);
    const auto lines = splitLines(output);

    std::string runaway; // what TeX printed under "Runaway argument?"
    auto add = [&](Diagnostic d) {
        d.category = categorizeError(d.message);
        explainRunaway(d, std::exchange(runaway, { }), stack, resolver);
        pointAtLoadingLine(d, stack, resolver);
        diags.push_back(std::move(d));
    };

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];

        // The text is the document's: its parentheses open no files.
        if (line.starts_with("Runaway ") && line.ends_with('?') && i + 1 < lines.size()) {
            runaway = lines[++i];
            continue;
        }

        // Before the next form, which a script that exists would also match.
        if (auto lua = parseLuaError(line)) {
            diags.push_back(luaDiagnostic(*lua, lines, i, stack, workingDir, resolver));
            continue;
        }

        // Primary form: `file:line: message` from -file-line-error.
        if (auto fle = parseFileLineError(line, workingDir, resolver)) {
            auto ref = refForToken(fle->fileToken, workingDir, resolver);
            add(Diagnostic {
                .severity = Diagnostic::Severity::Error,
                .file = std::move(ref.display),
                .sourcePath = std::move(ref.abs),
                .line = fle->line,
                .message = errorMessage(std::move(fle->message), lines, i),
                .rawContext = gatherContext(lines, i, workingDir, resolver).rawCtx,
            });
            continue;
        }

        // Fallback form: `! message`, attributed to the innermost open file.
        // Engine-level errors have no space: "!pdfTeX error: …", "!LuaTeX error: …".
        bool bangError = line.starts_with("! ") && !(line.size() > 2 && line[2] == ' ');
        bool engineError = line.size() > 1 && line[0] == '!' && line[1] != ' '
            && line.contains(" error");
        if (bangError || engineError) {
            auto ctx = gatherContext(lines, i, workingDir, resolver);
            const auto& ref = stack.current();
            add(Diagnostic {
                .severity = Diagnostic::Severity::Error,
                .file = ref.display,
                .sourcePath = ref.abs,
                .line = ctx.line,
                .message = errorMessage(line.substr(bangError ? 2 : 1), lines, i),
                .rawContext = std::move(ctx.rawCtx),
            });
            continue;
        }

        if (isSourceEcho(lines, i))
            continue;
        stack.scan(line);
    }

    refineErrors(diags, texFile, resolver);
    return diags;
}

} // namespace maketex::diagnostics

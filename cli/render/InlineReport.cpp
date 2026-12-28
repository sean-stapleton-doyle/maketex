#include "render/InlineReport.h"

#include "PathUtil.h"
#include "Platform.h"
#include "TerminalText.h"
#include "render/Condense.h"
#include "render/SourceSnippet.h"

#include "maketex/DiagnosticFormatter.h"

#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

using namespace ftxui;

namespace maketex::cli {

bool useStyledOutput(bool plainFlag, bool isTty, bool noColor)
{
    return !plainFlag && isTty && !noColor;
}

bool useStyledOutput(bool plainFlag)
{
    return useStyledOutput(plainFlag, stdoutIsTerminal(), colorUnwanted());
}

namespace {

    Element severityBadge(Diagnostic::Severity severity)
    {
        switch (severity) {
        case Diagnostic::Severity::Error:
            return text(" error ") | bgcolor(Color::Red) | color(Color::White)
                | bold;
        case Diagnostic::Severity::Warning:
            return text(" warn ") | bgcolor(Color::Yellow) | color(Color::Black);
        case Diagnostic::Severity::Info:
            return text(" info ") | bgcolor(Color::Blue) | color(Color::White);
        }
        return text(" ? ");
    }

    // Adds the words of value to words, each with the spaces after it. A word
    // too long for a narrow terminal is added in pieces, to break anywhere.
    void appendWords(Elements& words, std::string_view value, const Decorator& style = nothing)
    {
        constexpr int kLongWord = 24;
        std::string word;
        int width = 0;
        auto flush = [&] {
            if (!word.empty())
                words.push_back(text(std::exchange(word, { })) | style);
            width = 0;
        };
        bool inSpaces = false;
        for (const auto& glyph : Utf8ToGlyphs(std::string(value))) {
            const bool space = glyph == " ";
            // A wide glyph is followed by an empty one: never split the two.
            if (!glyph.empty() && ((inSpaces && !space) || width >= kLongWord))
                flush();
            word += glyph;
            ++width;
            inSpaces = space;
        }
        flush();
    }

    // Lines the words up, wrapped to the width there is.
    Element wrapped(Elements words)
    {
        return flexbox(std::move(words)) | flex_shrink;
    }

    Element wrapped(std::string_view value, const Decorator& style = nothing)
    {
        Elements words;
        appendWords(words, value, style);
        return wrapped(std::move(words));
    }

    // "  ·  main.pdf  ·  3 warnings", leaving out what there is none of.
    std::string summary(const BuildResult& result, std::string_view separator)
    {
        std::string summary;
        auto pdf = std::ranges::find(result.published, ".pdf",
            [](const std::filesystem::path& p) { return p.extension(); });
        if (pdf != result.published.end() && !result.upToDate)
            summary += std::format("{}{}", separator, pdf->filename().string());
        if (auto warnings = warningCount(result.diagnostics); !warnings.empty())
            summary += std::format("{}{}", separator, warnings);
        return summary;
    }

    // With the text of the document and of the programs it ran made safe to
    // print. The styled report needs none of this: FTXUI drops control
    // characters.
    Diagnostic printable(Diagnostic diagnostic)
    {
        for (auto* each : { &diagnostic.file, &diagnostic.message, &diagnostic.hint, &diagnostic.rawContext })
            *each = terminalSafe(*each);
        return diagnostic;
    }

} // namespace

Element diagnosticRow(const Diagnostic& diagnostic, bool verbose)
{
    Elements words;

    if (!diagnostic.file.empty()) {
        std::string location = diagnostic.file;
        if (diagnostic.line > 0)
            location += ":" + std::to_string(diagnostic.line);
        appendWords(words, location + "  ", dim);
    }
    appendWords(words, diagnostic.message);

    Element row = hbox(severityBadge(diagnostic.severity), text(" "), wrapped(std::move(words)));

    // Compiler-style source context: quote the offending line when the
    // diagnostic resolved to a real file and line.
    Element snippetRow;
    if (auto snippet = readSourceLine(diagnostic.sourcePath, diagnostic.line))
        snippetRow = hbox(
            text(std::format("  {:>4} │ ", diagnostic.line)) | dim,
            wrapped(*snippet));

    Elements lines { row };
    if (snippetRow)
        lines.push_back(std::move(snippetRow));
    if (!diagnostic.hint.empty())
        lines.push_back(hbox(text("  hint: ") | color(Color::Cyan),
            wrapped(diagnostic.hint)));
    if (!verbose || diagnostic.rawContext.empty())
        return lines.size() == 1 ? row : vbox(std::move(lines));

    std::string_view context = diagnostic.rawContext;
    while (!context.empty()) {
        auto newline = context.find('\n');
        auto line = context.substr(0, newline);
        lines.push_back(hbox(text("    │ ") | dim,
            wrapped(line, dim)));
        context = newline == std::string_view::npos
            ? std::string_view { }
            : context.substr(newline + 1);
    }
    return vbox(std::move(lines));
}

std::string engineLabel(EngineKind engine, const std::string& reason)
{
    std::string label(engineKindName(engine));
    if (!reason.empty())
        label += " (" + reason + ")";
    return label;
}

Element buildReport(const BuildResult& result, const BuildOptions& options,
    bool verbose)
{
    Elements rows;

    rows.push_back(hbox(text("maketex ") | bold,
        text(options.texFile.filename().string()),
        text("  ·  ") | dim,
        text(engineLabel(result.engine, result.engineReason)) | dim));

    for (auto& row : diagnosticRows(result.diagnostics, verbose))
        rows.push_back(std::move(row));
    if (verbose)
        for (const auto& reason : result.rerunReasons)
            rows.push_back(text("  " + reason) | dim);
    const std::string details = summary(result, "  ·  ");

    std::string passes = passCount(result.passes);
    if (result.upToDate) {
        rows.push_back(hbox(text("✓ ") | color(Color::Green) | bold,
            text("up to date") | color(Color::Green), text(details) | dim));
    } else if (result.success && result.passes == 0) {
        rows.push_back(hbox(text("✓ ") | color(Color::Green) | bold,
            text("built") | color(Color::Green),
            text("  ·  tools only, no engine pass needed" + details) | dim));
    } else if (result.success) {
        rows.push_back(hbox(text("✓ ") | color(Color::Green) | bold,
            text("built") | color(Color::Green),
            text("  ·  " + passes + details) | dim));
    } else {
        rows.push_back(hbox(text("✗ ") | color(Color::Red) | bold,
            wrapped("failed: " + result.lastError, color(Color::Red)),
            text("  ·  " + passes) | dim));
    }

    return vbox(std::move(rows));
}

Elements diagnosticRows(const std::vector<Diagnostic>& diagnostics, bool verbose)
{
    Elements rows;
    if (verbose) {
        for (const auto& diagnostic : diagnostics)
            rows.push_back(diagnosticRow(diagnostic, verbose));
        return rows;
    }
    const auto condensed = condense(diagnostics);
    for (const auto& diagnostic : condensed.shown)
        rows.push_back(diagnosticRow(diagnostic, verbose));
    if (auto note = hiddenBoxesNote(condensed); !note.empty())
        rows.push_back(text("  … " + note) | dim);
    return rows;
}

void printInline(const ftxui::Element& doc, std::ostream& out)
{
    Element copy = doc;
    auto screen = Screen::Create(Dimension::Fit(copy, /*extend_beyond_screen=*/true));
    Render(screen, copy);
    out << screen.ToString() << "\n";
}

void printInline(const ftxui::Element& doc)
{
    printInline(doc, std::cout);
}

void printHumanReport(const BuildResult& result, const BuildOptions& options,
    bool verbose, bool styled, std::ostream& out, std::ostream& err)
{
    if (styled) {
        printInline(buildReport(result, options, verbose), out);
        return;
    }

    // One diagnostic at a time so the source snippet (CLI-layer file I/O the
    // library formatter deliberately avoids) lands under its diagnostic, not
    // after the whole list.
    CondensedDiagnostics list;
    if (verbose)
        list.shown = result.diagnostics;
    else
        list = condense(result.diagnostics);
    for (const auto& diagnostic : list.shown) {
        // The hint goes last, under the quoted source line.
        auto withoutHint = printable(diagnostic);
        const auto hint = std::exchange(withoutHint.hint, { });
        diagnostics::format({ withoutHint }, err,
            verbose ? diagnostics::Verbosity::Verbose
                    : diagnostics::Verbosity::Normal);
        if (auto snippet = readSourceLine(diagnostic.sourcePath, diagnostic.line))
            err << std::format("  {:>4} | {}\n", diagnostic.line, terminalSafe(*snippet));
        if (!hint.empty())
            err << "  hint: " << hint << "\n";
    }
    if (auto note = hiddenBoxesNote(list); !note.empty())
        err << "maketex: " << note << "\n";
    // Why the build took the passes it did — "pass 2: main.aux changed".
    if (verbose)
        for (const auto& reason : result.rerunReasons)
            err << "maketex: " << terminalSafe(reason) << "\n";
    if (!result.engineReason.empty())
        err << "maketex: engine " << engineLabel(result.engine, result.engineReason) << "\n";
    const std::string details = summary(result, ", ");
    std::string passes = passCount(result.passes);
    if (result.upToDate)
        out << "maketex: up to date" << details << "\n";
    else if (result.success && result.passes == 0)
        out << "maketex: done (tools only, no engine pass needed)" << details << "\n";
    else if (result.success)
        out << "maketex: done in " << passes << details << "\n";
    else
        err << "maketex: failed after " << passes << ": "
            << terminalSafe(result.lastError) << "\n";
}

} // namespace maketex::cli

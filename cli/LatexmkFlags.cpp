#include "LatexmkFlags.h"

#include <algorithm>
#include <array>
#include <format>

namespace maketex::cli {

namespace {

    struct LatexmkFlag {
        std::string_view name; // without its dash
        std::string_view advice;
        // For `-name=value`: the maketex spelling the value is added to.
        std::string_view withValue = { };
    };

    constexpr std::string_view kOnlyPdf
        = "maketex makes only PDF files; leave the option out for one";
    constexpr std::string_view kOutputFolder
        = "use `-o <folder>` for the output folder; auxiliary files go there too";
    constexpr std::string_view kStartOver
        = "maketex rebuilds when a file changes; to start over, run `maketex clean` first";
    constexpr std::string_view kNeverAsks = "leave it out: maketex never stops to ask at an error";
    constexpr std::string_view kChoosesTools
        = "leave it out: maketex runs the bibliography tool the document needs (see `--tools`)";
    constexpr std::string_view kSettings
        = "put settings in maketex.toml, or name another file with `--config <file>`";

    constexpr auto kFlags = std::to_array<LatexmkFlag>({
        { "pdf", "leave it out: maketex always makes a PDF" },
        { "pdflatex", "use `--engine pdflatex`" },
        { "xelatex", "use `--engine xelatex`" },
        { "lualatex", "use `--engine lualatex`" },
        { "pdfxe", "use `--engine xelatex`" },
        { "pdflua", "use `--engine lualatex`" },
        { "dvi", kOnlyPdf },
        { "dvilua", kOnlyPdf },
        { "ps", kOnlyPdf },
        { "pdfdvi", kOnlyPdf },
        { "pdfps", kOnlyPdf },
        { "pvc", "use `maketex watch`" },
        { "pv", "leave it out and open the PDF yourself: maketex does not start a viewer" },
        { "c", "use `maketex clean`" },
        { "C", "use `maketex clean --all`" },
        { "f", "use `--no-halt-on-error` to keep going past errors" },
        { "g", kStartOver },
        { "gg", "maketex rebuilds when a file changes; to start over, run `maketex clean --all` first" },
        { "cd", "leave it out: maketex puts the PDF beside the document" },
        { "outdir", kOutputFolder, "-o " },
        { "output-directory", kOutputFolder, "-o " },
        { "out2dir", kOutputFolder, "-o " },
        { "auxdir", kOutputFolder },
        { "aux-directory", kOutputFolder },
        { "jobname", "use `--jobname <name>`", "--jobname " },
        { "shell-escape", "use `--shell-escape`" },
        { "enable-write18", "use `--shell-escape`" },
        { "no-shell-escape", "use `--no-shell-escape`" },
        { "interaction", kNeverAsks },
        { "nonstopmode", kNeverAsks },
        { "halt-on-error", "leave it out: maketex stops at the first error by default" },
        { "file-line-error", "leave it out: maketex names the file and line of an error" },
        { "synctex", "leave it out: maketex writes SyncTeX data by default (see `--no-synctex`)" },
        { "recorder", "leave it out: maketex always records the files a build reads" },
        { "bibtex", kChoosesTools },
        { "nobibtex", kChoosesTools },
        { "silent", "leave it out: maketex prints only problems and a summary" },
        { "quiet", "leave it out: maketex prints only problems and a summary" },
        { "verbose", "use `--verbose`" },
        { "version", "use `--version`" },
        { "help", "use `--help`" },
        { "r", kSettings },
        { "e", kSettings },
        { "norc", "use `--no-config`" },
    });

} // namespace

std::optional<std::string> latexmkAdvice(std::string_view arg)
{
    // latexmk takes one dash or two.
    arg.remove_prefix(std::min(arg.find_first_not_of('-'), arg.size()));
    const auto equals = arg.find('=');
    const auto flag = std::ranges::find(kFlags, arg.substr(0, equals), &LatexmkFlag::name);
    if (flag == kFlags.end())
        return std::nullopt;
    if (equals != std::string_view::npos && equals + 1 < arg.size() && !flag->withValue.empty())
        return std::format("use `{}{}`", flag->withValue, arg.substr(equals + 1));
    return std::string(flag->advice);
}

} // namespace maketex::cli

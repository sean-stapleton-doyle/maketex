# Known gaps

What maketex doesn't support yet. If your document needs one of these, stay
on latexmk for now, or open an issue to say it matters to you.

## Coming from latexmk

- **`.latexmkrc` is not read.** Settings go in
  [`maketex.toml`](configuration.md), and custom rules become `[[tool]]`
  entries.
- **The latex → dvips → ps2pdf route** isn't supported. maketex builds PDFs
  with pdfLaTeX, XeLaTeX, or LuaLaTeX.

## Auxiliary tools

- **splitindex**: imakeidx's `splitindex` option and the splitidx package
  write every index to one `.idx` file, which the splitindex program then
  divides. maketex doesn't run that program. Without the option, maketex
  makes each index.
- **Per-unit bibliographies**: multibib, bibunits, and chapterbib write one
  `.aux` file per unit, and each needs its own bibtex run. Citations in the
  extra units come out as `[?]`, with an undefined-citation warning.
- **Other index and glossary programs**: xindy, texindy, upmendex, and
  makeglossaries-lite aren't in the default roster.
- **TikZ externalization with `mode=list and make`**: maketex doesn't run
  the makefile that TikZ writes.

You can wire up some of these with a `[[tool]]` entry in `maketex.toml`.

## Package installation

- maketex installs missing packages only on TeX Live, through `tlmgr`. On
  MiKTeX, Debian, and Fedora it prints the command to run.
- `install-to = "project"` can't hold packages that include programs, such as
  `minted` and `biber`, and editors don't see what it installs.

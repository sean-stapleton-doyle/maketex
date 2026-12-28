<div align="center">

<img src="docs/assets/logo.svg" alt="maketex logo" width="200" />

# maketex

[![CI](https://github.com/sean-stapleton-doyle/maketex/actions/workflows/ci.yml/badge.svg)](https://github.com/sean-stapleton-doyle/maketex/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/sean-stapleton-doyle/maketex)](https://github.com/sean-stapleton-doyle/maketex/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

[![CodeQL](https://github.com/sean-stapleton-doyle/maketex/actions/workflows/codeql.yml/badge.svg)](https://github.com/sean-stapleton-doyle/maketex/actions/workflows/codeql.yml)
[![Quality Gate Status](https://sonarcloud.io/api/project_badges/measure?project=sean-stapleton-doyle_maketex&metric=alert_status)](https://sonarcloud.io/summary/new_code?id=sean-stapleton-doyle_maketex)
[![Coverage](https://sonarcloud.io/api/project_badges/measure?project=sean-stapleton-doyle_maketex&metric=coverage)](https://sonarcloud.io/summary/new_code?id=sean-stapleton-doyle_maketex)
[![Security Rating](https://sonarcloud.io/api/project_badges/measure?project=sean-stapleton-doyle_maketex&metric=security_rating)](https://sonarcloud.io/summary/new_code?id=sean-stapleton-doyle_maketex)


A zero-config C++ replacement for `latexmk`. Run `maketex` in any LaTeX folder, no flags or setup needed. If you need a custom workflow, or want to see what `maketex` is capable of, please see [examples/](examples/) for multi-chapter projects, custom tools, and advanced configs.

<br />

![maketex CLI demo](docs/assets/demo.gif)

</div>

## Install

**macOS**

```sh
brew install sean-stapleton-doyle/tap/maketex
```

**Debian and Ubuntu**

```sh
curl -1sLf 'https://dl.cloudsmith.io/public/seanstapletondoyle/maketex/setup.deb.sh' | sudo -E bash
sudo apt install maketex
```

**Fedora and RHEL**

```sh
curl -1sLf 'https://dl.cloudsmith.io/public/seanstapletondoyle/maketex/setup.rpm.sh' | sudo -E bash
# Fedora 45 and later: the generated repo file names a CA bundle Fedora no longer ships
sudo sed -i '/^sslcacert=/d' /etc/yum.repos.d/seanstapletondoyle-maketex.repo
sudo dnf install maketex
```

**Windows** (PowerShell)

```powershell
irm https://raw.githubusercontent.com/sean-stapleton-doyle/maketex/main/scripts/install.ps1 | iex
```

For Windows users, if you do not trust executing scripts found on the internet and are unfamiliar with WinGet or Scoop, I suggest doing manual download and adding the file to your path. See the Releases tab for these files.

maketex drives your TeX installation, so you also need [TeX Live](https://tug.org/texlive/), [MacTeX](https://tug.org/mactex/), [MiKTeX](https://miktex.org/), or a more exotic TeX distribution. Expand a section below for other install methods, supported versions and upgrading.

<details>
<summary><b>macOS</b></summary>

Apple silicon and Intel Macs are both supported. `brew upgrade maketex` picks up new releases.

Without Homebrew, the shell installer puts `maketex` in `~/.local/bin`:

```sh
curl -fsSL https://raw.githubusercontent.com/sean-stapleton-doyle/maketex/main/scripts/install.sh | sh
```

</details>

<details>
<summary><b>Debian and Ubuntu</b></summary>

The first command adds the maketex apt repository and its signing key; you only run it once. `sudo apt upgrade` picks up new releases from then on. Packages are built for `amd64` and `arm64`.

The current build needs glibc 2.38 or newer: Ubuntu 24.04 or Debian 13 and later.

</details>

<details>
<summary><b>Fedora and RHEL</b></summary>

The first command adds the maketex dnf repository and its signing key; you only run it once. The `sed` line works around a Cloudsmith repo file that points at a certificate bundle Fedora 45 removed; it's harmless on older releases. `sudo dnf upgrade` picks up new releases from then on. Packages are built for `x86_64` and `aarch64`.

The current build needs glibc 2.38 or newer: Fedora 39 and later. RHEL 9 and its rebuilds are too old for now.

</details>

<details>
<summary><b>Other Linux</b>: Homebrew, the shell installer, or a tarball</summary>

```sh
# Homebrew on Linux
brew install sean-stapleton-doyle/tap/maketex

# Or the shell installer, into ~/.local/bin (--prefix <dir> to change)
curl -fsSL https://raw.githubusercontent.com/sean-stapleton-doyle/maketex/main/scripts/install.sh | sh
```

The shell installer and the tarballs need glibc 2.38 or newer.

</details>

<details>
<summary><b>Windows</b></summary>

Windows 10 and 11, on x64 or ARM64. The PowerShell installer puts `maketex.exe` in `%LOCALAPPDATA%\Programs\maketex\bin` and adds that folder to your user `PATH`.

</details>

<details>
<summary><b>Manual download</b></summary>

Every [release](https://github.com/sean-stapleton-doyle/maketex/releases) has:

| File | For |
|---|---|
| `maketex-<version>-macos-{arm64,x86_64}.tar.gz` | macOS |
| `maketex-<version>-linux-{x86_64,arm64}.tar.gz` | Linux |
| `maketex_<version>-1_{amd64,arm64}.deb` | Debian, Ubuntu |
| `maketex-<version>-1.{x86_64,aarch64}.rpm` | Fedora, RHEL |
| `maketex-<version>-windows-{x86_64,arm64}.zip` | Windows |
| `SHA256SUMS.txt` | Checksums for all of the above |

Each archive holds `bin/maketex` (`bin\maketex.exe` on Windows), the licence and this README.

</details>

<details>
<summary><b>Upgrading</b></summary>

If you installed with the shell installer, the PowerShell installer or a manual download, run:

```sh
maketex update
```

Homebrew, apt and dnf installs upgrade through their package manager. `maketex update` recognises them and tells you which command to run.

</details>

Package repository hosting is graciously provided by [Cloudsmith](https://cloudsmith.com).

### Building from source

**Prerequisites:**
- **C++26 compiler**: GCC 14+ (`gcc-14` & `g++-14`), Clang 19+, or Xcode 16+ / Command Line Tools on macOS
- **CMake 3.25+** (CMake **3.29+** required when building with GCC 14 for C++26 support)
- **`make`** and **`git`** (C++ dependencies are fetched automatically via CPM on first configure; **`ninja`** is optional and used automatically when installed)
- **TeX Live / MacTeX** at runtime to compile documents and run integration/e2e tests (`make test-unit` requires no TeX install)

```sh
# macOS (with Xcode Command Line Tools installed)
brew install cmake ninja
make release && make install PREFIX=/usr/local

# Ubuntu 24.04 (apt's CMake 3.28 predates GCC 14 C++26 support)
sudo apt install gcc-14 g++-14 ninja-build git make pipx
pipx install cmake && export PATH="$HOME/.local/bin:$PATH"
make release CMAKE_EXTRA_ARGS="-DCMAKE_C_COMPILER=gcc-14 -DCMAKE_CXX_COMPILER=g++-14"
make install PREFIX="$HOME/.local" # or: sudo env "PATH=$PATH" make install PREFIX=/usr/local
```

## Quick start

```sh
cd my-paper
maketex                    # build once and publish main.pdf
maketex --preamble-cache   # cache pdflatex preamble (.fmt) for faster edits
maketex watch              # rebuild on save
maketex doctor             # check engines, tools, and packages
maketex clean              # remove aux files (keep PDF; --all removes everything)
maketex update             # upgrade to the latest release
```

## Features

- **Zero config**: finds the root `.tex` file, selects `pdflatex` / `xelatex` / `lualatex`, and runs tools until the build converges.
- **Clean project root**: stores `.aux`, `.log`, `.fls`, and `.bbl` files in `.maketex/` and copies the PDF beside your `.tex` file.
- **Fast rebuilds**: tracks inputs with BLAKE3 hashes in SQLite, skips unchanged runs, runs independent tools in parallel, and supports `-draftmode`, XeLaTeX `-no-pdf`, and `--preamble-cache`.
- **Built-in tools**: `biber`, `bibtex`, `makeindex`, `nomencl`, `makeglossaries`, `bib2gls`, `pythontex`, plus custom `[[tool]]` rules.
- **Package installs**: installs missing TeX Live packages with `tlmgr`, usually without `sudo`. [Choose](docs/USAGE.md#choose-where-packages-go) between the project, your account and the TeX installation.
- **CI ready**: outputs `--format=json`, `--format=github` PR annotations, and configurable warning policies.

## Diagnostics

`maketex` reads the TeX and tool logs and shows the file, the line, and the source. A typo in a chapter:

```text
error: chapters/methods.tex:7: Undefined control sequence \textbff
     7 | We found a \textbff{significant} difference.
  hint: check the spelling, or load the package that defines it
```

A mismatched environment:

```text
error: chapters/methods.tex:9: \begin{itemize} on input line 7 ended by \end{enumerate}
     9 | \end{enumerate}
  hint: close each environment with its own \end, innermost first
```

A package that isn't installed:

```text
error: thesis.tex:9: File `siunitx.sty' not found
     9 | \usepackage{siunitx}
  hint: install it: maketex --install-missing
```

<details>
<summary>What <code>latexmk</code> prints for the same typo: 68 lines, with the error in the middle</summary>

```text
Rc files read (in order):
  NONE
Latexmk: This is Latexmk, John Collins, 9 March 2026. Version 4.88.
Latexmk: applying rule 'pdflatex'...
Rule 'pdflatex':  Reasons for rerun
Changed files or newly in use/created:
  chapters/methods.tex
Category 'changed_user':
  chapters/methods.tex

------------
Run number 1 of rule 'pdflatex'
------------
------------
Running 'pdflatex  -interaction=nonstopmode -recorder  "thesis.tex"'
------------
This is pdfTeX, Version 3.141592653-2.6-1.40.29 (TeX Live 2026) (preloaded format=pdflatex)
 restricted \write18 enabled.
entering extended mode
(./thesis.tex
LaTeX2e <2025-11-01>
L3 programming layer <2026-01-19>
(/usr/local/texlive/2026basic/texmf-dist/tex/latex/base/article.cls
Document Class: article 2025/01/22 v1.4n Standard LaTeX document class
(/usr/local/texlive/2026basic/texmf-dist/tex/latex/base/size10.clo))
(/usr/local/texlive/2026basic/texmf-dist/tex/latex/base/makeidx.sty)
(./styles/mythesis.sty)
Writing index file thesis.idx

(/usr/local/texlive/2026basic/texmf-dist/tex/latex/l3backend/l3backend-pdftex.d
ef) (./thesis.aux) (./thesis.toc) (./chapters/intro.tex)
(./chapters/methods.tex
! Undefined control sequence.
l.7 We found a \textbff
                       {significant} difference.
) (./thesis.bbl) (./thesis.ind [1{~/Library/texlive/2026basic/texmf-v
ar/fonts/map/pdftex/updmap/pdftex.map}] [2]) (./thesis.aux) )
(see the transcript file for additional information)</usr/local/texlive/2026bas
ic/texmf-dist/fonts/type1/public/amsfonts/cm/cmbx10.pfb></usr/local/texlive/202
6basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmbx12.pfb></usr/local/texlive
/2026basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmr10.pfb></usr/local/texl
ive/2026basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmr12.pfb></usr/local/t
exlive/2026basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmr17.pfb></usr/loca
l/texlive/2026basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmti10.pfb></usr/
local/texlive/2026basic/texmf-dist/fonts/type1/public/amsfonts/cm/cmtt10.pfb>
Output written on thesis.pdf (2 pages, 89540 bytes).
Transcript written on thesis.log.
Latexmk: Getting log file 'thesis.log'
Latexmk: Examining 'thesis.fls'
Latexmk: Examining 'thesis.log'
Latexmk: Found input bbl file 'thesis.bbl'
Latexmk: Log file says output to 'thesis.pdf'
Latexmk: Index file 'thesis.idx' was written
Latexmk: Using bibtex to make bibliography file(s).
  ===Source file 'thesis.bbl' for 'pdflatex'
Latexmk: Found bibliography file(s):
  ./refs.bib
Latexmk: Errors, so I did not complete making targets
Collected error summary (may duplicate other messages):
  pdflatex: Command for 'pdflatex' gave return code 1
      Refer to 'thesis.log' and/or above output for details

Latexmk: Sometimes, the -f option can be used to get latexmk
  to try to force complete processing.
  But normally, you will need to correct the file(s) that caused the
  error, and then rerun latexmk.
  In some cases, it is best to clean out generated files before rerunning
  latexmk after you've corrected the files.
```

Both ran on [examples/thesis](examples/thesis/) after one good build, `latexmk` 4.88 with `-pdf -interaction=nonstopmode`.

</details>

<div align="center">

![maketex compiler-style diagnostics demo](docs/assets/diagnostics.gif)

</div>

## Watch mode

`maketex watch` rebuilds on save in a full-screen TUI. It uses the system's own file events: FSEvents on macOS, inotify on Linux, and directory change notifications on Windows.

<div align="center">

![maketex watch TUI demo](docs/assets/watch.gif)

</div>

## Performance

TeX does nearly all the work in a build, so on a normal build `maketex` and `latexmk` are close. `maketex` was 3-17% faster on clean builds and 2-5% faster after an edit:

| Document | Build | `maketex` | `latexmk` |
|---|---|---|---|
| [PhD thesis template](https://github.com/kks32/phd-thesis-template), 41 pages | Clean | 2.45s | 2.95s |
| | After an edit | 1.81s | 1.91s |
| [Stacks Project](https://github.com/stacks/stacks-project), algebra chapter, 466 pages | Clean | 9.72s | 10.30s |
| | After an edit | 3.28s | 3.39s |
| [The HoTT Book](https://github.com/HoTT/book), 492 pages | Clean | 17.98s | 18.51s |
| | After an edit | 9.03s | 9.23s |

The bigger gain is `--preamble-cache`, which saves TeX from loading your packages again on every run. It helps most when you load a lot of them:

| Edit that takes one TeX run | Without the cache | With it |
|---|---|---|
| One-page article with TikZ, tcolorbox, and hyperref | 0.36s | 0.10s |
| PhD thesis template, 41 pages | 0.90s | 0.61s |

It makes no useful difference to a long document with few packages, such as the Stacks Project chapter.

Medians of 5 runs (the cache: one clean build, then repeated edits) on an Apple M5 Pro with TeX Live 2026, maketex 1.5.3, and latexmk 4.88. Both tools wrote SyncTeX data. To repeat the first table, run [`scripts/fetch-realworld.sh`](scripts/fetch-realworld.sh), then [`scripts/benchmark.py`](scripts/benchmark.py).

## Comparison

| | `maketex` | `latexmk` | `tectonic` |
|---|---|---|---|
| Engines | `pdflatex`, `xelatex`, `lualatex` from your TeX installation | The same, plus latex → dvips → ps2pdf | Its own XeTeX-based engine |
| Errors | File, line, source, and install hints | TeX's own log, then a summary | File, line, and message |
| `bibtex`, `biber` | Yes | Yes | Yes (`biber` installed separately) |
| `makeindex` | Yes | Yes | [No](https://github.com/tectonic-typesetting/tectonic/issues/115) |
| `makeglossaries`, `nomencl`, `pythontex` | Built in | With rules in `.latexmkrc` | Not built in |
| Several bibliographies (`multibib`) | [Not yet](docs/next-up.md) | Yes | Yes |
| Several indexes (`imakeidx`) | Yes | Yes | No |
| Missing packages | Installs them with `tlmgr`, on TeX Live | No | Downloads them |
| Auxiliary files | Hidden in `.maketex/` | Beside the document by default | Not kept by default |
| Precompiled preamble | `--preamble-cache` (`pdflatex`) | No | No |
| Watch mode | File events | Polling (`-pvc`) | File events |
| Configuration | `maketex.toml` | `.latexmkrc` (Perl) | `Tectonic.toml` |
| Installation | Single binary | Comes with TeX Live; needs Perl | Single binary |

maketex doesn't read `.latexmkrc`. [Known gaps](docs/next-up.md) lists what else latexmk does that maketex doesn't.

## Documentation

- [Examples](examples/) — minimal, multi-chapter thesis, TikZ, XeLaTeX, and custom `[[tool]]` projects
- [Usage guide](docs/USAGE.md)
- [Editor setup](docs/editors.md) — VS Code, Neovim, Zed, Emacs, TeXstudio
- [Configuration (`maketex.toml`)](docs/configuration.md)
- [CI guide](docs/ci.md)
- [Packaging & releases](docs/packaging.md)
- [Architecture](docs/architecture.md) · [Known gaps](docs/next-up.md)

## License

[MIT](LICENSE)

# Usage Guide

`maketex` runs your TeX engine and auxiliary tools until the document converges. It skips up-to-date work and prints compiler-style errors.

```sh
maketex [build] [file.tex] [options]   # build once (default)
maketex watch   [file.tex] [options]   # rebuild on file changes
maketex clean   [file.tex] [options]   # remove generated files
maketex doctor  [file.tex] [options]   # check TeX engines, tools, and packages
maketex update  [--check] [--force]    # upgrade to the latest GitHub release
maketex version                        # print the version and platform
```

## Root document discovery

`build` and `file.tex` are optional. `maketex` picks the root file in this order:

1. The file argument (`maketex thesis` also works; `.tex` is optional).
2. `main` in [`maketex.toml`](configuration.md).
3. The `.tex` file in the current directory that starts with `\documentclass` (ignoring `subfiles` chapters). If several match, `main.tex` or `<dirname>.tex` wins.

If a file contains `% !TEX root = ../thesis.tex`, `maketex` builds that root file instead, with the root's `maketex.toml`. If the comment names a file that does not exist, `maketex` warns and builds the file you passed.

## Building

```sh
maketex thesis.tex
maketex thesis.tex --engine lualatex --synctex -o build
```

By default, build files (`.aux`, `.log`, `.fls`, `.maketex.db`) go into `.maketex/` beside your document. `maketex` copies `<job>.pdf` and `<job>.synctex.gz` back next to the `.tex` file and creates `.maketex/.gitignore`. Set `-o <dir>` (or `output-dir` in config) to keep all outputs, including the PDF, in that directory.

`maketex` records every input with `-recorder` and stores BLAKE3 hashes in `.maketex.db`. If nothing changed, the next build exits immediately (`✓ up to date`). It still lists the warnings from the build that made the PDF. Paths are stored relative to the document directory, so caches stay valid after moving the project or restoring a CI cache.

Two builds of the same document take turns. The second one says that it is waiting; `Ctrl-C` ends the wait and leaves the first build alone.

`Ctrl-C` stops a build and gives the running program two seconds to clean up. Press it again to kill the program and exit at once.

### Engine detection

Unless you pass `--engine`, `maketex` picks the engine automatically:

1. `% !TeX program = xelatex` near the top of the file. `maketex` warns about a name it does not know and goes on to the next step.
2. TeXstudio's `% !TeX TXS-program:compile = txs:///xelatex` (or a `txs:///latexmk/...` command with `-xelatex`, `-lualatex`, `-pdfxe`, or `-pdflua`).
3. Preamble packages: `luacode` / `\directlua` / TikZ `graphdrawing` → `lualatex`; `xeCJK` / `mathspec` → `xelatex`; `fontspec` / `unicode-math` / `polyglossia` → `lualatex`. Packages inside an engine test (`\ifxetex`, `\ifluatex`, `\ifxetexorluatex`, `\iftutex`, `\ifPDFTeX`, ... up to its `\fi`) don't count: a document that tests the engine already supports each one.
4. Otherwise, `pdflatex`.

If a custom class requires XeLaTeX or LuaLaTeX, `maketex` detects the failure message, retries with that engine, and saves the choice in `.maketex.db`.

### Auxiliary tools

Default roster: `biber`, `makeindex`, `nomencl`, `makeglossaries`, `bib2gls`, `pythontex`, `bibtex`.

`makeindex` runs once for each index the document makes, with the options and file names declared by `imakeidx`'s `\makeindex[...]` or the `index` package's `\newindex`. If `makeindex` leaves an entry out, such as one with more than three levels, the build shows a warning with the entry and the reason.

A tool runs only when the last pass wrote its trigger file and its inputs changed. Independent tools run in parallel. Use `--tools a,b` to override the roster, or add custom tools with `[[tool]]` in [`maketex.toml`](configuration.md).

### Missing packages

When a TeX Live package is missing, `maketex` points at the `\usepackage` line and installs missing packages in a batched `tlmgr install` call:

- **Writable TeX installation**: installs into it without asking.
- **Installation owned by root** (the default for MacTeX and BasicTeX): asks, then installs into your own tree, `TEXMFHOME`. This needs no `sudo`.

Pass `--install-missing` to skip the question, or `--no-install-missing` to turn installs off. Where `maketex` can't ask (watch mode, CI, JSON or GitHub output), it prints the install command instead.

If an install fails, the report says why and what to try next. In watch mode, `maketex` waits two minutes before it tries a failed install or package lookup again. Press `r` to try at once.

`Ctrl-C`, or `q` in watch mode, stops a running `tlmgr`. The package may then be incomplete, so `maketex` prints the command that repairs it.

After a new TeX Live release, `tlmgr` can't install packages into last year's TeX Live from the current repository. Either [upgrade TeX Live](https://tug.org/texlive/upgrade.html), or use the packages frozen for your year. For example, for 2025:

```sh
sudo tlmgr option repository https://ftp.math.utah.edu/pub/tex/historic/systems/texlive/2025/tlnet-final
```

#### Choose where packages go

Set `install-to` in [`maketex.toml`](configuration.md), or pass `--install-to`:

| Value | Packages go to | Who sees them |
|---|---|---|
| `project` | `.maketex/texmf`, beside `maketex.toml` or the document | Only `maketex` builds of this project |
| `user` | `TEXMFHOME`, such as `~/texmf` or `~/Library/texmf` | Every project, and other tools such as editors and `latexmk` |
| `system` | The TeX installation, with `sudo` if root owns it | Every user of the computer |

For example, to keep a thesis's packages with the thesis:

```toml
install-to = "project"
```

With `project`:

- Packages already in the TeX installation are still used. Only missing ones go into the project.
- Once `.maketex/texmf` exists, every build of the project uses it, even without the setting. `maketex clean --all` keeps it. To remove it, delete the folder.
- `maketex` doesn't install through links that lead out of `.maketex/texmf`.
- `.maketex` is ignored by Git, so packages aren't committed. Others who build the project download their own.
- After you upgrade TeX Live to a new year, delete `.maketex/texmf` so that the packages match it.

`tlmgr` can install some packages only into the TeX installation, mainly those that include programs, such as `minted` and `biber`. `maketex` asks before it installs one of these there, or prints the command to run.

With `user`, a package that contains fonts makes TeX Live write a font map for your account. That map hides the installation's own, so after you install fonts with `sudo tlmgr`, run `updmap-user`. `project` doesn't have this problem, because `maketex` updates the project's map.

To install into a root-owned installation without `sudo`, make it yours once: `sudo chown -R $(whoami) "$(kpsewhich -var-value=TEXMFROOT)"`.

On Debian, Fedora, and MiKTeX, `maketex` prints the matching `apt`, `dnf`, or `miktex` command.

Documents that run external programs (`minted`, `svg`) require `--shell-escape`. `maketex` never enables it automatically.

### Build options

| Flag | Description |
|---|---|
| `--jobname <name>` | Override the TeX job name (PDF and aux basename) |
| `--engine <name>` | `pdflatex`, `xelatex`, or `lualatex` (auto-detected if unset) |
| `--engine-program <bin>` | Custom engine executable |
| `--engine-opt <opt>` | Pass a raw option to the engine (repeatable) |
| `--tools a,b,c` | Replace the default auxiliary tool roster |
| `-o`, `--output-dir <dir>` | Output directory (default: `.maketex/`, PDF copied beside `.tex`) |
| `--format <fmt>` | `human` (default), `json`, or `github` (`build` only) |
| `--shell-escape` / `--no-shell-escape` | Enable `\write18` (default: off) |
| `--synctex` / `--no-synctex` | Generate SyncTeX data (default: on) |
| `--preamble-cache` / `--no-preamble-cache` | Cache compiled `pdflatex` preamble as `.fmt` (default: off). A preamble that TeX can't dump is tried again only after the preamble, a file it reads or TeX changes |
| `--halt-on-error` / `--no-halt-on-error` | Stop at the first TeX error (default: on) |
| `--warnings-as-errors` / `--no-warnings-as-errors` | Fail build on warnings (default: off) |
| `--max-passes <n>` | Maximum engine passes (default: `8`) |
| `--timeout <seconds>` | Kill any engine or tool run after `<seconds>` |
| `--install-missing` / `--no-install-missing` | Auto-install missing TeX Live packages (default: on) |
| `-v`, `--verbose` | List every diagnostic, repeats and all box warnings included, with raw log context. Also print the config file in use and where each setting came from (on stderr) |
| `--plain` | Disable terminal colors and styling |
| `--config <path>` / `--no-config` | Use a specific config file or ignore config files |

### Coming from latexmk

`maketex` does not accept `latexmk`'s options. If you pass a common one, it names the equivalent and exits with code `2`:

| latexmk | maketex |
|---|---|
| `-pdf` | Not needed |
| `-xelatex`, `-lualatex` | `--engine xelatex`, `--engine lualatex` |
| `-pvc` | `maketex watch` |
| `-c`, `-C` | `maketex clean`, `maketex clean --all` |
| `-outdir=build` | `-o build` |
| `-shell-escape` | `--shell-escape` |
| `-f` | `--no-halt-on-error` |
| `-g` | `maketex clean`, then `maketex` |
| `-interaction=...` | Not needed: `maketex` never stops to ask |

### Exit codes

| Code | Meaning |
|---|---|
| `0` | Success (or `--help` / `--version`) |
| `1` | Build failed (TeX or tool error, or did not converge) |
| `2` | Usage error (bad flag, invalid config, missing input file) |
| `3` | Environment error (missing engine/tool, filesystem or DB error) |
| `130`, `143` | Stopped by `SIGINT` or `SIGTERM` (also stops child processes) |

## Watching

```sh
maketex watch thesis.tex
```

`maketex watch` builds once, then watches all recorded source files (`.tex`, `.bib`, figures, preamble inputs) with FSEvents on macOS, inotify on Linux, and directory change notifications on Windows. Generated files like `.aux` are ignored so builds never loop. After a build fails because of a missing file, creating that file beside the document starts a new build. This includes local `.sty` and `.cls` files.

TUI keys:

| Key | Action |
|---|---|
| `q` / `Ctrl-C` | Quit and stop any running build |
| `r` | Run the engine and tools again, even when everything is up to date |
| `v` | Toggle raw log context |
| `↑` `↓`, `Page Up` / `Page Down`, `Home` / `End`, mouse wheel | Scroll the diagnostics |

Pass `--no-tui` to print one report per build instead of the full-screen UI. Pass `--interval-ms <n>` to adjust the fallback poll interval (default: `300`).

## Doctor

```sh
maketex doctor
maketex doctor thesis.tex
maketex doctor thesis.tex --install-missing
```

Lists the config file in use, the settings that are not at their defaults and what set them, and your TeX distribution, engines, and tools. With a `.tex` file, also checks its class, packages, required tools, and whether `--shell-escape` is needed. Also checks the engine program and the `[[tool]]` programs your configuration names. A missing `[[tool]]` program is a warning until the document has made a file that triggers the tool.

Exits `0` if everything needed is installed, or `3` otherwise. Warnings are counted in the last line and don't change the exit code.

With `--install-missing`, it first installs what the document lacks, the same way a build does, and says why if it can't. This needs a document.

## Updating

```sh
maketex update           # install the latest release over this binary
maketex update --check   # report whether a newer release exists
maketex update --force   # reinstall the latest release even if up to date
```

Downloads the release archive for your platform from [GitHub Releases](https://github.com/sean-stapleton-doyle/maketex/releases), checks it against the release's `SHA256SUMS.txt`, and atomically replaces the running `maketex` (symlinks are followed). Needs `curl`, `tar`, and `sha256sum` or `shasum`. If the binary's directory is not writable, run `sudo maketex update`.

`maketex update` refuses to replace a binary that a package manager owns (Homebrew, Nix, or the `.deb`/`.rpm`/AUR packages in `/usr/bin`) and names the command to use instead. Exits `0` on success or when already up to date, and `3` if the update failed. On failure, the installed binary is unchanged. On a terminal, the download shows how much has arrived.

## Version

```sh
maketex version     # maketex 1.1.0 (macos-arm64)
maketex --version   # 1.1.0
```

`maketex version` prints the version and the platform the binary was built for; include it in bug reports. `maketex --version` prints only the version number, for scripts.

## Cleaning

```sh
maketex clean thesis.tex            # remove aux files, keep PDF
maketex clean thesis.tex --all      # also remove PDF, SyncTeX, and .maketex/
maketex clean thesis.tex --dry-run  # preview files without deleting
```

Never deletes `.tex` source files. If the document is being built, `clean` waits for the build to finish. Exits `3` if a file could not be removed. Add extra extensions under `[clean] extra-extensions` in [`maketex.toml`](configuration.md).

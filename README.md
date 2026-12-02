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


A fast, zero-config C++ replacement for `latexmk`. Run `maketex` in any LaTeX folder, no flags or setup needed. If you need a custom workflow, or want to see what `maketex` is capable of, please see [examples/](examples/) for multi-chapter projects, custom tools, and advanced configs.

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

Windows 10 and 11, on x64 or ARM64. The PowerShell installer `maketex.exe` to `%LOCALAPPDATA%\Programs\maketex\bin` and adds that folder to your user `PATH`.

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
maketex watch              # rebuild on save (kqueue / inotify)
maketex doctor             # check engines, tools, and packages
maketex clean              # remove aux files (keep PDF; --all removes everything)
maketex update             # upgrade to the latest release
```

## Features

- **Zero config**: finds the root `.tex` file, selects `pdflatex` / `xelatex` / `lualatex`, and runs tools until the build converges.
- **Clean project root**: stores `.aux`, `.log`, `.fls`, and `.bbl` files in `.maketex/` and copies the PDF beside your `.tex` file.
- **Fast rebuilds**: tracks inputs with BLAKE3 hashes in SQLite, skips unchanged runs, runs independent tools in parallel, and supports `-draftmode`, XeLaTeX `-no-pdf`, and `--preamble-cache`.
- **Built-in tools**: `biber`, `bibtex`, `makeindex`, `nomencl`, `makeglossaries`, `bib2gls`, `pythontex`, plus custom `[[tool]]` rules.
- **Auto-install**: installs missing TeX Live packages in one batched `tlmgr` call.
- **CI ready**: outputs `--format=json`, `--format=github` PR annotations, and configurable warning policies.

## Diagnostics

`maketex` parses TeX and tool logs to show the exact file, line, and source snippet:

<div align="center">

![maketex compiler-style diagnostics demo](docs/assets/diagnostics.gif)

</div>

## Watch mode

`maketex watch` uses native OS events (`kqueue` / `inotify`) to rebuild on save in a full-screen TUI:

<div align="center">

![maketex watch TUI demo](docs/assets/watch.gif)

</div>

## Comparison

| Feature | `maketex` | `latexmk` | `tectonic` |
|---|---|---|---|
| Standard TeX Live (`pdflatex`, `xelatex`, `lualatex`) | Yes | Yes | Custom XeTeX engine |
| Full tool ecosystem (`minted`, `pythontex`, `biber`, TikZ) | Yes | Yes | Partial |
| Hidden aux directory by default | Yes (`.maketex/`) | No | Yes |
| Compiler-style diagnostics | Yes | Raw TeX log | Improved |
| Content-hash cache + parallel tools | Yes | MD5, sequential | Content-based |
| Precompiled preamble `.fmt` cache | Yes | No | No |
| Native file watch (`kqueue` / `inotify`) | Yes | Polling (`-pvc`) | No |
| Runtime dependency | Single binary | Perl | Single binary |

## Documentation

- [Examples](examples/) — minimal, multi-chapter thesis, TikZ, XeLaTeX, and custom `[[tool]]` projects
- [Usage guide](docs/USAGE.md)
- [Editor setup](docs/editors.md) — VS Code, Neovim, Zed, Emacs, TeXstudio
- [Configuration (`maketex.toml`)](docs/configuration.md)
- [CI guide](docs/ci.md)
- [Packaging & releases](docs/packaging.md)
- [Architecture](docs/architecture.md) · [Roadmap](docs/next-up.md)

## License

[MIT](LICENSE)

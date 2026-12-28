# Configuration (`maketex.toml`)

Use `maketex.toml` to store per-project build defaults.

## Discovery & precedence

1. `--config <path>` uses that exact file.
2. Otherwise, `maketex` walks up from the document directory (or current directory) and uses the first `maketex.toml` it finds. For a chapter with `% !TEX root`, it starts at the root document's directory. It stops at `.git`, `.hg`, or `.svn`, and never reads `$HOME/maketex.toml`.
3. `--no-config` ignores config files.

Precedence per field: **CLI flag > config value > built-in default.** If `--engine` names a different engine than `engine` does, `engine-args.program` is not used, because it is for the engine in the config. `engine-args.extra-options` still applies.

To see which file is in use and where each setting came from, run `maketex doctor`, or build with `--verbose`.

Relative paths in `maketex.toml` resolve against the config file's directory. Unknown keys and unknown diagnostic categories emit a warning. Invalid types or values fail the build: values are not converted, so `synctex = 0` is an error.

## Trust

`maketex` trusts a project's `maketex.toml` the way `make` trusts a Makefile. A `[[tool]]` entry runs its command, `shell-escape = true` lets the document run commands, and `output-dir` can name any directory. Build a project you got from someone else only if you would run its Makefile.

## Full schema

All keys are optional. Values below are examples.

```toml
# Default root document when running `maketex` with no file argument
main = "thesis.tex"

# Override output PDF and aux basename
jobname = "thesis-final"

# "pdflatex", "xelatex", or "lualatex" (default: auto-detected)
engine = "lualatex"

# Build directory (default: ".maketex", with PDF copied beside the .tex file).
# Setting an explicit path keeps all outputs, including the PDF, inside it.
output-dir = "build"

# Replace the default tool roster:
# ["biber", "makeindex", "nomencl", "makeglossaries", "bib2gls", "pythontex", "bibtex"]
tools = ["biber", "makeindex"]

# Extra kpathsea search paths (trailing "//" searches recursively)
texinputs = ["styles//", "../common"]
bibinputs = ["../bib"]
bstinputs = ["styles"]
indexstyle = ["styles"]

shell-escape = false    # default: false
synctex = true          # default: true
preamble-cache = false  # cache pdflatex preamble as .fmt (default: false)
halt-on-error = true    # default: true
max-passes = 8          # default: 8
timeout = 300           # per-process timeout in seconds (default: none)
install-missing = true  # default: true (explicit true skips the question)
install-to = "project"  # or "user", "system" (default: system if writable, else user)

[engine-args]
program = "lualatex-dev"
extra-options = ["-cnf-line=max_print_line=1000"]

[env]
TEXMFHOME = "/path/to/texmf"

# Ignore volatile lines when hashing files (ECMAScript regex per extension)
[content-filters]
aux = "^\\\\myVolatileStamp\\{"

[diagnostics]
warnings-as-errors = false
fail-on = ["undefined-citation", "undefined-reference"]
ignore = ["overfull-hbox", "underfull-hbox"]

# Custom auxiliary tools (repeatable). Placeholders: $job, $outdir, $sourcedir
[[tool]]
name = "sort-items"
command = ["sort", "-o", "$job.sorted", "$job.items"]
triggers = [".items"]   # runs when the document writes <jobname>.items
outputs = [".sorted"]   # the build warns if the tool writes none of them
working-dir = "output"  # "output" (default) or "source"

[watch]
interval-ms = 300       # fallback poll interval (default: 300)
extra-paths = ["figures"]

[clean]
extra-extensions = [".tikz-cache"]
```

`maketex` runs a `[[tool]]` command without a shell, so wildcards such as `*` are passed to the program as they are. To use shell features, make the shell the command, as the [custom tool example](../examples/custom-tool/maketex.toml) does. `triggers` and `outputs` are added to the job name: `.items` means `<jobname>.items`, and does not match `<jobname>-1.items`.

`fail-on` and `ignore` take the category names listed in [CI Integration](ci.md#json---formatjson).

## Config-to-flag reference

| Config key | CLI flag |
|---|---|
| `main` | positional `file` |
| `jobname` | `--jobname` |
| `engine` | `--engine` |
| `engine-args.program` | `--engine-program` |
| `engine-args.extra-options` | `--engine-opt` (repeatable) |
| `tools` | `--tools a,b,c` |
| `output-dir` | `-o` / `--output-dir` |
| `shell-escape` | `--shell-escape` / `--no-shell-escape` |
| `synctex` | `--synctex` / `--no-synctex` |
| `preamble-cache` | `--preamble-cache` / `--no-preamble-cache` |
| `halt-on-error` | `--halt-on-error` / `--no-halt-on-error` |
| `max-passes` | `--max-passes` |
| `timeout` | `--timeout` |
| `install-missing` | `--install-missing` / `--no-install-missing` |
| `install-to` | `--install-to` |
| `diagnostics.warnings-as-errors` | `--warnings-as-errors` / `--no-warnings-as-errors` |
| `watch.interval-ms` | `--interval-ms` (`watch`) |

Config-only keys: `texinputs`, `bibinputs`, `bstinputs`, `indexstyle`, `env`, `content-filters`, `diagnostics.fail-on`, `diagnostics.ignore`, `[[tool]]`, `watch.extra-paths`, `clean.extra-extensions`.

CLI-only flags: `--verbose`, `--plain`, `--format`, `--config`, `--no-config`, `--no-tui`, `--all`, `--dry-run`.

# CI Integration

## GitHub Actions example

```yaml
jobs:
  paper:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v7
      - uses: actions/cache@v6
        with:
          path: paper/.maketex
          key: maketex-${{ runner.os }}-${{ hashFiles('paper/**/*.tex', 'paper/**/*.bib') }}
          restore-keys: maketex-${{ runner.os }}-
      # Install TeX Live or run inside a TeX Live container
      - run: maketex build paper/main.tex --format=github
      - uses: actions/upload-artifact@v7
        with:
          name: paper
          path: paper/main.pdf
```

## Caching `.maketex/`

Cache the `.maketex/` folder beside your root `.tex` file. It holds the SQLite state database and aux files.

- **Path-portable**: paths are stored relative to the document directory, so a restored cache hits even at a different checkout path.
- **mtime-independent**: `maketex` verifies BLAKE3 content hashes after a fresh checkout and exits `up to date` if files match.
- **Self-invalidating**: changing `maketex` version, engine, tools, or flags automatically resets the database to a clean rebuild. Include the TeX Live version in your cache key if TeX Live upgrades should trigger a rebuild.

## Output formats

### GitHub PR annotations (`--format=github`)

Emits `::error` and `::warning` workflow commands (`::error file=chapters/ch1.tex,line=12,title=LaTeX::...`) that show inline on pull request diffs.

### JSON (`--format=json`)

Prints one JSON object on stdout (notices go to stderr):

```json
{
  "formatVersion": 1,
  "success": false,
  "upToDate": false,
  "passes": 1,
  "error": "latex exited with code 1",
  "errorKind": "engine-failed",
  "document": "/work/paper/main.tex",
  "engine": "pdflatex",
  "engineReason": null,
  "pdf": null,
  "diagnostics": [
    {
      "severity": "error",
      "file": "chapters/ch1.tex",
      "path": "/work/paper/chapters/ch1.tex",
      "line": 12,
      "message": "Undefined control sequence \\foobar",
      "category": "undefined-macro",
      "context": "…",
      "hint": "check the spelling, or load the package that defines it"
    }
  ]
}
```

`errorKind` says why the build failed. Match on it, not on `error`. It is `null` for a build that succeeded, or one of these:

- `engine-failed`, `tool-failed`: the engine or a tool reported an error or crashed.
- `missing-program`: the engine or a tool is not installed.
- `timeout`, `cancelled`: a program ran longer than `timeout`, or the build was interrupted.
- `not-converged`: the output still changed after `max-passes` passes.
- `diagnostic-policy`: `fail-on` or `--warnings-as-errors` turned a warning into an error.
- `unreadable-file`, `environment`: maketex could not read a file, or could not use its state database or the output directory.
- `outside-project`, `invalid-options`: only programs that use maketex as a library get these.

In a diagnostic, match on the stable `category` field, not on `message`:

- **References and labels**: `undefined-citation`, `undefined-reference`, `duplicate-label`.
- **Errors in the source**: `undefined-macro`, `undefined-environment`, `mismatched-environment`, `runaway-argument` (usually a `{` that is never closed), `extra-brace`, `math-mode`, `misplaced-alignment`, `option-clash`, `missing-begin-document`, `missing-end-document`, `lua`.
- **Files and fonts**: `missing-file`, `missing-font`, `missing-glyph`, `unreadable-file`, `unsupported-graphics`, `unsupported-character`, `invalid-utf8`.
- **Other messages from LaTeX**: `package`, `class`, `font`, `pdftex`, `shell-escape-required`, `overfull-hbox`, `overfull-vbox`, `underfull-hbox`, `underfull-vbox`.
- **Tools**: `missing-tool`, `index-entry` (makeindex left out or questioned an entry), `missing-output` (a `[[tool]]` wrote none of its declared `outputs`), `version-mismatch` (biber and biblatex do not fit together).
- **The build**: `not-converged`, `crash`, `timeout`, `cancelled`, `no-output`, `publish`, `install`, `environment`.

Other messages have an empty category. `maketex` warns if `fail-on` or `ignore` in `maketex.toml` names a category that is not in this list.

A run that finds everything up to date repeats the warnings of the build that made the PDF, in every format, so `--warnings-as-errors` and `fail-on` give the same answer each time.

Exit codes: `0` success, `1` build failed, `2` usage/config error, `3` environment error. `maketex clean` returns `3` when it cannot remove a file.

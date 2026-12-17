#!/usr/bin/env python3
"""Time maketex against latexmk on real documents.

Fetch the documents first (scripts/fetch-realworld.sh), then:

    scripts/benchmark.py --maketex build-release/cli/maketex
    scripts/benchmark.py --runs 10 stacks-algebra

Each run works on a fresh copy of the document and times three builds:

    clean      no auxiliary files
    edit       one sentence added before \\end{document}
    unchanged  nothing changed since the last build

The tools take turns, so a machine that slows down slows both. The table
shows medians. Both tools are asked for the same output: latexmk gets
-synctex=1, which maketex does by default, and a rule for nomencl, which it
does not know. It runs with -norc, so a personal or project latexmkrc cannot
change what it does. Every build must succeed, and both tools must produce the
same number of pages, or the script stops.

Every package the documents load must already be installed: maketex runs with
--no-install-missing.
"""

import argparse
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REALWORLD = ROOT / "testdata" / "realworld"

# name: (root file, file that holds \end{document}, files the project's own
# Makefile would generate)
DOCUMENTS = {
    "kks32-thesis": ("thesis.tex", "thesis.tex", {}),
    "stacks-algebra": ("algebra.tex", "algebra.tex", {}),
    "hott-book": ("hott-online.tex", "main.tex",
                  {"version.tex": "\\newcommand{\\OPTversion}{benchmark}\n"}),
}
SCENARIOS = ("clean", "edit", "unchanged")
LEFTOVERS = (".aux", ".bbl", ".blg", ".fdb_latexmk", ".fls", ".idx", ".ilg", ".ind", ".log",
             ".nlo", ".nls", ".out", ".toc", ".lof", ".lot")
NOMENCL_RULE = (
    "add_cus_dep('nlo', 'nls', 0, 'nomencl');"
    "sub nomencl { return system(qq(makeindex -s nomencl.ist -o \"$_[0].nls\" \"$_[0].nlo\")); }"
)


def run(command, cwd):
    start = time.perf_counter()
    result = subprocess.run(command, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=False)
    elapsed = time.perf_counter() - start
    if result.returncode != 0:
        tail = result.stdout.decode("utf-8", "replace")[-2000:]
        sys.exit(f"{' '.join(map(str, command))} failed in {cwd}:\n{tail}")
    return elapsed


def page_count(directory, job):
    """The page count TeX wrote to its log, wherever the tool keeps it."""
    for log in (directory / f"{job}.log", directory / ".maketex" / f"{job}.log"):
        if log.is_file():
            # TeX breaks log lines at 79 columns.
            text = log.read_text("latin-1").replace("\n", "")
            if match := re.search(r"Output written on .*?\((\d+) pages?", text):
                return int(match[1])
    return None


def prepare(name, destination):
    root, last, generated = DOCUMENTS[name]
    shutil.copytree(REALWORLD / name, destination)
    job = Path(root).stem
    for path in destination.rglob("*"):
        if path.is_file() and path.suffix in LEFTOVERS and path.stem == job:
            path.unlink()
    (destination / f"{job}.pdf").unlink(missing_ok=True)
    for file, text in generated.items():
        (destination / file).write_text(text)
    return root, last, job


def add_sentence(path):
    text = path.read_bytes()
    end = text.rindex(b"\\end{document}")
    path.write_bytes(text[:end] + b"\nOne more sentence.\n" + text[end:])


def measure(command, name):
    """Seconds per scenario, and the page count, for one tool and document."""
    with tempfile.TemporaryDirectory(prefix="maketex-benchmark-") as scratch:
        directory = Path(scratch).resolve() / name
        root, last, job = prepare(name, directory)
        times = {"clean": run([*command, root], directory)}
        pages = page_count(directory, job)
        add_sentence(directory / last)
        times["edit"] = run([*command, root], directory)
        times["unchanged"] = run([*command, root], directory)
        return times, pages


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("documents", nargs="*", metavar="DOCUMENT",
                        help=f"which to build (default: {' '.join(DOCUMENTS)})")
    parser.add_argument("--maketex", default=shutil.which("maketex"), help="the maketex to time")
    parser.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    if not args.maketex:
        sys.exit("no maketex on PATH; pass --maketex")
    if unknown := set(args.documents) - set(DOCUMENTS):
        sys.exit(f"unknown document: {', '.join(sorted(unknown))}")

    tools = {
        "maketex": [os.path.abspath(args.maketex), "build", "--no-install-missing"],
        "latexmk": ["latexmk", "-norc", "-e", NOMENCL_RULE, "-pdf", "-synctex=1",
                    "-interaction=nonstopmode"],
    }
    print("| Document | Pages | Build | maketex | latexmk |\n|---|---|---|---|---|")
    for name in args.documents or DOCUMENTS:
        if not (REALWORLD / name).is_dir():
            sys.exit(f"{name} is missing: run scripts/fetch-realworld.sh {name}")
        samples = {tool: {s: [] for s in SCENARIOS} for tool in tools}
        pages = {}
        for i in range(args.runs):
            for tool, command in tools.items():
                times, pages[tool] = measure(command, name)
                for scenario in SCENARIOS:
                    samples[tool][scenario].append(times[scenario])
                print(f"{name} run {i + 1}/{args.runs} {tool}: "
                      + ", ".join(f"{s} {times[s]:.3f}s" for s in SCENARIOS),
                      file=sys.stderr, flush=True)
            if len(set(pages.values())) != 1:
                sys.exit(f"{name}: the tools disagree on the page count: {pages}")
        for scenario in SCENARIOS:
            mine, theirs = (statistics.median(samples[t][scenario]) for t in tools)
            print(f"| {name} | {pages['maketex']} | {scenario} | {mine:.2f}s | {theirs:.2f}s |",
                  flush=True)


if __name__ == "__main__":
    main()

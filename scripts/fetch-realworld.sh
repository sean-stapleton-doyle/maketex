#!/bin/sh
# Download the real-world LaTeX projects listed in testdata/realworld.tsv,
# each pinned to its commit, into testdata/realworld/<name> (gitignored).
#
# Usage:
#   scripts/fetch-realworld.sh            # every project
#   scripts/fetch-realworld.sh NAME...    # only these
#   scripts/fetch-realworld.sh --list     # show names, roots, and notes
#
# Each fetch is shallow (one commit, no history), and projects with sparse
# patterns download only the files they need. The git metadata is then
# deleted, so a project takes only the disk space of its files; the pinned
# commit is recorded in <name>/.realworld-commit. Re-running skips projects
# already at their pinned commit and replaces the rest.

set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MANIFEST="$ROOT/testdata/realworld.tsv"
DEST="${REALWORLD_DIR:-$ROOT/testdata/realworld}"

entries() {
    grep -v '^#' "$MANIFEST" | tail -n +2
}

if [ "${1:-}" = "--list" ]; then
    entries | awk -F '\t' '{ printf "%-30s %-34s %s%s\n", $1, $4, ($6 == "-" ? "" : $6 "; "), $7 }'
    exit 0
fi
if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
    sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
fi

for want in "$@"; do
    if ! entries | cut -f1 | grep -qx "$want"; then
        echo "error: no project named '$want' in testdata/realworld.tsv (see --list)" >&2
        exit 2
    fi
done

# selected NAME [WANTED...]: true when no names were asked for, or NAME was.
selected() {
    name=$1
    shift
    [ $# -eq 0 ] && return 0
    for want in "$@"; do
        [ "$want" = "$name" ] && return 0
    done
    return 1
}

mkdir -p "$DEST"
failed=""
tab="$(printf '\t')"

# Read from a file descriptor other than stdin so git cannot consume the list.
entries >"$DEST/.manifest"
while IFS="$tab" read -r name repo commit root sparse env notes <&3; do
    if ! selected "$name" "$@"; then
        continue
    fi
    dir="$DEST/$name"
    stamp="$dir/.realworld-commit"

    if [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$commit" ]; then
        echo "==> $name: up to date ($(printf '%.12s' "$commit"))"
        continue
    fi
    if [ -e "$dir" ] && [ ! -f "$stamp" ]; then
        echo "error: $dir was not made by this script; remove it and re-run" >&2
        failed="$failed $name"
        continue
    fi

    echo "==> $name: fetching $repo at $(printf '%.12s' "$commit")"
    staging="$DEST/.$name.partial"
    rm -rf "$staging"
    if (
        set -e
        git init -q "$staging"
        git -C "$staging" remote add origin "https://github.com/$repo.git"
        if [ "$sparse" != "-" ]; then
            # Split the comma list into arguments without glob-expanding "/*".
            set -f
            # shellcheck disable=SC2086
            (IFS=,; git -C "$staging" sparse-checkout set --no-cone $sparse)
            set +f
        fi
        git -C "$staging" fetch --depth 1 --filter=blob:none --progress origin "$commit"
        git -C "$staging" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
        [ -f "$staging/$root" ] || {
            echo "error: root file $root is missing from $name" >&2
            exit 1
        }
        rm -rf "$staging/.git"
        printf '%s\n' "$commit" >"$staging/.realworld-commit"
        rm -rf "$dir"
        mv "$staging" "$dir"
    ); then
        echo "    $(du -sh "$dir" | cut -f1) in $dir"
        if [ "$env" = "-" ]; then
            echo "    build: maketex $root   ($notes)"
        else
            echo "    build: $env maketex $root   ($notes)"
        fi
    else
        rm -rf "$staging"
        failed="$failed $name"
    fi
done 3<"$DEST/.manifest"
rm -f "$DEST/.manifest"

if [ -n "$failed" ]; then
    echo "error: could not fetch:$failed" >&2
    exit 1
fi
echo "Done. Projects are in $DEST"

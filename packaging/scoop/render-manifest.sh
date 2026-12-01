#!/bin/sh
# Render bucket/maketex.json for Scoop from a release version and SHA256SUMS.txt.
#
# Usage:
#   packaging/scoop/render-manifest.sh <version> <path/to/SHA256SUMS.txt>

set -eu

if [ $# -ne 2 ]; then
    echo "usage: $0 <version> <SHA256SUMS.txt>" >&2
    exit 1
fi

VERSION="${1#v}"
SUMS_FILE="$2"
REPO="sean-stapleton-doyle/maketex"
BASE_URL="https://github.com/${REPO}/releases/download/v${VERSION}"

sha_for() {
    file="maketex-${VERSION}-$1.zip"
    sha="$(awk -v f="$file" '$2 == f { print $1; exit }' "$SUMS_FILE")"
    if [ -z "$sha" ]; then
        echo "error: checksum for ${file} not found in ${SUMS_FILE}" >&2
        exit 1
    fi
    printf '%s' "$sha"
}

SHA_X86_64="$(sha_for windows-x86_64)"
SHA_ARM64="$(sha_for windows-arm64)"

# checkver/autoupdate let `scoop` itself (and Scoop's excavator bots) find
# new releases; release.yml also rewrites this file on every tag.
cat <<EOF
{
    "version": "${VERSION}",
    "description": "A fast, zero-config replacement for latexmk",
    "homepage": "https://github.com/${REPO}",
    "license": "MIT",
    "notes": "maketex needs a TeX distribution: install TeX Live or MiKTeX separately.",
    "architecture": {
        "64bit": {
            "url": "${BASE_URL}/maketex-${VERSION}-windows-x86_64.zip",
            "hash": "${SHA_X86_64}",
            "extract_dir": "maketex-${VERSION}-windows-x86_64"
        },
        "arm64": {
            "url": "${BASE_URL}/maketex-${VERSION}-windows-arm64.zip",
            "hash": "${SHA_ARM64}",
            "extract_dir": "maketex-${VERSION}-windows-arm64"
        }
    },
    "bin": "bin\\\\maketex.exe",
    "checkver": "github",
    "autoupdate": {
        "architecture": {
            "64bit": {
                "url": "https://github.com/${REPO}/releases/download/v\$version/maketex-\$version-windows-x86_64.zip",
                "extract_dir": "maketex-\$version-windows-x86_64"
            },
            "arm64": {
                "url": "https://github.com/${REPO}/releases/download/v\$version/maketex-\$version-windows-arm64.zip",
                "extract_dir": "maketex-\$version-windows-arm64"
            }
        },
        "hash": {
            "url": "\$baseurl/SHA256SUMS.txt"
        }
    }
}
EOF

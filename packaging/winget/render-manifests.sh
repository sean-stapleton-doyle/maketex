#!/bin/sh
# Render the WinGet manifests for a release: the version, installer, and
# default-locale files microsoft/winget-pkgs expects, written under
# <out-dir>/manifests/s/SeanStapletonDoyle/maketex/<version>/.
#
# Usage:
#   packaging/winget/render-manifests.sh <version> <path/to/SHA256SUMS.txt> <out-dir>

set -eu

if [ $# -ne 3 ]; then
    echo "usage: $0 <version> <SHA256SUMS.txt> <out-dir>" >&2
    exit 1
fi

VERSION="${1#v}"
SUMS_FILE="$2"
OUT_DIR="$3"
REPO="sean-stapleton-doyle/maketex"
BASE_URL="https://github.com/${REPO}/releases/download/v${VERSION}"
ID="SeanStapletonDoyle.maketex"
MANIFEST_VERSION="1.10.0"
DIR="${OUT_DIR}/manifests/s/SeanStapletonDoyle/maketex/${VERSION}"

# WinGet compares hashes case-insensitively but its own tools write them
# upper-case; matching that keeps diffs against winget-pkgs clean.
sha_for() {
    file="maketex-${VERSION}-$1.zip"
    sha="$(awk -v f="$file" '$2 == f { print $1; exit }' "$SUMS_FILE")"
    if [ -z "$sha" ]; then
        echo "error: checksum for ${file} not found in ${SUMS_FILE}" >&2
        exit 1
    fi
    printf '%s' "$sha" | tr '[:lower:]' '[:upper:]'
}

SHA_X86_64="$(sha_for windows-x86_64)"
SHA_ARM64="$(sha_for windows-arm64)"

mkdir -p "$DIR"

cat > "${DIR}/${ID}.yaml" <<YAML
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.version.${MANIFEST_VERSION}.schema.json
PackageIdentifier: ${ID}
PackageVersion: ${VERSION}
DefaultLocale: en-US
ManifestType: version
ManifestVersion: ${MANIFEST_VERSION}
YAML

# A zip holding one portable exe: WinGet unpacks it and puts `maketex` on
# PATH. The exe's folder inside the zip differs per architecture, so the
# nested file is given per installer.
cat > "${DIR}/${ID}.installer.yaml" <<YAML
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.installer.${MANIFEST_VERSION}.schema.json
PackageIdentifier: ${ID}
PackageVersion: ${VERSION}
InstallerType: zip
NestedInstallerType: portable
Commands:
- maketex
ReleaseDate: $(date -u +%Y-%m-%d)
Installers:
- Architecture: x64
  NestedInstallerFiles:
  - RelativeFilePath: maketex-${VERSION}-windows-x86_64\\bin\\maketex.exe
    PortableCommandAlias: maketex
  InstallerUrl: ${BASE_URL}/maketex-${VERSION}-windows-x86_64.zip
  InstallerSha256: ${SHA_X86_64}
- Architecture: arm64
  NestedInstallerFiles:
  - RelativeFilePath: maketex-${VERSION}-windows-arm64\\bin\\maketex.exe
    PortableCommandAlias: maketex
  InstallerUrl: ${BASE_URL}/maketex-${VERSION}-windows-arm64.zip
  InstallerSha256: ${SHA_ARM64}
ManifestType: installer
ManifestVersion: ${MANIFEST_VERSION}
YAML

cat > "${DIR}/${ID}.locale.en-US.yaml" <<YAML
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.defaultLocale.${MANIFEST_VERSION}.schema.json
PackageIdentifier: ${ID}
PackageVersion: ${VERSION}
PackageLocale: en-US
Publisher: Sean Stapleton Doyle
PublisherUrl: https://github.com/sean-stapleton-doyle
PublisherSupportUrl: https://github.com/${REPO}/issues
PackageName: maketex
PackageUrl: https://github.com/${REPO}
License: MIT
LicenseUrl: https://github.com/${REPO}/blob/v${VERSION}/LICENSE
ShortDescription: A fast, zero-config replacement for latexmk.
Description: |-
  maketex builds LaTeX documents: it finds the root document and engine, runs
  bibtex, biber, makeindex and the other auxiliary tools until the document
  converges, keeps build clutter in .maketex/, and prints compiler-style
  diagnostics. It needs a TeX distribution such as TeX Live or MiKTeX.
Moniker: maketex
Tags:
- latex
- latexmk
- tex
- build-tool
ReleaseNotesUrl: https://github.com/${REPO}/releases/tag/v${VERSION}
ManifestType: defaultLocale
ManifestVersion: ${MANIFEST_VERSION}
YAML

echo "${DIR}"

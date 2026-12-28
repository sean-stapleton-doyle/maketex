# Packaging & Distribution

Pushing a `v*` tag triggers [`.github/workflows/release.yml`](../.github/workflows/release.yml). It builds release tarballs for `macos-arm64`, `macos-x86_64`, `linux-x86_64`, and `linux-arm64`, zips for `windows-x86_64` and `windows-arm64`, packages `.deb` (Debian/Ubuntu) and `.rpm` (Fedora/RHEL) via [nFPM](../packaging/nfpm/nfpm.yaml), writes `SHA256SUMS.txt`, uploads the `.deb` and `.rpm` packages to Cloudsmith's apt and dnf repositories, and renders the Homebrew, AUR, Scoop, and WinGet packages.

## Debian / Ubuntu (`.deb`) & Fedora (`.rpm`)

Built automatically on every release tag (`amd64`/`x86_64` and `arm64`/`aarch64`) and attached to [GitHub Releases](https://github.com/sean-stapleton-doyle/maketex/releases):

```sh
# Debian / Ubuntu
sudo apt install ./maketex_<version>-1_amd64.deb

# Fedora / RHEL
sudo dnf install ./maketex-<version>-1.x86_64.rpm
```

## apt and dnf repositories (Cloudsmith)

[Cloudsmith](https://cloudsmith.com) hosts the packages as signed apt and dnf/yum repositories, free under its [open-source hosting policy](https://docs.cloudsmith.com/resources/open-source-hosting-policy). The policy asks for a public repository, an open-source licence, and credit to Cloudsmith as the host, which the README's install section gives.

1. Create a Cloudsmith account and a **public, open-source** repository named `maketex`. The workspace is `seanstapletondoyle`.
2. In Cloudsmith, copy your API key and add it to `maketex` as Actions secret `CLOUDSMITH_API_KEY`.
3. Push a tag. `release.yml` calls [`cloudsmith.yml`](../.github/workflows/cloudsmith.yml), which downloads the release's `.deb` and `.rpm` files and pushes them as `any-distro/any-version`. Until the secret is set, it is skipped with a notice.

If the repository moves, set Actions variable `CLOUDSMITH_REPOSITORY` to `<workspace>/<repo>` and change the setup URLs in the README.

To upload a release made before the job existed, run **Actions > Cloudsmith upload > Run workflow** with its tag, or:

```sh
gh workflow run cloudsmith.yml -f tag=v1.3.0
```

Or by hand, without GitHub Actions:

```sh
pip install cloudsmith-cli
export CLOUDSMITH_API_KEY=...
gh release download v1.3.0 --pattern '*.deb' --pattern '*.rpm'
for f in *.deb; do cloudsmith push deb seanstapletondoyle/maketex/any-distro/any-version "$f"; done
for f in *.rpm; do cloudsmith push rpm seanstapletondoyle/maketex/any-distro/any-version "$f"; done
```

## Homebrew tap setup

1. Create a public repo named `sean-stapleton-doyle/homebrew-tap`.
2. Create a Fine-Grained PAT for that repo with **Contents: Read and write**.
3. Add it to `maketex` as Actions secret `HOMEBREW_TAP_TOKEN`.
4. Push a tag (`make tag-release VERSION=v0.2.3 PUSH=1`). CI updates `Formula/maketex.rb` automatically.

Manual render for an existing release:

```sh
curl -fsSLO https://github.com/sean-stapleton-doyle/maketex/releases/download/v0.2.2/SHA256SUMS.txt
./packaging/homebrew/render-formula.sh 0.2.2 SHA256SUMS.txt > Formula/maketex.rb
```

## Arch Linux AUR (`maketex-bin`) setup

1. Create an [aur.archlinux.org](https://aur.archlinux.org/) account and upload an Ed25519 SSH key.
2. Add the private key to `maketex` as Actions secret `AUR_SSH_PRIVATE_KEY` (optional: `AUR_GIT_NAME`, `AUR_GIT_EMAIL`).
3. Push a tag. CI updates `PKGBUILD` and `.SRCINFO` on `aur.archlinux.org/maketex-bin.git`.

Manual render for an existing release:

```sh
curl -fsSLO https://github.com/sean-stapleton-doyle/maketex/releases/download/v0.2.2/SHA256SUMS.txt
./packaging/aur/render-aur.sh 0.2.2 SHA256SUMS.txt /tmp/maketex-bin
```

## Scoop bucket setup

1. Create a public repo named `sean-stapleton-doyle/scoop-bucket`.
2. Create a Fine-Grained PAT for that repo with **Contents: Read and write**.
3. Add it to `maketex` as Actions secret `SCOOP_BUCKET_TOKEN`.
4. Push a tag. CI writes `bucket/maketex.json` in the bucket repo.

Users then run `scoop bucket add maketex https://github.com/sean-stapleton-doyle/scoop-bucket` once, and `scoop install maketex`. The manifest also carries `checkver` and `autoupdate`, so it can later be proposed to Scoop's community `extras` bucket, which would make the `bucket add` step unnecessary.

Manual render for an existing release:

```sh
curl -fsSLO https://github.com/sean-stapleton-doyle/maketex/releases/download/v1.3.0/SHA256SUMS.txt
./packaging/scoop/render-manifest.sh 1.3.0 SHA256SUMS.txt > maketex.json
```

## WinGet setup

WinGet installs from [microsoft/winget-pkgs](https://github.com/microsoft/winget-pkgs), where every version is a pull request that Microsoft's bots and moderators review. The package identifier is `SeanStapletonDoyle.maketex`.

The first version is submitted by hand, because the release job only updates a package that already exists:

1. Render the manifests for the current release:

   ```sh
   curl -fsSLO https://github.com/sean-stapleton-doyle/maketex/releases/download/v1.3.0/SHA256SUMS.txt
   ./packaging/winget/render-manifests.sh 1.3.0 SHA256SUMS.txt out
   ```

   (Every release run also uploads them as the `winget-manifests` artifact.)
2. Fork `microsoft/winget-pkgs` under your account, copy `out/manifests/s/SeanStapletonDoyle/maketex/1.3.0/` into the fork at the same path, and open a pull request. Optionally check them first on Windows with `winget validate --manifest <dir>`.
3. Once it merges, create a **classic** PAT with the `public_repo` scope (winget-releaser forks and opens PRs, which fine-grained tokens can't do on a repo you don't own) and add it to `maketex` as Actions secret `WINGET_TOKEN`.

From then on, each tag opens the update PR on `winget-pkgs` automatically. It still waits for Microsoft's review, usually a day or two, before `winget upgrade` sees it.

## Shell installer

[`scripts/install.sh`](../scripts/install.sh) downloads the matching release tarball, verifies its SHA-256 checksum, and installs `maketex` into `~/.local/bin` (or `--prefix <dir>`):

```sh
curl -fsSL https://raw.githubusercontent.com/sean-stapleton-doyle/maketex/main/scripts/install.sh | sh
```

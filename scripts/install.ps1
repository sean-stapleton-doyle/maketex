# Install the latest (or requested) prebuilt maketex for Windows from GitHub Releases.
#
# Usage, in PowerShell:
#   irm https://raw.githubusercontent.com/sean-stapleton-doyle/maketex/main/scripts/install.ps1 | iex
#
# Environment variables (or -Version / -InstallDir when run as a file):
#   MAKETEX_VERSION      Tag to install (e.g. v1.3.0); defaults to the latest release
#   MAKETEX_INSTALL_DIR  Directory for maketex.exe (default: %LOCALAPPDATA%\Programs\maketex\bin)
#
# Needs Windows 10 1803 or later, for the curl.exe that ships with it.

param(
    [string]$Version = $env:MAKETEX_VERSION,
    [string]$InstallDir = $env:MAKETEX_INSTALL_DIR
)

# Everything runs in a function and fails with `throw`: under `irm | iex`,
# `exit` would close the user's PowerShell window.
function Install-Maketex {
    param([string]$Version, [string]$InstallDir)

    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'
    $repo = 'sean-stapleton-doyle/maketex'

    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    if (-not (Test-Path $curl)) {
        throw "curl.exe not found in System32; maketex needs Windows 10 1803 or later"
    }

    # The OS's architecture, not this PowerShell's: x64 PowerShell runs
    # emulated on ARM64 Windows.
    $arch = $null
    try { $arch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() } catch { }
    if (-not $arch) { $arch = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE } }
    switch -Regex ($arch) {
        '^(Arm64|ARM64)$' { $arch = 'arm64' }
        '^(X64|AMD64)$' { $arch = 'x86_64' }
        default { throw "unsupported architecture: $arch (prebuilt binaries exist for x64 and ARM64)" }
    }
    $target = "windows-$arch"

    if (-not $Version) {
        # Follow the /releases/latest redirect, as install.sh does: no API rate limit.
        $latest = & $curl --proto '=https' --tlsv1.2 -fsSL -o NUL -w '%{url_effective}' "https://github.com/$repo/releases/latest"
        if ($LASTEXITCODE -ne 0) { throw "cannot reach github.com to find the latest release" }
        $Version = $latest.Substring($latest.LastIndexOf('/') + 1)
        if (-not $Version -or $Version -eq 'latest') { throw "cannot find the latest release tag in $latest" }
    }
    $tag = if ($Version.StartsWith('v')) { $Version } else { "v$Version" }
    $number = $tag.Substring(1)

    if (-not $InstallDir) { $InstallDir = Join-Path $env:LOCALAPPDATA 'Programs\maketex\bin' }

    $archive = "maketex-$number-$target.zip"
    $base = "https://github.com/$repo/releases/download/$tag"
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("maketex-install-" + [System.Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $tmp | Out-Null
    try {
        Write-Host "Downloading maketex $tag ($target)..."
        & $curl --proto '=https' --tlsv1.2 -fsSL -o (Join-Path $tmp $archive) "$base/$archive"
        if ($LASTEXITCODE -ne 0) { throw "download failed: $base/$archive" }
        & $curl --proto '=https' --tlsv1.2 -fsSL -o (Join-Path $tmp 'SHA256SUMS.txt') "$base/SHA256SUMS.txt"
        if ($LASTEXITCODE -ne 0) { throw "download failed: $base/SHA256SUMS.txt" }

        $expected = $null
        foreach ($line in Get-Content (Join-Path $tmp 'SHA256SUMS.txt')) {
            $parts = $line -split '\s+', 2
            if ($parts.Count -eq 2 -and $parts[1].TrimStart('*') -eq $archive) { $expected = $parts[0]; break }
        }
        if (-not $expected) { throw "$archive is not listed in SHA256SUMS.txt" }
        $actual = (Get-FileHash -Algorithm SHA256 (Join-Path $tmp $archive)).Hash.ToLowerInvariant()
        if ($actual -ne $expected.ToLowerInvariant()) {
            throw "checksum mismatch for $archive`n  expected: $expected`n  actual:   $actual"
        }

        Expand-Archive -Path (Join-Path $tmp $archive) -DestinationPath $tmp
        $exe = Join-Path $tmp "maketex-$number-$target\bin\maketex.exe"
        if (-not (Test-Path $exe)) { throw "the archive has no bin\maketex.exe" }

        New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
        $dest = Join-Path $InstallDir 'maketex.exe'
        Copy-Item -Force $exe $dest
        Write-Host "Installed maketex $(& $dest --version) to $dest"
    }
    finally {
        Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    }

    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $entries = @($userPath -split ';' | Where-Object { $_ })
    if ($entries -notcontains $InstallDir) {
        [Environment]::SetEnvironmentVariable('Path', (($entries + $InstallDir) -join ';'), 'User')
        $env:Path = "$env:Path;$InstallDir"
        Write-Host ""
        Write-Host "Added $InstallDir to your PATH. Open a new terminal to use maketex there."
    }
}

Install-Maketex -Version $Version -InstallDir $InstallDir

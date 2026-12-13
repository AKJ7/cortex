# Installs cx (and cx-registry) from a GitHub release, on Windows:
#
#   powershell -ExecutionPolicy Bypass -c "irm https://github.com/AKJ7/cortex/releases/latest/download/install.ps1 | iex"
#
# Environment:
#   CX_INSTALL_DIR       where to put the programs (default: ~\.local\bin)
#   CX_INSTALL_VERSION   a version to install, e.g. 0.1.0 (default: the latest)
#   CX_SELF_UPDATE_URL   where releases are (default: https://github.com/AKJ7/cortex/releases)
#   CX_NO_MODIFY_PATH    set to 1 to leave the user's PATH alone
#
# The archive is checked against the SHA-256 in the release's cx-release.toml. Later
# updates go through `cx self update`, which also checks the release's signature.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue' # Invoke-WebRequest is much faster without it

$base = if ($env:CX_SELF_UPDATE_URL) { $env:CX_SELF_UPDATE_URL.TrimEnd('/') } else { 'https://github.com/AKJ7/cortex/releases' }
$dir = if ($env:CX_INSTALL_DIR) { $env:CX_INSTALL_DIR } else { Join-Path $HOME '.local\bin' }
$version = if ($env:CX_INSTALL_VERSION) { $env:CX_INSTALL_VERSION.TrimStart('v') } else { '' }

$arch = switch ($env:PROCESSOR_ARCHITECTURE) {
    'AMD64' { 'x86_64' }
    'ARM64' { 'aarch64' }
    default { throw "there are no cx releases for $($env:PROCESSOR_ARCHITECTURE); build cx from source instead" }
}
$platform = "windows-$arch"

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("cx-install-" + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    $release = if ($version) { "$base/download/v$version" } else { "$base/latest/download" }
    $manifest = (Invoke-WebRequest -UseBasicParsing "$release/cx-release.toml").Content
    if ($manifest -is [byte[]]) { $manifest = [Text.Encoding]::UTF8.GetString($manifest) }

    $version = [regex]::Match($manifest, '(?m)^version = "([^"]+)"').Groups[1].Value
    $file = $null; $expected = $null
    foreach ($block in ($manifest -split '\[\[asset\]\]' | Select-Object -Skip 1)) {
        if ($block -match "(?m)^platform = `"$platform`"") {
            $file = [regex]::Match($block, '(?m)^file = "([^"]+)"').Groups[1].Value
            $expected = [regex]::Match($block, '(?m)^sha256 = "([^"]+)"').Groups[1].Value
        }
    }
    if (-not $file) { throw "cx $version has no build for $platform" }

    Write-Host "cx-install: downloading cx $version ($platform)"
    $archive = Join-Path $tmp $file
    Invoke-WebRequest -UseBasicParsing "$base/download/v$version/$file" -OutFile $archive
    $actual = (Get-FileHash -Algorithm SHA256 $archive).Hash.ToLowerInvariant()
    if ($actual -ne $expected) { throw "$file has checksum sha256:$actual, but the release says sha256:$expected" }

    Expand-Archive -Path $archive -DestinationPath (Join-Path $tmp 'unpacked')
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    foreach ($program in 'cx.exe', 'cx-registry.exe') {
        $found = Get-ChildItem -Recurse -File -Path (Join-Path $tmp 'unpacked') -Filter $program | Select-Object -First 1
        if (-not $found) { throw "$file has no $program" }
        $target = Join-Path $dir $program
        # A running cx.exe can't be overwritten, only renamed.
        if (Test-Path $target) { Move-Item -Force $target "$target.old" }
        Copy-Item $found.FullName $target
        Remove-Item -Force -ErrorAction SilentlyContinue "$target.old"
    }
    Write-Host "cx-install: installed cx $version in $dir"

    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    if (-not (($userPath -split ';') -contains $dir)) {
        if ($env:CX_NO_MODIFY_PATH -eq '1') {
            Write-Host "cx-install: $dir is not in PATH; add it to use cx"
        } else {
            [Environment]::SetEnvironmentVariable('Path', "$dir;$userPath", 'User')
            Write-Host "cx-install: added $dir to your PATH; open a new terminal to use cx"
        }
    }
    Write-Host "cx-install: for Tab completion, add this to your profile: cx completions powershell | Out-String | Invoke-Expression"
} finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmp
}

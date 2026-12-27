/**
 * @file dist.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Archives, the manifest, checksums and install scripts of `cx dist`.
 */
#include "cx/commands/dist.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <format>
#include <system_error>

namespace cx::dist {

namespace {

/** Replaces every `@KEY@` in a template. */
std::string render(std::string_view text, const std::vector<std::pair<std::string_view, std::string>>& values) {
    std::string out{text};
    for (const auto& [key, value] : values) {
        const auto marker = std::format("@{}@", key);
        for (auto at = out.find(marker); at != std::string::npos; at = out.find(marker, at + value.size())) {
            out.replace(at, marker.size(), value);
        }
    }
    return out;
}

/** The prefix of an installer's environment variables: `MY_TOOL` for `my-tool`. */
std::string env_prefix(std::string_view name) {
    std::string out = to_identifier(name);
    std::ranges::transform(out, out.begin(),
                           [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
    return out;
}

/** Whether a file was installed executable (always for Windows programs, which have no mode bits). */
bool is_executable(const std::filesystem::path& file) {
    const auto ext = file.extension().string();
    if (ext == ".exe" || ext == ".bat" || ext == ".cmd") {
        return true;
    }
#ifdef _WIN32
    // Windows' standard library reports every file as executable.
    return false;
#else
    std::error_code ec;
    const auto perms = std::filesystem::status(file, ec).permissions();
    return !ec && (perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none;
#endif
}

constexpr std::string_view kShellTemplate = R"sh(#!/bin/sh
# Installs @NAME@ from its release archives, on Linux and macOS:
#
#   curl -LsSf @URL@/latest/download/install.sh | sh
#
# Environment:
#   @PREFIX@_INSTALL_DIR       where to put the programs (default: ~/.local/bin)
#   @PREFIX@_INSTALL_VERSION   a version to install, e.g. 1.0.0 (default: the latest)
#   @PREFIX@_INSTALL_URL       where releases are (default: @URL@)
#
# The archive is checked against the SHA-256 in the release's @MANIFEST@.
# Written by `cx dist`.
set -eu

base="${@PREFIX@_INSTALL_URL:-@URL@}"
base="${base%/}"
dir="${@PREFIX@_INSTALL_DIR:-$HOME/.local/bin}"
version="${@PREFIX@_INSTALL_VERSION:-}"
version="${version#v}"

say() { printf '@NAME@-install: %s\n' "$*" >&2; }
die() { say "error: $*"; exit 1; }

case "$(uname -s)" in
    Linux) os=linux os_re='linux' ;;
    Darwin) os=macos os_re='(apple|darwin|macos)' ;;
    *) die "there are no @NAME@ releases for $(uname -s); on Windows, use install.ps1" ;;
esac
case "$(uname -m)" in
    x86_64 | amd64) arch=x86_64 arch_re='^(x86_64|amd64)-' ;;
    aarch64 | arm64) arch=aarch64 arch_re='^(aarch64|arm64)-' ;;
    *) die "there are no @NAME@ releases for $(uname -m)" ;;
esac
platform="$os-$arch"

# download URL FILE: http(s) and file:// with curl or wget, plain paths with cp.
download() {
    case "$1" in
        http://* | https://* | file://*)
            if command -v curl >/dev/null 2>&1; then
                curl --proto '=https,http,file' -fsSL "$1" -o "$2"
            elif command -v wget >/dev/null 2>&1; then
                wget -q "$1" -O "$2"
            else
                die "neither curl nor wget is installed"
            fi
            ;;
        *) cp "$1" "$2" 2>/dev/null ;;
    esac
}
sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | cut -d' ' -f1
    else
        die "neither sha256sum nor shasum is installed, so the download can't be checked"
    fi
}

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT INT TERM

if [ -n "$version" ]; then
    release="$base/download/v$version"
else
    release="$base/latest/download"
fi
download "$release/@MANIFEST@" "$tmp/@MANIFEST@" || die "found no @NAME@ release at $release"

# Every [[asset]] as "platform file sha256", one per line.
version="$(sed -n 's/^version = "\(.*\)"$/\1/p' "$tmp/@MANIFEST@" | head -n 1)"
assets="$(awk '
    function flush() { if (file != "") print platform, file, sum; platform = ""; file = ""; sum = "" }
    /^\[\[asset\]\]/ { flush() }
    /^platform = / { platform = $3 }
    /^file = / { file = $3 }
    /^sha256 = / { sum = $3 }
    END { flush() }
' "$tmp/@MANIFEST@" | tr -d '"')"
# This machine's platform, else a target triple for it (on Linux, statically linked ones first).
asset="$(printf '%s\n' "$assets" | awk -v p="$platform" '$1 == p' | head -n 1)"
if [ -z "$asset" ]; then
    matching="$(printf '%s\n' "$assets" | awk -v a="$arch_re" -v o="$os_re" '$1 ~ a && $1 ~ o')"
    asset="$(printf '%s\n' "$matching" | grep musl | head -n 1 || true)"
    [ -n "$asset" ] || asset="$(printf '%s\n' "$matching" | head -n 1)"
fi
[ -n "$asset" ] || die "@NAME@ $version has no build for $platform"
file="$(printf '%s\n' "$asset" | cut -d' ' -f2)"
expected="$(printf '%s\n' "$asset" | cut -d' ' -f3)"

say "downloading @NAME@ $version ($platform)"
download "$base/download/v$version/$file" "$tmp/$file" || die "could not download $file"
actual="$(sha256 "$tmp/$file")"
[ "$actual" = "$expected" ] || die "$file has checksum sha256:$actual, but the release says sha256:$expected"

mkdir -p "$tmp/unpacked"
tar -xzf "$tmp/$file" -C "$tmp/unpacked"
mkdir -p "$dir"
installed=0
# The programs: the executable files in the archive's top directory.
for found in $(find "$tmp/unpacked" -mindepth 2 -maxdepth 2 -type f -perm -100); do
    program="$(basename "$found")"
    chmod 755 "$found"
    # Rename into place, so a running program is never half-written.
    cp "$found" "$dir/.$program.new"
    mv -f "$dir/.$program.new" "$dir/$program"
    installed=$((installed + 1))
done
[ "$installed" -gt 0 ] || die "$file has no programs"
say "installed @NAME@ $version in $dir"

case ":$PATH:" in
    *":$dir:"*) ;;
    *) say "$dir is not in PATH; add it, e.g. with: export PATH=\"$dir:\$PATH\"" ;;
esac
)sh";

constexpr std::string_view kPowerShellTemplate = R"ps(# Installs @NAME@ from its release archives, on Windows:
#
#   powershell -ExecutionPolicy Bypass -c "irm @URL@/latest/download/install.ps1 | iex"
#
# Environment:
#   @PREFIX@_INSTALL_DIR       where to put the programs (default: ~\.local\bin)
#   @PREFIX@_INSTALL_VERSION   a version to install, e.g. 1.0.0 (default: the latest)
#   @PREFIX@_INSTALL_URL       where releases are (default: @URL@)
#   @PREFIX@_NO_MODIFY_PATH    set to 1 to leave the user's PATH alone
#
# The archive is checked against the SHA-256 in the release's @MANIFEST@.
# Written by `cx dist`.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue' # Invoke-WebRequest is much faster without it

$base = if ($env:@PREFIX@_INSTALL_URL) { $env:@PREFIX@_INSTALL_URL.TrimEnd('/') } else { '@URL@' }
$dir = if ($env:@PREFIX@_INSTALL_DIR) { $env:@PREFIX@_INSTALL_DIR } else { Join-Path $HOME '.local\bin' }
$version = if ($env:@PREFIX@_INSTALL_VERSION) { $env:@PREFIX@_INSTALL_VERSION.TrimStart('v') } else { '' }

$arch = switch ($env:PROCESSOR_ARCHITECTURE) {
    'AMD64' { 'x86_64' }
    'ARM64' { 'aarch64' }
    default { throw "there are no @NAME@ releases for $($env:PROCESSOR_ARCHITECTURE)" }
}
$platform = "windows-$arch"

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("@NAME@-install-" + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    $release = if ($version) { "$base/download/v$version" } else { "$base/latest/download" }
    $manifest = (Invoke-WebRequest -UseBasicParsing "$release/@MANIFEST@").Content
    if ($manifest -is [byte[]]) { $manifest = [Text.Encoding]::UTF8.GetString($manifest) }

    $version = [regex]::Match($manifest, '(?m)^version = "([^"]+)"').Groups[1].Value
    $file = $null; $expected = $null
    # This machine's platform, else a Windows target triple for its architecture.
    foreach ($pattern in "^$platform`$", "^$arch-.*windows") {
        foreach ($block in ($manifest -split '\[\[asset\]\]' | Select-Object -Skip 1)) {
            $name = [regex]::Match($block, '(?m)^platform = "([^"]+)"').Groups[1].Value
            if (-not $file -and $name -match $pattern) {
                $file = [regex]::Match($block, '(?m)^file = "([^"]+)"').Groups[1].Value
                $expected = [regex]::Match($block, '(?m)^sha256 = "([^"]+)"').Groups[1].Value
            }
        }
    }
    if (-not $file) { throw "@NAME@ $version has no build for $platform" }

    Write-Host "@NAME@-install: downloading @NAME@ $version ($platform)"
    $archive = Join-Path $tmp $file
    Invoke-WebRequest -UseBasicParsing "$base/download/v$version/$file" -OutFile $archive
    $actual = (Get-FileHash -Algorithm SHA256 $archive).Hash.ToLowerInvariant()
    if ($actual -ne $expected) { throw "$file has checksum sha256:$actual, but the release says sha256:$expected" }

    Expand-Archive -Path $archive -DestinationPath (Join-Path $tmp 'unpacked')
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    # The programs: the .exe files in the archive's top directory.
    $programs = Get-ChildItem -Recurse -Depth 1 -File -Filter '*.exe' -Path (Join-Path $tmp 'unpacked')
    if (-not $programs) { throw "$file has no programs" }
    foreach ($found in $programs) {
        $target = Join-Path $dir $found.Name
        # A running program can't be overwritten, only renamed.
        if (Test-Path $target) { Move-Item -Force $target "$target.old" }
        Copy-Item $found.FullName $target
        Remove-Item -Force -ErrorAction SilentlyContinue "$target.old"
    }
    Write-Host "@NAME@-install: installed @NAME@ $version in $dir"

    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    if (-not (($userPath -split ';') -contains $dir)) {
        if ($env:@PREFIX@_NO_MODIFY_PATH -eq '1') {
            Write-Host "@NAME@-install: $dir is not in PATH; add it to use @NAME@"
        } else {
            [Environment]::SetEnvironmentVariable('Path', "$dir;$userPath", 'User')
            Write-Host "@NAME@-install: added $dir to your PATH; open a new terminal to use @NAME@"
        }
    }
} finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmp
}
)ps";

} // namespace

std::string platform_name(const std::optional<std::string>& triple) {
    if (triple) {
        return *triple;
    }
    if (const auto host = provision::host_platform()) {
        return std::string{*host};
    }
    const auto host = cfg::host();
    return std::format("{}-{}", host.os, host.arch);
}

bool for_windows(const std::optional<std::string>& triple) {
    return (triple ? cfg::from_triple(*triple) : cfg::host()).os == "windows";
}

std::string archive_name(std::string_view name, std::string_view version, std::string_view platform, bool zip) {
    return std::format("{}-{}-{}{}", package_file_name(name), version, platform, zip ? ".zip" : ".tar.gz");
}

Result<std::string> pack(const std::vector<File>& files, std::string_view top, bool zip, std::int64_t mtime) {
    if (zip) {
        std::vector<zip::File> entries;
        for (const auto& f : files) {
            entries.push_back(
                {.path = std::format("{}/{}", top, f.path), .content = f.content, .executable = f.executable});
        }
        return zip::write(std::move(entries), mtime);
    }
    std::vector<archive::File> entries;
    for (const auto& f : files) {
        entries.push_back(
            {.path = std::format("{}/{}", top, f.path), .content = f.content, .executable = f.executable});
    }
    return archive::tar(std::move(entries), mtime).transform([](const std::string& tar) { return archive::gzip(tar); });
}

Result<std::vector<File>> collect(const std::filesystem::path& stage, const std::filesystem::path& package_root,
                                  const std::vector<std::string>& include) {
    std::vector<File> out;
    const auto add = [&](const std::filesystem::path& file, const std::filesystem::path& base) -> Result<void> {
        return fs::read_file(file).transform([&](std::string content) {
            out.push_back({.path = file.lexically_relative(base).generic_string(),
                           .content = std::move(content),
                           .executable = is_executable(file)});
        });
    };
    auto staged = fs::list_files(stage, true);
    if (!staged) {
        return forward_error(staged);
    }
    for (const auto& file : *staged) {
        if (auto added = add(file, stage); !added) {
            return forward_error(added);
        }
        // Programs sit at the archive's top, as users (and older `cx self update`s) expect them.
        if (out.back().path.starts_with("bin/") && out.back().path.find('/', 4) == std::string::npos) {
            out.back().path.erase(0, 4);
        }
    }
    if (!include.empty()) {
        auto files = fs::list_files(package_root, true);
        if (!files) {
            return forward_error(files);
        }
        for (const auto& pattern : include) {
            bool matched = false;
            for (const auto& file : *files) {
                const auto relative = file.lexically_relative(package_root).generic_string();
                if (relative.starts_with("target/") || relative.starts_with(".git/") ||
                    !fs::glob_match(pattern, relative)) {
                    continue;
                }
                matched = true;
                if (std::ranges::contains(out, relative, &File::path)) {
                    continue;
                }
                if (auto added = add(file, package_root); !added) {
                    return forward_error(added);
                }
            }
            // A file named outright must exist; a glob may match nothing (generated files, other platforms).
            if (!matched && pattern.find_first_of("*?") == std::string::npos) {
                return fail("`dist.include`: `{}` matches no file of the package", pattern);
            }
        }
    }
    std::ranges::sort(out, {}, &File::path);
    return out;
}

Result<self_update::Release> scan(const std::filesystem::path& dir, std::string_view name, const Version& version) {
    const auto prefix = std::format("{}-{}-", package_file_name(name), version.to_string());
    auto files = fs::list_files(dir, false);
    if (!files) {
        return forward_error(files);
    }
    self_update::Release release{.version = version, .assets = {}};
    for (const auto& file : *files) {
        const auto filename = file.filename().string();
        if (!filename.starts_with(prefix)) {
            continue;
        }
        std::string platform = filename.substr(prefix.size());
        if (platform.ends_with(".tar.gz")) {
            platform.resize(platform.size() - 7);
        } else if (platform.ends_with(".zip")) {
            platform.resize(platform.size() - 4);
        } else {
            continue;
        }
        auto bytes = fs::read_file(file);
        if (!bytes) {
            return forward_error(bytes);
        }
        if (std::ranges::contains(release.assets, platform, &self_update::Asset::platform)) {
            return fail("`{}` has two archives for `{}`; remove one of them", dir.string(), platform);
        }
        release.assets.push_back({.platform = platform, .file = filename, .sha256 = sha256_hex(*bytes)});
    }
    if (release.assets.empty()) {
        return fail("`{}` has no archives of {} {}; run `cx dist` first", dir.string(), name, version);
    }
    std::ranges::sort(release.assets, {}, &self_update::Asset::platform);
    return release;
}

std::string sha256sums(const self_update::Release& release) {
    auto assets = release.assets;
    std::ranges::sort(assets, {}, &self_update::Asset::file);
    std::string out;
    for (const auto& asset : assets) {
        out += std::format("{}  {}\n", asset.sha256, asset.file);
    }
    return out;
}

std::string shell_installer(const Installer& installer) {
    std::string url = installer.url;
    while (url.ends_with('/')) {
        url.pop_back();
    }
    return render(kShellTemplate, {{"NAME", installer.name},
                                   {"PREFIX", env_prefix(installer.name)},
                                   {"URL", url},
                                   {"MANIFEST", installer.manifest}});
}

std::string powershell_installer(const Installer& installer) {
    std::string url = installer.url;
    while (url.ends_with('/')) {
        url.pop_back();
    }
    return render(kPowerShellTemplate, {{"NAME", installer.name},
                                        {"PREFIX", env_prefix(installer.name)},
                                        {"URL", url},
                                        {"MANIFEST", installer.manifest}});
}

} // namespace cx::dist

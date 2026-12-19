#!/bin/sh
# Installs cx (and cx-registry) from a GitHub release, on Linux and macOS:
#
#   curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh
#
# Environment:
#   CX_INSTALL_DIR       where to put the programs (default: ~/.local/bin)
#   CX_INSTALL_VERSION   a version to install, e.g. 1.0.0 (default: the latest)
#   CX_INSTALL_MAN_DIR   where to put the man pages (default: ~/.local/share/man/man1; "none" for none)
#   CX_SELF_UPDATE_URL   where releases are (default: https://github.com/AKJ7/cortex/releases),
#                        the same setting `cx self update` uses
#
# The archive is checked against the SHA-256 in the release's cx-release.toml. Later
# updates go through `cx self update`, which also checks the release's signature.
set -eu

base="${CX_SELF_UPDATE_URL:-https://github.com/AKJ7/cortex/releases}"
base="${base%/}"
dir="${CX_INSTALL_DIR:-$HOME/.local/bin}"
version="${CX_INSTALL_VERSION:-}"
man_dir="${CX_INSTALL_MAN_DIR:-$HOME/.local/share/man/man1}"
version="${version#v}"

say() { printf 'cx-install: %s\n' "$*" >&2; }
die() { say "error: $*"; exit 1; }

case "$(uname -s)" in
    Linux) os=linux ;;
    Darwin) os=macos ;;
    *) die "there are no cx releases for $(uname -s); on Windows, use install.ps1" ;;
esac
case "$(uname -m)" in
    x86_64 | amd64) arch=x86_64 ;;
    aarch64 | arm64) arch=aarch64 ;;
    *) die "there are no cx releases for $(uname -m); build cx from source instead" ;;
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
download "$release/cx-release.toml" "$tmp/cx-release.toml" || die "found no cx release at $release"

# The [[asset]] for this platform: its file and sha256 (cx-release.toml is written by
# `cx dist --manifest-only` in release.yml, one key per line).
version="$(sed -n 's/^version = "\(.*\)"$/\1/p' "$tmp/cx-release.toml" | head -n 1)"
asset="$(awk -v p="$platform" '
    /^\[\[asset\]\]/ { if (match_ && file != "") exit; match_ = 0; file = ""; sum = "" }
    /^platform = / { match_ = ($3 == "\"" p "\"") }
    /^file = / { file = $3 }
    /^sha256 = / { sum = $3 }
    END { if (match_) { gsub(/"/, "", file); gsub(/"/, "", sum); print file, sum } }
' "$tmp/cx-release.toml")"
[ -n "$asset" ] || die "cx $version has no build for $platform"
file="${asset% *}"
expected="${asset#* }"

say "downloading cx $version ($platform)"
download "$base/download/v$version/$file" "$tmp/$file" || die "could not download $file"
actual="$(sha256 "$tmp/$file")"
[ "$actual" = "$expected" ] || die "$file has checksum sha256:$actual, but the release says sha256:$expected"

mkdir -p "$tmp/unpacked"
tar -xzf "$tmp/$file" -C "$tmp/unpacked"
mkdir -p "$dir"
for program in cx cx-registry; do
    found="$(find "$tmp/unpacked" -type f -name "$program" | head -n 1)"
    [ -n "$found" ] || die "$file has no $program"
    chmod 755 "$found"
    # Rename into place, so a running cx is never half-written.
    cp "$found" "$dir/.$program.new"
    mv -f "$dir/.$program.new" "$dir/$program"
done
"$dir/cx" --version >/dev/null 2>&1 || die "the installed cx doesn't run on this machine"
say "installed cx $version in $dir"

# The man pages (releases since they were added carry them in share/man/man1/).
pages="$(find "$tmp/unpacked" -type d -path '*/share/man/man1' | head -n 1)"
if [ -n "$pages" ] && [ "$man_dir" != "none" ]; then
    mkdir -p "$man_dir"
    cp "$pages"/*.1 "$man_dir/"
    say "installed the man pages in $man_dir (try: man cx-build)"
fi

case ":$PATH:" in
    *":$dir:"*) ;;
    *) say "$dir is not in PATH; add it, e.g. with: export PATH=\"$dir:\$PATH\"" ;;
esac
say "for Tab completion, see \`cx completions --help\` (e.g. cx completions bash > ~/.local/share/bash-completion/completions/cx)"

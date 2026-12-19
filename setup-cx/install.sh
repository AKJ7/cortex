#!/usr/bin/env bash
# Installs cx for the setup-cx action (action.yml) on Linux, macOS and Windows runners.
#
# The release archive for the runner's platform is checked against the SHA-256 in the
# release's cx-release.toml and in its SHA256SUMS, and, when release keys are given,
# cx-release.toml against its signature (cx-release.toml.sig, Ed25519, checked with
# OpenSSL 3). Nothing is installed before every check passes.
#
# Environment (set by action.yml):
#   SETUP_CX_VERSION     an exact version such as 1.5.0, or empty/"latest"
#   SETUP_CX_RELEASES    where releases are (default: https://github.com/AKJ7/cortex/releases)
#   SETUP_CX_KEYS        release keys ("ed25519:<base64>", separated by commas or spaces)
#   SETUP_CX_DIRECTORY   the project directory, for package.cx-version
#   SETUP_CX_HOME        CX_HOME to use (default: $CX_HOME, else ~/.cache/cx)
# Outputs (GITHUB_OUTPUT): version, path, cx-home. GITHUB_PATH gets cx's directory and
# GITHUB_ENV gets CX_HOME.
set -euo pipefail

say() { printf 'setup-cx: %s\n' "$*" >&2; }
die() { printf '::error title=setup-cx::%s\n' "$*"; exit 1; }

base="${SETUP_CX_RELEASES:-https://github.com/AKJ7/cortex/releases}"
base="${base%/}"
version="${SETUP_CX_VERSION:-}"
version="${version#v}"
[[ "$version" == latest ]] && version=""
if [[ -n "$version" && ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$ ]]; then
    die "\`version: $version\` is not a cx version; use an exact one such as 1.5.0, or \`latest\`"
fi

case "${RUNNER_OS:-$(uname -s)}" in
    Linux) os=linux ;;
    macOS | Darwin) os=macos ;;
    Windows | MINGW* | MSYS*) os=windows ;;
    *) die "there are no cx releases for ${RUNNER_OS:-$(uname -s)}" ;;
esac
case "${RUNNER_ARCH:-$(uname -m)}" in
    X64 | x86_64 | amd64) arch=x86_64 ;;
    ARM64 | aarch64 | arm64) arch=aarch64 ;;
    *) die "there are no cx releases for ${RUNNER_ARCH:-$(uname -m)}" ;;
esac
platform="$os-$arch"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# fetch URL FILE: downloads, retrying transient failures; file:// URLs and paths too (for tests).
fetch() {
    case "$1" in
        http://* | https://* | file://*) curl --proto '=https,http,file' -fsSL --retry 3 "$1" -o "$2" ;;
        *) cp "$1" "$2" 2>/dev/null ;;
    esac
}
sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# version_at_least HAVE NEEDED: whether cx HAVE is NEEDED (such as 1.2 or 1.3.0) or newer.
# Plain bash rather than `sort -V`: on Windows runners whose PATH was exported from
# vcvars64.bat, `sort` and `find` can be System32's programs, which know no such options.
version_at_least() {
    local have="${1%%-*}" needed="${2%%-*}" i h n
    local -a hs ns
    IFS=. read -r -a hs <<< "$have"
    IFS=. read -r -a ns <<< "$needed"
    for i in 0 1 2; do
        h="${hs[i]:-0}"
        n="${ns[i]:-0}"
        ((10#$h > 10#$n)) && return 0
        ((10#$h < 10#$n)) && return 1
    done
    # Same x.y.z: a pre-release is older than the release a cx-version names.
    [[ "$1" != *-* || "$2" == *-* ]]
}

# An OpenSSL that verifies Ed25519 signatures (3.x; macOS's LibreSSL can't).
openssl3() {
    local candidate
    for candidate in openssl /opt/homebrew/opt/openssl@3/bin/openssl /usr/local/opt/openssl@3/bin/openssl; do
        if command -v "$candidate" >/dev/null 2>&1 && "$candidate" version 2>/dev/null | grep -q '^OpenSSL 3'; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}

# verify FILE SIG KEYS: whether some line of SIG is a signature of FILE by one of KEYS.
verify() {
    local file="$1" sig="$2" keys="$3" openssl key line n=0
    openssl="$(openssl3)" || die "checking the release's signature needs OpenSSL 3, which this runner doesn't have"
    for key in ${keys//,/ }; do
        [[ "$key" == ed25519:* ]] || die "release key \`$key\` must look like ed25519:<base64>"
        # The DER header of an Ed25519 public key (RFC 8410), then its 32 bytes.
        printf '\x30\x2a\x30\x05\x06\x03\x2b\x65\x70\x03\x21\x00' > "$work/key.der"
        printf '%s' "${key#ed25519:}" | "$openssl" base64 -d -A >> "$work/key.der"
        while IFS= read -r line || [[ -n "$line" ]]; do
            line="${line%$'\r'}"
            [[ "$line" == ed25519:* ]] || continue
            n=$((n + 1))
            printf '%s' "${line#ed25519:}" | "$openssl" base64 -d -A > "$work/sig.bin"
            if "$openssl" pkeyutl -verify -pubin -inkey "$work/key.der" -keyform DER -rawin -in "$file" \
                -sigfile "$work/sig.bin" >/dev/null 2>&1; then
                return 0
            fi
        done < "$sig"
    done
    return 1
}

if [[ -n "$version" ]]; then
    release="$base/download/v$version"
else
    release="$base/latest/download"
fi
fetch "$release/cx-release.toml" "$work/cx-release.toml" || die "found no cx release at $release"
version="$(sed -n 's/^version = "\(.*\)"$/\1/p' "$work/cx-release.toml" | head -n 1)"
[[ -n "$version" ]] || die "$release/cx-release.toml has no version"

# package.cx-version is the oldest cx the project needs.
manifest="${SETUP_CX_DIRECTORY:-.}/cx.toml"
if [[ -f "$manifest" ]]; then
    needed="$(sed -n 's/^cx-version *= *"\([^"]*\)".*/\1/p' "$manifest" | head -n 1)"
    if [[ -n "$needed" ]] && ! version_at_least "$version" "$needed"; then
        die "$manifest needs cx $needed or newer (\`cx-version\`), but this is cx $version; raise \`version\`"
    fi
fi

if [[ -n "${SETUP_CX_KEYS:-}" ]]; then
    fetch "$release/cx-release.toml.sig" "$work/cx-release.toml.sig" ||
        die "cx $version is not signed (no cx-release.toml.sig), but \`release-keys\` says it must be"
    verify "$work/cx-release.toml" "$work/cx-release.toml.sig" "$SETUP_CX_KEYS" ||
        die "cx-release.toml of cx $version has no valid signature by the given release keys"
    say "cx-release.toml of cx $version is signed by a release key"
fi

# The [[asset]] for this platform (cx-release.toml is written one key per line by
# `cx dist --manifest-only` in release.yml).
asset="$(awk -v p="$platform" '
    /^\[\[asset\]\]/ { if (match_ && file != "") exit; match_ = 0; file = ""; sum = "" }
    /^platform = / { match_ = ($3 == "\"" p "\"") }
    /^file = / { file = $3 }
    /^sha256 = / { sum = $3 }
    END { if (match_) { gsub(/"/, "", file); gsub(/"/, "", sum); print file, sum } }
' "$work/cx-release.toml")"
[[ -n "$asset" ]] || die "cx $version has no build for $platform"
file="${asset% *}"
expected="${asset#* }"

say "downloading cx $version ($platform)"
fetch "$base/download/v$version/$file" "$work/$file" || die "could not download $file"
actual="$(sha256 "$work/$file")"
[[ "$actual" == "$expected" ]] || die "$file has checksum sha256:$actual, but cx-release.toml says sha256:$expected"
# SHA256SUMS too, when the release has one (every release since the first does).
if fetch "$base/download/v$version/SHA256SUMS" "$work/SHA256SUMS"; then
    listed="$(awk -v f="$file" '$2 == f || $2 == "*" f { print $1 }' "$work/SHA256SUMS")"
    [[ "$listed" == "$expected" ]] || die "$file is listed in SHA256SUMS as sha256:${listed:-nothing}, not sha256:$expected"
fi

mkdir -p "$work/unpacked"
if [[ "$file" == *.zip ]]; then
    if command -v unzip >/dev/null 2>&1; then
        unzip -q "$work/$file" -d "$work/unpacked"
    else
        # pwsh needs Windows paths, not MSYS ones such as /tmp/...
        pwsh -NoProfile -Command "Expand-Archive -Path '$(cygpath -w "$work/$file")' -DestinationPath '$(cygpath -w "$work/unpacked")'"
    fi
else
    tar -xzf "$work/$file" -C "$work/unpacked"
fi
exe=""
[[ "$os" == windows ]] && exe=".exe"

dir="${RUNNER_TOOL_CACHE:-${RUNNER_TEMP:-$HOME}}/cx/$version/$platform"
mkdir -p "$dir"
for program in cx cx-registry; do
    # A glob, not `find` (see version_at_least).
    found=""
    for candidate in "$work/unpacked/$program$exe" "$work/unpacked"/*/"$program$exe"; do
        if [[ -f "$candidate" ]]; then
            found="$candidate"
            break
        fi
    done
    [[ -n "$found" ]] || die "$file has no $program$exe"
    cp "$found" "$dir/$program$exe"
    chmod 755 "$dir/$program$exe"
done
"$dir/cx$exe" --version >/dev/null || die "the installed cx doesn't run on this runner"

home="${SETUP_CX_HOME:-${CX_HOME:-$HOME/.cache/cx}}"
mkdir -p "$home"
native() { if [[ "$os" == windows ]]; then cygpath -w "$1"; else printf '%s\n' "$1"; fi; }
native "$dir" >> "${GITHUB_PATH:-/dev/null}"
echo "CX_HOME=$(native "$home")" >> "${GITHUB_ENV:-/dev/null}"
{
    echo "version=$version"
    echo "path=$(native "$dir")"
    # Native too: actions/cache gets paths under it, and it can't read MSYS ones such as /c/Users/...
    echo "cx-home=$(native "$home")"
} >> "${GITHUB_OUTPUT:-/dev/stdout}"
say "installed cx $version in $dir"

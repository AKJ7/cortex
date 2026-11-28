#!/usr/bin/env bash
# Writes <dir>/cx-release.toml for the archives in <dir>: release-manifest.sh <version> <dir>
#
# `cx self update` and the install scripts read it (format: src/cx/commands/self_update.hpp).
# One [[asset]] per cx-<version>-<platform>.{tar.gz,zip}, sorted by platform.
set -euo pipefail

version="$1" dir="$2"
sha256() {
    if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

out="$dir/cx-release.toml"
printf 'version = "%s"\n' "$version" > "$out"
found=0
for archive in $(cd "$dir" && ls "cx-$version-"*.tar.gz "cx-$version-"*.zip 2>/dev/null | LC_ALL=C sort); do
    platform="${archive#"cx-$version-"}"
    platform="${platform%.tar.gz}"
    platform="${platform%.zip}"
    printf '\n[[asset]]\nplatform = "%s"\nfile = "%s"\nsha256 = "%s"\n' \
        "$platform" "$archive" "$(sha256 "$dir/$archive")" >> "$out"
    found=$((found + 1))
done
[[ "$found" -gt 0 ]] || { echo "error: no cx-$version-* archives in $dir" >&2; exit 1; }
echo "wrote $out ($found platforms)"

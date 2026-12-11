#!/usr/bin/env bash
# Packs a release archive: package.sh <platform> <version> <dir with cx and cx-registry> <out dir>
#
# The archive has one top-level directory, cx-<version>-<platform>/, with the two
# programs, LICENSE, README.md and completions/ (scripts for bash, zsh, fish and PowerShell). Windows gets a .zip (made by the workflow with
# PowerShell, see release.yml); every other platform a .tar.gz, written here.
set -euo pipefail

platform="$1" version="$2" bin="$3" out="$4"
name="cx-$version-$platform"
exe=""
[[ "$platform" == windows-* ]] && exe=".exe"

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/$name" "$out"
for program in cx cx-registry; do
    [[ -f "$bin/$program$exe" ]] || { echo "error: $bin/$program$exe is missing" >&2; exit 1; }
    cp "$bin/$program$exe" "$stage/$name/"
    chmod 755 "$stage/$name/$program$exe"
done
cp LICENSE README.md "$stage/$name/"
# Shell completion scripts (roadmap 49), written by the cx being packed (it runs here).
mkdir -p "$stage/$name/completions"
"$bin/cx$exe" completions bash > "$stage/$name/completions/cx.bash"
"$bin/cx$exe" completions zsh > "$stage/$name/completions/_cx"
"$bin/cx$exe" completions fish > "$stage/$name/completions/cx.fish"
"$bin/cx$exe" completions powershell > "$stage/$name/completions/cx.ps1"

if [[ -n "$exe" ]]; then
    # Left for PowerShell's Compress-Archive (GNU tar in Git Bash can't write zip files).
    rm -rf "${out:?}/$name"
    cp -R "$stage/$name" "$out/$name"
else
    # Sorted, with fixed owners, so the archive depends only on its files' contents and times.
    tar --sort=name --owner=0 --group=0 --numeric-owner -C "$stage" -czf "$out/$name.tar.gz" "$name" 2>/dev/null ||
        tar -C "$stage" -czf "$out/$name.tar.gz" "$name" # BSD tar (macOS) has no --sort
fi
echo "packed $name"

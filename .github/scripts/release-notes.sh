#!/usr/bin/env bash
# Prints the CHANGELOG.md section of a version: release-notes.sh <version>
# Fails if there is none, so a release can't go out without its changelog entry.
set -euo pipefail

version="$1"
notes="$(awk -v v="$version" '
    $0 ~ "^## \\[" { if (found) exit; if (index($0, "## [" v "]") == 1) { found = 1; next } }
    found { print }
' CHANGELOG.md)"
if [[ -z "${notes//[[:space:]]/}" ]]; then
    echo "error: CHANGELOG.md has no \`## [$version]\` section; move the [Unreleased] entries under it" >&2
    exit 1
fi
printf '%s\n' "$notes"

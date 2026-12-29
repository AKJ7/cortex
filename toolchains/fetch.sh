#!/bin/sh
# Downloads the sources of sources.txt into a directory and checks them: fetch.sh <DIR>
set -eu

here="$(cd "$(dirname "$0")" && pwd)"
dir="$1"
mkdir -p "$dir"
grep -v '^#' "$here/sources.txt" | while read -r sum url; do
    file="$dir/${url##*/}"
    if [ ! -f "$file" ]; then
        curl -fsSL --retry 3 -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi
    echo "$sum  $file" | sha256sum -c --quiet - || {
        echo "error: $file is not what sources.txt lists; delete it to download it again" >&2
        exit 1
    }
done

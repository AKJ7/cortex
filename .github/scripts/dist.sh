#!/bin/sh
# Writes cx's release archive for this machine into target/dist/: dist.sh <cx>
#
# <cx> is a cx built from this checkout. It writes the completion scripts and man pages
# the archive includes (cx.toml's [dist] include), then `cx dist` builds cx again with
# itself and packs it as cx-<version>-<platform>.tar.gz (.zip on Windows). Set
# SOURCE_DATE_EPOCH for the archive entries' times, LDFLAGS=-static for a static Linux
# build, and CMAKE_TOOLCHAIN_FILE for MSVC's static runtime (see release.yml).
set -eu

cx="$1"
rm -rf completions share
mkdir -p completions
"$cx" completions bash > completions/cx.bash
"$cx" completions zsh > completions/_cx
"$cx" completions fish > completions/cx.fish
"$cx" completions powershell > completions/cx.ps1
case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*) ;; # Windows has no man
    *) "$cx" -q completions man share/man/man1 ;;
esac
"$cx" dist --locked

# The packed cx must run here and know its version.
version="$(sed -n 's/^version = "\(.*\)"$/\1/p' cx.toml | head -n 1)"
for archive in target/dist/cx-"$version"-*.tar.gz; do
    [ -f "$archive" ] || continue
    unpacked="$(mktemp -d)"
    tar -xzf "$archive" -C "$unpacked"
    "$unpacked"/*/cx --version
    rm -rf "$unpacked"
done

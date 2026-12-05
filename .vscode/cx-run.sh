#!/usr/bin/env bash
# Lists the executables cx built under target/, or runs one of them.
#
#   cx-run.sh --list WORKSPACE_DIR             print one executable per line (for the task's dropdown)
#   cx-run.sh WORKSPACE_DIR EXE [-- ARGS...]   run EXE (relative to WORKSPACE_DIR)
#   cx-run.sh WORKSPACE_DIR [-- ARGS...]       pick one from a menu in the terminal, then run it
set -euo pipefail

list_executables() {
    # Artifacts live in target/<profile>/ (plus examples/ and benches/) and
    # target/<triple>/<profile>/. Skip the CMake build trees, generated CMake,
    # docs and package dirs, and shared libraries (which are also +x).
    find target \
        \( -name build -o -path target/cx -o -path target/doc -o -path target/package \) -prune -o \
        -type f -perm -u+x \
        ! -name '*.so' ! -name '*.so.*' ! -name '*.dylib' ! -name '*.dll' \
        -print | sort
}

list_only=0
if [[ "${1:-}" == "--list" ]]; then
    list_only=1
    shift
fi

root="${1:-$PWD}"
shift || true
cd "$root"
if [[ ! -d target ]]; then
    echo "No target/ directory in $root: run \`cx build\` first." >&2
    exit 1
fi

if ((list_only)); then
    list_executables
    exit 0
fi

choice=""
if [[ $# -gt 0 && "$1" != "--" ]]; then
    choice="$1"
    shift
fi
[[ "${1:-}" == "--" ]] && shift
# The VS Code task passes the prompted arguments as one string: split it on
# whitespace (an empty answer means no arguments).
if (($# == 1)); then
    read -ra split_args <<<"$1"
    set -- "${split_args[@]}"
fi

if [[ -z "$choice" ]]; then
    mapfile -t exes < <(list_executables)
    if ((${#exes[@]} == 0)); then
        echo "No executables found under target/: run \`cx build\` first." >&2
        exit 1
    elif ((${#exes[@]} == 1)); then
        choice="${exes[0]}"
    else
        PS3="Run which executable? "
        select choice in "${exes[@]}"; do
            [[ -n "$choice" ]] && break
            echo "Pick a number between 1 and ${#exes[@]}."
        done
    fi
fi

if [[ ! -x "$choice" ]]; then
    echo "\`$choice\` is not an executable in $root: run \`cx build\` first." >&2
    exit 1
fi

echo "Running $choice $*"
exec "./$choice" "$@"

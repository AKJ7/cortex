#!/bin/sh
# Builds and tests one toolchain in the container: run.sh <RECIPE> [<OUT>]
#
# <RECIPE> is one of build.sh's (`gcc`, `gcc:x86_64-linux-musl`, ...). Sources, the build trees
# and the archives go to <OUT> (default: target/toolchains). JOBS sets make's jobs.
set -eu

here="$(cd "$(dirname "$0")" && pwd)"
recipe="$1"
out="${2:-$here/../target/toolchains}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
"$here/fetch.sh" "$out/sources"
docker build -q --target build -t cx-toolchains "$here" > /dev/null
docker build -q --target test -t cx-toolchains-test "$here" > /dev/null
in_container() { # <image> <command...>
    local image="$1"
    shift
    docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e JOBS="${JOBS:-$(nproc)}" \
        -v "$here:/toolchains:ro" -v "$out:/out" -w /out "$image" "$@"
}
in_container cx-toolchains /toolchains/build.sh "$recipe"
in_container cx-toolchains-test /toolchains/test.sh "$recipe"

#!/usr/bin/env bash
# End-to-end test for cx. Usage: e2e.sh /path/to/cx
#
# It stops at the first failure. With CX_E2E_KEEP_GOING=1 (CI's Windows job, where a run takes long
# and nobody can try things out) it goes on after a failed check and lists what failed at the end;
# a step that needs an earlier one's results may then fail because of it.
set -euo pipefail

if [[ -n "${CX_E2E_KEEP_GOING:-}" && -z "${KEEP_GOING:-}" ]]; then
    KEEP_GOING=1
    FAILED_STEPS=()
    # Most steps are a subshell between a `(` and a `)` line. `set -e` only works in one whose
    # status isn't tested, so run it with `set -e` on the inside only, and look at $? afterwards.
    eval "$(sed -e 's/^($/set +e; (set -e/' -e 's/^)$/); step_status $?; set -e/' "${BASH_SOURCE[0]}")"
    exit
fi
KEEP_GOING="${KEEP_GOING:-}"

CX="$(realpath "$1")"
# The registry server is built next to cx.
CX_REGISTRY_BIN="$(dirname "$CX")/cx-registry"
[[ -x "$CX_REGISTRY_BIN" ]] || CX_REGISTRY_BIN="$CX_REGISTRY_BIN.exe"
# The example projects in examples/, which the "examples" step builds and runs.
EXAMPLES="$(cd "$(dirname "${BASH_SOURCE[0]}")/../examples" && pwd)"
# Test fixtures, resolved now: BASH_SOURCE may be relative, and the steps change directory.
FIXTURES_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/fixtures" && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/cx-e2e.XXXXXX")"
# The real path: cx reports canonical paths, and on macOS $TMPDIR is under /var, a symlink
# to /private/var (and ends with a slash).
WORK="$(cd "$WORK" && pwd -P)"

# Portability: Linux, macOS (BSD tools) and Git Bash on Windows.
WINDOWS=""
case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) WINDOWS=1 ;; esac
FILE_URL="file://" # + an absolute path
if [[ -n "$WINDOWS" ]]; then
    # cx is a native program: give it C:/... paths, and file:///C:/... URLs.
    WORK="$(cygpath -m "$WORK")"
    FILE_URL="file:///"
    # Git Bash's GNU tar takes the C: of such a path for a remote host.
    if [[ "$(tar --version)" == *GNU* ]]; then tar() { command tar --force-local "$@"; }; fi
fi
PYTHON="$(command -v python3 || command -v python)"
# In-place edits with perl, whose -i and \n work the same everywhere (unlike sed's).
edit() { perl -pi -e "$1" "$2"; }
sha256() {
    if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}
file_mode() { stat -c %a "$1" 2>/dev/null || stat -f %Lp "$1"; }
SERVER_PID=""
REGISTRY_PID=""
cleanup() {
    if [[ -n "$SERVER_PID" ]]; then kill "$SERVER_PID" 2>/dev/null || true; fi
    if [[ -n "$REGISTRY_PID" ]]; then kill "$REGISTRY_PID" 2>/dev/null || true; fi
    # Also when a command that isn't a check stopped the script.
    if [[ -n "$KEEP_GOING" && "$BASH_SUBSHELL" == 0 ]]; then
        printf '\nlast step: %s\n' "$STEP"
        if [[ ${#FAILED_STEPS[@]} -gt 0 ]]; then printf 'failed: %s\n' "${FAILED_STEPS[@]}"; fi
    fi
    rm -rf "$WORK"
}
trap cleanup EXIT
export CX_HOME="$WORK/cx-home"
# Keep the user's own config.toml and credentials.toml out of the tests.
export XDG_CONFIG_HOME="$WORK/config"
export NO_COLOR=1
# Never download CMake, Ninja, the LLVM tools, Doxygen, Python or SCons (no internet): use what is installed.
export CX_CMAKE=system CX_NINJA=system CX_CLANG_FORMAT=system CX_CLANG_TIDY=system CX_DOXYGEN=system CX_PYTHON=system \
    CX_SCONS=system CX_PKG_CONFIG=system CX_CONAN=system CX_XMAKE=system
# Make sure git commits work regardless of the user's configuration.
export GIT_AUTHOR_NAME=cx GIT_AUTHOR_EMAIL=cx@example.invalid
export GIT_COMMITTER_NAME=cx GIT_COMMITTER_EMAIL=cx@example.invalid
export GIT_CONFIG_GLOBAL=/dev/null

# Without a configured registry, cx would ask the public index.
export CX_TEST_DEFAULT_REGISTRY=none

STEP=""
# Pipes from cx end in `sed -n 1p` or `grep ... >/dev/null`, never `head -1` or `grep -q`: those stop reading
# early, and with pipefail a cx that still writes then fails the step.
step() { STEP="$*"; printf '\n=== %s\n' "$*"; }
fail() {
    printf 'FAIL: %s\n' "$*" >&2
    # Outside a step's subshell, keep going (see the top) records it and returns.
    [[ -n "$KEEP_GOING" && "$BASH_SUBSHELL" == 0 ]] || exit 1
    FAILED_STEPS+=("$STEP")
}
# step_status STATUS: after a step's subshell, when keeping going.
step_status() { [[ "$1" == 0 ]] || { echo "FAIL: the step ended with status $1" >&2; FAILED_STEPS+=("$STEP"); }; }
# Both sides without CRs: on Windows, cx's own output (also when it's the expected value) has CRLF line ends.
expect_eq() { local got="${1//$'\r'/}" want="${2//$'\r'/}"; [[ "$got" == "$want" ]] || fail "expected '$want', got '$got'"; }
expect_contains() { local got="${1//$'\r'/}" want="${2//$'\r'/}"; [[ "$got" == *"$want"* ]] || fail "expected output to contain '$want', got: $got"; }
# slashes TEXT: TEXT with `/` for `\`, to compare the native paths cx prints on Windows with $WORK's.
slashes() { printf '%s' "${1//\\//}"; }
# clang_has_std: whether clang++ can compile the standard library's headers. On Windows it uses MSVC's,
# which refuse a Clang older than they want.
clang_has_std() { printf '#include <string>\n' | clang++ -std=c++20 -fsyntax-only -x c++ - 2>/dev/null; }
# static_lib NAME: the file name of a static library.
static_lib() { if [[ -n "$WINDOWS" ]]; then echo "$1.lib"; else echo "lib$1.a"; fi; }
# build_tree DIR: the build tree cx wrote last in DIR (target/<profile>): the Ninja backend's
# cx-ninja/ (the default for cx packages) or CMake's build/.
build_tree() {
    if [[ -e "$1/cx-ninja/compile_commands.json" && ! "$1/build/compile_commands.json" -nt "$1/cx-ninja/compile_commands.json" ]]; then
        echo "$1/cx-ninja"
    else
        echo "$1/build"
    fi
}
# no_tar CMD...: runs CMD with a `tar` that fails first in PATH. cx unpacks archives itself; this
# script still uses the real `tar` to make them.
mkdir -p "$WORK/no-tar"
printf '#!/bin/sh\necho "cx ran tar" >&2\nexit 97\n' > "$WORK/no-tar/tar"
chmod +x "$WORK/no-tar/tar"
# (Windows runs no script as a program, so there it only runs CMD.)
no_tar() { if [[ -n "$WINDOWS" ]]; then "$@"; else PATH="$WORK/no-tar:$PATH" "$@"; fi; }

cd "$WORK"

step "help: commands with subcommands"
out="$("$CX" cache --help)"
expect_contains "$out" "Usage: cx cache [OPTIONS] <COMMAND>"
expect_contains "$out" "Commands:"
expect_contains "$out" "  gc "
# Every subcommand has its own help, also through `cx help`, with only its options.
for sub in "cache info" "cache gc" "cache clean" "fuzz list" "fuzz run" "fuzz reproduce" "fuzz minimize" \
    "index keygen" "index sign" "index search" "index pubkey" "owner list" "owner add" "owner remove" \
    "config list" "config get" "config set" "config unset" "tools list" "tools install" "toolchain list" \
    "toolchain install" "toolchain remove" "self update" "self version"; do
    # shellcheck disable=SC2086 # split "cache gc" into its words
    out="$("$CX" $sub --help)" || fail "cx $sub --help failed"
    expect_contains "$out" "Usage: cx $sub [OPTIONS]"
    # shellcheck disable=SC2086
    expect_eq "$("$CX" help $sub)" "$out"
done
expect_contains "$("$CX" cache gc --help)" "--max-age <AGE>"
[[ "$("$CX" cache info --help)" != *"--max-age"* ]] || fail "cx cache info --help lists gc's options"
expect_contains "$("$CX" fuzz run --help)" "Arguments passed to libFuzzer"
if out="$("$CX" cache 2>&1)"; then fail "cx cache without a subcommand succeeded"; fi
expect_contains "$out" "\`cx cache\` needs a subcommand: \`info\`, \`gc\` or \`clean\`"
if out="$("$CX" config frob 2>&1)"; then fail "cx config frob succeeded"; fi
expect_contains "$out" "unknown subcommand \`frob\` for \`cx config\`"
if out="$("$CX" cache info --max-age 1d 2>&1)"; then fail "cx cache info took gc's option"; fi
expect_contains "$out" "see \`cx cache info --help\`"

step "binary package: new, build, run"
"$CX" -q new app --vcs none
cd app
# The author comes from git, as with `uv init` (here GIT_AUTHOR_NAME/EMAIL, set above).
expect_contains "$(cat cx.toml)" 'authors = [{ name = "cx", email = "cx@example.invalid" }]'
expect_contains "$("$CX" metadata 2>/dev/null)" '"authors":[{"name":"cx","email":"cx@example.invalid"}]'
expect_eq "$("$CX" -q run 2>/dev/null)" "Hello, world!"
[[ -x target/debug/app ]] || fail "target/debug/app missing"
"$CX" -q build --release >/dev/null
[[ -x target/release/app ]] || fail "target/release/app missing"
# `cx version` is the package's version; `cx --version` is cx's.
expect_eq "$("$CX" version)" "app 0.1.0"
expect_eq "$("$CX" version --short)" "0.1.0"
expect_contains "$("$CX" --version)" "cx "
cd ..
if out="$("$CX" version 2>&1)"; then fail "cx version succeeded outside a package"; fi
expect_contains "$out" "\`cx --version\` prints cx's"

step "editors: compile_commands.json at the root follows the profile"
cd app
grep -qx '/compile_commands.json' .gitignore || fail ".gitignore doesn't ignore /compile_commands.json"
"$CX" -q build >/dev/null
cmp -s compile_commands.json "$(build_tree target/debug)/compile_commands.json" || fail "the root file isn't the debug one"
"$CX" -q build --release >/dev/null
cmp -s compile_commands.json "$(build_tree target/release)/compile_commands.json" ||
    fail "the root file isn't the release one"
if [[ -z "$WINDOWS" ]]; then
    expect_eq "$(readlink compile_commands.json)" "$(build_tree target/release)/compile_commands.json"
fi
# The user's own file stays, with one warning.
rm compile_commands.json
echo '[]' > compile_commands.json
expect_contains "$("$CX" build 2>&1)" "\`compile_commands.json\` exists and wasn't written by cx"
out="$("$CX" build 2>&1)"
[[ "$out" != *"wasn't written by cx"* ]] || fail "the warning about compile_commands.json came twice"
expect_eq "$(cat compile_commands.json)" "[]"
# "none" writes nothing, and takes cx's own link away.
rm compile_commands.json
CX_BUILD_COMPILE_COMMANDS=none "$CX" -q build >/dev/null
[[ ! -e compile_commands.json ]] || fail "build.compile-commands = none wrote compile_commands.json"
"$CX" -q build >/dev/null
[[ -e compile_commands.json ]] || fail "compile_commands.json wasn't linked again"
CX_BUILD_COMPILE_COMMANDS=none "$CX" -q build >/dev/null
[[ ! -e compile_commands.json ]] || fail "build.compile-commands = none kept cx's link"
# Another directory, from the project's config.
mkdir -p .cx
printf '[build]\ncompile-commands = "editor"\n' > .cx/config.toml
"$CX" -q build >/dev/null
cmp -s editor/compile_commands.json "$(build_tree target/debug)/compile_commands.json" || fail "editor/ has no link"
rm -rf .cx editor
cd ..

step "C++ library package with tests"
"$CX" -q new --lib mathlib --vcs none
(cd mathlib && "$CX" -q test >/dev/null)
[[ -f mathlib/include/mathlib/mathlib.hpp ]] || fail "library header missing"

step "authors: --author-from none and git"
"$CX" -q new noauthor --vcs none --author-from none
if grep -q authors noauthor/cx.toml; then fail "--author-from none wrote authors"; fi
if out="$(env -u GIT_AUTHOR_NAME -u GIT_AUTHOR_EMAIL GIT_CONFIG_NOSYSTEM=1 "$CX" -q new strict --vcs none \
    --author-from git 2>&1)"; then
    fail "--author-from git without a git identity succeeded"
fi
expect_contains "$out" "git knows no author"
[[ ! -e strict ]] || fail "a failed cx new left a directory behind"
printf '[package]\nname = "bad"\nauthors = [{ name = "Ada", email = "nope" }]\n' > noauthor/cx.toml
out="$(cd noauthor && "$CX" build 2>&1)" && fail "an invalid author email was accepted"
expect_contains "$out" '`package.authors[0]`: `nope` is not an email address'
rm -rf noauthor

step "C library package"
"$CX" -q new --lib --c cstr --vcs none
(cd cstr && "$CX" -q test >/dev/null)

step "import: cx init --from CMakeLists.txt and vcpkg.json"
(
    mkdir -p imported/src imported/include/greet imported/app imported/tests
    cd imported
    cat > CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(greetapp VERSION 1.2 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(Threads REQUIRED)
add_library(greet src/greet.cpp)
target_include_directories(greet PUBLIC include)
target_compile_definitions(greet PUBLIC GREETING="hello")
target_compile_options(greet PRIVATE -Wall)
add_executable(greetapp app/main.cpp app/shout.cpp)
target_link_libraries(greetapp PRIVATE greet Threads::Threads)
enable_testing()
add_executable(test_greet tests/test_greet.cpp)
target_link_libraries(test_greet PRIVATE greet)
add_test(NAME test_greet COMMAND test_greet)
configure_file(config.h.in config.h)
EOF
    printf '#pragma once\n#include <string>\nstd::string greet(const std::string &name);\n' > include/greet/greet.hpp
    printf '#include <greet/greet.hpp>\nstd::string greet(const std::string &name) { return std::string(GREETING) + ", " + name; }\n' \
        > src/greet.cpp
    printf '#include <string>\nstd::string shout(std::string s) {\n    for (auto &c : s) {\n        if (c >= %s && c <= %s) {\n            c = static_cast<char>(c - 32);\n        }\n    }\n    return s;\n}\n' \
        "'a'" "'z'" > app/shout.cpp
    printf '#include <greet/greet.hpp>\n#include <cstdio>\n#include <thread>\nstd::string shout(std::string s);\nint main() {\n    std::string out;\n    std::thread t([&] { out = shout(greet("ada")); });\n    t.join();\n    std::puts(out.c_str());\n}\n' \
        > app/main.cpp
    printf '#include <greet/greet.hpp>\nint main() { return greet("x") == "hello, x" ? 0 : 1; }\n' > tests/test_greet.cpp
    printf '{ "name": "greetapp", "dependencies": ["fmt", { "name": "wil", "platform": "windows" }] }\n' > vcpkg.json

    # --dry-run prints the manifest and writes nothing.
    out="$("$CX" init --from CMakeLists.txt --from vcpkg.json --dry-run --vcs none 2>/dev/null)"
    [[ ! -e cx.toml ]] || fail "--dry-run wrote cx.toml"
    expect_contains "$out" 'fmt = { vcpkg = true, targets = ["fmt::fmt"] }'
    expect_contains "$out" '[target."cfg(windows)".dependencies]'
    # From CMake alone: a package that builds and runs as it did with CMake.
    out="$("$CX" init --from CMakeLists.txt --vcs none --author-from none 2>&1)" || fail "import failed: $out"
    expect_contains "$out" 'Created `greetapp` package from `CMakeLists.txt`'
    expect_contains "$out" "configure_file"
    expect_contains "$out" "warning flags were not imported"
    toml="$(cat cx.toml)"
    expect_contains "$toml" 'version = "1.2.0"'
    expect_contains "$toml" 'standard = 20'
    expect_contains "$toml" 'threads = { system = "Threads", targets = ["Threads::Threads"] }'
    expect_contains "$toml" 'defines = ["GREETING=\"hello\""]'
    expect_contains "$toml" $'[[bin]]\nname = "greetapp"\npath = "app/main.cpp"'
    expect_contains "$toml" "# - CMakeLists.txt:15: \`configure_file(...)\`"
    expect_eq "$("$CX" -q run 2>/dev/null)" "HELLO, ADA"
    "$CX" -q test >/dev/null 2>&1 || fail "the imported package's test failed"
    # Never over an existing cx.toml, and only files it can read.
    if out="$("$CX" init --from CMakeLists.txt 2>&1)"; then fail "init --from replaced cx.toml"; fi
    expect_contains "$out" "already exists"
    rm cx.toml
    if out="$("$CX" init --from src/greet.cpp 2>&1)"; then fail "init --from took a C++ file"; fi
    expect_contains "$out" 'takes a `CMakeLists.txt` or a `vcpkg.json`'
    if out="$("$CX" init --lib --from CMakeLists.txt 2>&1)"; then fail "--lib was combined with --from"; fi
    if out="$("$CX" init --dry-run 2>&1)"; then fail "--dry-run without --from was accepted"; fi
)
rm -rf imported

step "path dependencies (C++ and C)"
cd app
"$CX" -q add mathlib --path ../mathlib
"$CX" -q add cstr --path ../cstr
cat > src/main.cpp <<'EOF'
#include <mathlib/mathlib.hpp>
#include <cstr/cstr.h>
#include <print>

int main(int argc, char**) {
    std::println("{} {} {}", mathlib::add(40, 2), cstr_add(1, 1), argc - 1);
}
EOF
expect_eq "$("$CX" -q run -- x y 2>/dev/null)" "42 2 2"

step "output: --message-format json reports diagnostics, artifacts and the result"
cd "$WORK"
"$CX" -q new jsonapp --vcs none
cd jsonapp
"$CX" -q add mathlib --path ../mathlib
printf '#include <print>\nint main() {\n    int unused = 3;\n    std::println("ok");\n}\n' > src/main.cpp
json_out="$("$CX" build --message-format json 2>/dev/null)"
expect_contains "$json_out" '"reason":"resolved"'
expect_contains "$json_out" '"name":"mathlib"'
expect_contains "$json_out" '"reason":"compiler-message","format_version":1,"package":"jsonapp","level":"warning"'
expect_contains "$json_out" "\"file\":\"$WORK/jsonapp/src/main.cpp\",\"line\":3"
expect_contains "$json_out" '"reason":"artifact"'
expect_contains "$json_out" '"reason":"build-finished","format_version":1,"success":true'
# Tests and examples are artifacts when they are built, and the paths exist.
mkdir -p tests examples
echo 'int main() {}' | tee tests/smoke-test.cpp examples/show.cpp > examples/other.cpp
artifact_path() { sed -n "s|.*\"reason\":\"artifact\".*\"kind\":\"$1\",\"name\":\"$2\",\"path\":\"\([^\"]*\)\".*|\1|p"; }
more="$("$CX" build --message-format json 2>/dev/null)"
[[ "$more" != *'"kind":"test"'* ]] || fail "an artifact that wasn't asked for: $more"
[[ "$more" != *'"kind":"example"'* ]] || fail "an artifact that wasn't asked for: $more"
more="$("$CX" build --tests --example show --message-format json 2>/dev/null)"
for artifact in "test smoke-test" "example show"; do
    file="$(artifact_path $artifact <<< "$more")"
    [[ -n "$file" && -f "$file" ]] || fail "no artifact for the $artifact: $more"
done
[[ "$more" != *'"name":"other"'* ]] || fail "an artifact that wasn't asked for: $more"
rm -r tests examples
# stdout has nothing but JSON lines.
while IFS= read -r line; do [[ "$line" == "{"* ]] || fail "a non-JSON line on stdout: $line"; done <<< "$json_out"
expect_contains "$("$CX" tree --message-format json)" '"reason":"resolved"'
meta="$("$CX" metadata)"
expect_contains "$meta" '"format_version":1'
expect_contains "$meta" '"name":"mathlib"'
expect_contains "$meta" "\"compile_commands\":\"$(build_tree "$WORK/jsonapp/target/debug")/compile_commands.json\""
printf 'int main() { return undefined_thing; }\n' > src/main.cpp
if json_out="$("$CX" build --message-format json 2>/dev/null)"; then fail "a broken build succeeded"; fi
expect_contains "$json_out" '"level":"error"'
expect_contains "$json_out" '"success":false'
cd "$WORK/app"

step "git dependency (plain CMake project) with lockfile"
mkdir -p "$WORK/gitdep/include"
cat > "$WORK/gitdep/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(greeter LANGUAGES CXX)
add_library(greeter INTERFACE)
target_include_directories(greeter INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
EOF
echo 'inline const char* greeting() { return "v1"; }' > "$WORK/gitdep/include/greeter.hpp"
git -C "$WORK/gitdep" init -q -b main
git -C "$WORK/gitdep" add -A
git -C "$WORK/gitdep" commit -qm v1
git -C "$WORK/gitdep" tag v1
"$CX" -q add greeter --git "${FILE_URL}$WORK/gitdep" --tag v1
cat > src/main.cpp <<'EOF'
#include <greeter.hpp>
#include <print>
int main() { std::println("{}", greeting()); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "v1"
expect_contains "$(cat cx.lock)" 'name = "greeter"'
"$CX" -q build --locked >/dev/null

step "branch dependency stays locked until cx update"
"$CX" -q add greeter --git "${FILE_URL}$WORK/gitdep" --branch main
expect_eq "$("$CX" -q run 2>/dev/null)" "v1"
echo 'inline const char* greeting() { return "v2"; }' > "$WORK/gitdep/include/greeter.hpp"
git -C "$WORK/gitdep" commit -qam v2
expect_eq "$("$CX" -q run 2>/dev/null)" "v1"
"$CX" -q update
expect_eq "$("$CX" -q run 2>/dev/null)" "v2"

step "git: shallow fetches, and locked commits the branch has moved past"
greeter_db=("$CX_HOME"/git/db/greeter-*)
[[ -f "${greeter_db[0]}/shallow" ]] || fail "the git database of a tag/branch dependency is not shallow"
# cx.lock names v2. With an empty cache and the branch moved on, cx fetches that commit by itself.
echo 'inline const char* greeting() { return "v3"; }' > "$WORK/gitdep/include/greeter.hpp"
git -C "$WORK/gitdep" commit -qam v3
rm -rf "$CX_HOME/git"
"$CX" -q clean
expect_eq "$("$CX" -q run 2>/dev/null)" "v2"
[[ -f "${greeter_db[0]}/shallow" ]] || fail "fetching a locked commit fetched the whole repository"
# A short rev can't be fetched by itself: cx fetches everything, as before.
"$CX" -q add greeter --git "${FILE_URL}$WORK/gitdep" --rev "$(git -C "$WORK/gitdep" rev-parse --short=8 HEAD~2)"
expect_eq "$("$CX" -q run 2>/dev/null)" "v1"
[[ ! -f "${greeter_db[0]}/shallow" ]] || fail "a short rev left the git database shallow"

step "system dependency (Threads)"
"$CX" -q add Threads --system
cat > src/main.cpp <<'EOF'
#include <print>
#include <thread>
int main() {
    std::thread t([] { std::println("thread"); });
    t.join();
}
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "thread"

step "tree"
tree_out="$("$CX" tree)"
expect_contains "$tree_out" "greeter"
expect_contains "$tree_out" "mathlib v0.1.0"

step "remove restores a clean manifest and lockfile"
"$CX" -q remove greeter
if grep -q greeter cx.toml cx.lock; then fail "greeter still present"; fi

step "invalid add is rolled back"
before="$(cat cx.toml)"
if "$CX" -q add nope --path ../does-not-exist 2>/dev/null; then fail "add of missing path succeeded"; fi
expect_eq "$(cat cx.toml)" "$before"

step "errors show the line they are about"
(
    mkdir -p "$WORK/diagnostics/src" && cd "$WORK/diagnostics"
    echo 'int main() {}' > src/main.cpp
    printf '[package]\nname = "diagnostics"\nversion = 1\n' > cx.toml
    status=0
    out="$("$CX" metadata 2>&1 >/dev/null)" || status=$?
    expect_eq "$status" 3
    expect_contains "$out" "error: failed to parse"
    expect_contains "$out" "cx.toml:3:11]"
    expect_contains "$out" "expected a string"
    [[ "$out" != *$'\x1b'* ]] || fail "NO_COLOR is ignored: $out"
    expect_contains "$(NO_GRAPHICS=1 "$CX" metadata 2>&1 || true)" "snippet line 3: version = 1"
    printf '[package]\nname = "diagnostics"\n\n[build]\nbackend = "make"\nbackend = "ninja"\n' > cx.toml
    out="$("$CX" metadata 2>&1 || true)"
    expect_contains "$out" "first defined here"
    expect_contains "$out" "defined again"
    # What to do about it, and the corrected line where that is clear.
    printf '[package]\nname = "diagnostics"\nversion = "1.0"\n' > cx.toml
    out="$("$CX" metadata 2>&1 || true)"
    expect_contains "$out" "help: write three numbers"
    expect_contains "$out" "  fix: "
    expect_contains "$out" '+ version = "1.0.0"'
    # Credentials are never shown, not even next to the mistake.
    printf '[package]\nname = "diagnostics"\n' > cx.toml
    mkdir -p config/cx
    printf '[registries.default]\ntoken = "s3cret"\ntoken = "s3cret"\n' > config/cx/credentials.toml
    chmod 600 config/cx/credentials.toml
    out="$(XDG_CONFIG_HOME="$PWD/config" "$CX" metadata 2>&1 || true)"
    expect_contains "$out" "duplicate key"
    [[ "$out" != *s3cret* ]] || fail "a token was printed: $out"
)

step "failing test is reported"
mkdir -p tests
cat > tests/fails.cpp <<'EOF'
int main() { return 1; }
EOF
if "$CX" -q test >/dev/null 2>&1; then fail "failing test passed"; fi
rm tests/fails.cpp

step "clean"
"$CX" -q clean
[[ ! -d target ]] || fail "target not removed"
cd "$WORK"

step "profiles: custom profile directories, lto and sanitizers"
"$CX" -q new profapp --vcs none
cd profapp
cat >> cx.toml <<'EOF'

[profile.release]
lto = true

[profile.profiling]
inherits = "release"
debug = true
defines = ["PROFILING=1"]

[profile.asan]
inherits = "debug"
sanitizers = ["address"]
EOF
cat > src/main.cpp <<'EOF'
#include <print>
int main() {
#ifdef PROFILING
    std::println("profiling");
#else
    std::println("plain");
#endif
}
EOF
out="$("$CX" build --profile profiling 2>&1)" || fail "profiling build failed: $out"
expect_eq "$("$CX" -q run --profile profiling 2>/dev/null)" "profiling"
[[ -x target/profiling/profapp ]] || fail "target/profiling/profapp missing"
out="$("$CX" build --release 2>&1)" || fail "lto build failed: $out"
expect_contains "$out" "optimized + lto"
expect_eq "$("$CX" -q run --release 2>/dev/null)" "plain"
if out="$("$CX" build --profile nope 2>&1)"; then fail "an unknown profile was accepted"; fi
expect_contains "$out" 'profile `nope` is not defined'
# Probed with the compiler cx uses: CI's clang-20 has no ASan runtime, its g++ does.
if echo 'int main() { return 0; }' | "${CXX:-c++}" -fsanitize=address -x c++ - -o "$WORK/asan-probe" 2>/dev/null; then
    mkdir -p tests
    cat > tests/overflow.cpp <<'EOF'
int main(int argc, char**) {
    int* p = new int[2];
    p[argc + 1] = 1; // heap-buffer-overflow
    int r = p[0];
    delete[] p;
    return r;
}
EOF
    "$CX" -q test >/dev/null 2>&1 || fail "the overflow test should pass without sanitizers"
    if out="$("$CX" test --profile asan 2>&1)"; then fail "ASan did not catch the overflow"; fi
    expect_contains "$out" "AddressSanitizer: heap-buffer-overflow"
    "$CX" -q clean --profile asan
    [[ ! -d target/asan && -d target/debug ]] || fail "clean --profile removed the wrong directory"
else
    echo "(skipped the sanitizer check: the compiler has no ASan runtime)"
fi
cd "$WORK"

step "targets: several binaries, examples, benches and required-features"
"$CX" -q new --lib multi --vcs none
cd multi
mkdir -p src/bin/big examples benches tools
cat >> cx.toml <<'EOF'

[features]
extras = []

[[bin]]
name = "special"
path = "tools/special.cpp"
required-features = ["extras"]
EOF
for f in src/bin/small.cpp src/bin/big/main.cpp examples/demo.cpp benches/speed.cpp tools/special.cpp; do
    printf '#include <multi/multi.hpp>\n#include <cstdio>\nint main(int argc, char**) { std::printf("%s %%d\\n", multi::add(argc, 1)); }\n' \
        "$(basename "$(dirname "$f")")/$(basename "$f" .cpp)" > "$f"
done
echo 'const char* helper() { return "helper"; }' > src/bin/big/helper.cpp
if out="$("$CX" run 2>&1)"; then fail "cx run with several binaries succeeded"; fi
expect_contains "$out" "could not determine which binary to run"
expect_contains "$out" "available: big, small"
expect_eq "$("$CX" -q run --bin small -- x 2>/dev/null)" "bin/small 3"
expect_eq "$("$CX" -q run --bin big 2>/dev/null)" "big/main 2"
[[ ! -e target/debug/examples/demo ]] || fail "an example was built without --examples"
out="$("$CX" build 2>&1)"
expect_contains "$out" 'skipping binary `special`: it requires `--features extras`'
[[ ! -e target/debug/special ]] || fail "a binary was built without its required features"
if out="$("$CX" run --bin special 2>&1)"; then fail "a binary ran without its required features"; fi
expect_contains "$out" "requires the features"
expect_eq "$("$CX" -q run --bin special --features extras 2>/dev/null)" "tools/special 2"
# As in Cargo: --bin/--example without a name list the choices; --example NAME builds just that one.
cp examples/demo.cpp examples/other.cpp
if out="$("$CX" run --example 2>&1)"; then fail "cx run --example without a name succeeded"; fi
expect_contains "$out" "available examples: demo, other"
if out="$("$CX" run --bin -- x 2>&1)"; then fail "cx run --bin without a name succeeded"; fi
expect_contains "$out" "available binaries: big, small"
"$CX" -q build --example demo >/dev/null 2>&1
[[ -x target/debug/examples/demo ]] || fail "--example demo did not build it"
[[ ! -e target/debug/examples/other ]] || fail "--example demo also built another example"
if out="$("$CX" build --example nope 2>&1)"; then fail "cx build --example nope succeeded"; fi
expect_contains "$out" "no example named \`nope\` (available: demo, other)"
"$CX" -q build --examples >/dev/null 2>&1
[[ -x target/debug/examples/demo ]] || fail "--examples did not build the example"
expect_eq "$("$CX" -q run --example demo 2>/dev/null)" "examples/demo 2"
expect_eq "$("$CX" -q bench 2>/dev/null)" "benches/speed 2"
[[ -x target/release/benches/speed ]] || fail "cx bench did not use the release profile"
# `--release` is accepted (and a no-op) as for build/run/test; `--debug` picks the debug profile.
expect_eq "$("$CX" -q bench --release 2>/dev/null)" "benches/speed 2"
expect_eq "$("$CX" -q bench --debug 2>/dev/null)" "benches/speed 2"
[[ -x target/debug/benches/speed ]] || fail "cx bench --debug did not use the debug profile"
if out="$("$CX" bench --release --profile debug 2>&1)"; then fail "cx bench --release --profile debug succeeded"; fi
expect_contains "$out" "cannot be combined with \`--profile debug\`"
if out="$("$CX" bench --debug --release 2>&1)"; then fail "cx bench --debug --release succeeded"; fi
expect_contains "$out" "choose different profiles"
out="$("$CX" bench --help)"
expect_contains "$out" "(default: \`release\`)"
[[ "$out" != *"(default: \`debug\`)"* ]] || fail "cx bench --help names debug as the default profile"
edit 's/^name = "multi"$/name = "multi"\ndefault-run = "small"/' cx.toml
expect_eq "$("$CX" -q run 2>/dev/null)" "bin/small 2"
cd "$WORK"

step "targets: a shared library loads from target/debug"
"$CX" -q new --lib shlib --vcs none
cd shlib
printf '\n[lib]\nkind = "shared"\n' >> cx.toml
cat > include/shlib/shlib.hpp <<'EOF'
#pragma once
#include <shlib/export.hpp>
namespace shlib {
SHLIB_EXPORT int add(int a, int b);
}
EOF
cat > src/main.cpp <<'EOF'
#include <shlib/shlib.hpp>
#include <print>
int main() { std::println("{}", shlib::add(20, 22)); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "42"
[[ -f target/debug/libshlib.so || -f target/debug/libshlib.dylib || -f target/debug/shlib.dll ]] ||
    fail "the shared library is not in target/debug"
# The binary finds the library next to itself, wherever target/ is moved.
mv target/debug "$WORK/moved-debug"
expect_eq "$("$WORK/moved-debug/shlib")" "42"
rm -rf "$WORK/moved-debug"
# Examples live one directory below the library (on Windows, they get a copy of the DLL).
mkdir -p examples
cat > examples/sum.cpp <<'EOF'
#include <shlib/shlib.hpp>
#include <print>
int main() { std::println("{}", shlib::add(1, 2)); }
EOF
expect_eq "$("$CX" -q run --example sum 2>/dev/null)" "3"
"$CX" -q test >/dev/null 2>&1 || fail "the tests of a shared library failed"
edit 's/kind = "shared"/kind = "both"/' cx.toml
expect_eq "$("$CX" -q run 2>/dev/null)" "42"
[[ -f target/debug/libshlib.a || -f target/debug/shlib_static.lib ]] || fail "kind = both did not build the static library"
cd "$WORK"

step "dev tools: cx fmt, cx lint and cx doc (each skipped without its tool)"
cd "$WORK"
"$CX" -q new --lib tooled --vcs none
cd tooled
if command -v clang-format >/dev/null; then
    "$CX" -q fmt --check || fail "a new package is not formatted"
    printf 'int  tooled_bad (int x){return x+1 ;}\n' > src/bad.cpp
    if out="$("$CX" fmt --check 2>&1)"; then fail "cx fmt --check passed on a badly formatted file"; fi
    expect_contains "$out" "src/bad.cpp"
    expect_contains "$out" "need formatting"
    "$CX" -q fmt
    "$CX" -q fmt --check || fail "cx fmt did not fix the formatting"
    expect_contains "$(cat src/bad.cpp)" "int tooled_bad(int x) {"
else
    echo "(skipped cx fmt: clang-format is not installed)"
fi
# The Windows CI image's clang-tidy can be older than its Visual Studio, whose STL then refuses it.
tidy_reads_std=1
if [[ -n "$WINDOWS" ]] && command -v clang-tidy >/dev/null; then
    printf '#include <format>\n#include <print>\nint main() { std::println("{}", 1); }\n' > "$WORK/tidy-probe.cpp"
    clang-tidy "--checks=-*,modernize-use-nullptr" "$WORK/tidy-probe.cpp" -- -std=c++23 >/dev/null 2>&1 || tidy_reads_std=""
fi
if [[ -z "$tidy_reads_std" ]]; then
    echo "(skipped cx lint: this clang-tidy can't parse this Visual Studio's <format> and <print>)"
elif command -v clang-tidy >/dev/null; then
    out="$("$CX" -q lint 2>&1)" || fail "cx lint failed on a new package: $out"
    printf 'void tooled_null() {\n    int* p = 0;\n    (void)p;\n}\n' > src/lintme.cpp
    if out="$("$CX" lint 2>&1)"; then fail "cx lint missed a seeded issue"; fi
    expect_contains "$out" "src/lintme.cpp:2:14: warning: use nullptr [modernize-use-nullptr]"
    "$CX" -q lint --fix >/dev/null 2>&1 || true
    expect_contains "$(cat src/lintme.cpp)" "int* p = nullptr;"
else
    echo "(skipped cx lint: clang-tidy is not installed)"
fi
if command -v doxygen >/dev/null; then
    printf '#pragma once\n/// Adds two numbers.\nint tooled_add(int a, int b);\n' > include/tooled/tooled.hpp
    "$CX" -q --offline doc
    [[ -f target/doc/tooled/index.html ]] || fail "cx doc did not write target/doc/tooled/index.html"
    expect_contains "$(cat target/doc/index.html)" 'href="tooled/index.html"'
    # Like `cargo doc`: dependencies too, linked from the package's pages; fresh ones are skipped.
    (cd "$WORK" && "$CX" -q new --lib tooldep --vcs none)
    printf '#pragma once\nnamespace tooldep {\n/// A point.\nstruct Point { int x, y; };\n}\n' \
        > "$WORK/tooldep/include/tooldep/tooldep.hpp"
    "$CX" -q add tooldep --path ../tooldep --public
    printf '#pragma once\n#include <tooldep/tooldep.hpp>\n/// Moves `p`.\ntooldep::Point tooled_move(tooldep::Point p);\n' \
        > include/tooled/tooled.hpp
    out="$("$CX" --offline doc 2>&1)"
    expect_contains "$out" "Documenting tooldep v0.1.0"
    grep -q 'href="../tooldep/' target/doc/tooled/*.html || fail "cx doc did not link to the dependency's docs"
    out="$("$CX" --offline doc 2>&1)"
    if [[ "$out" == *Documenting* ]]; then fail "cx doc generated fresh docs again: $out"; fi
    out="$("$CX" --offline doc --no-deps 2>&1)"
    expect_contains "$out" "documentation for 1 package"
    # Public API by default; src/ only with --document-private-items.
    printf 'namespace { int tooled_secret() { return 1; } }\n' >> src/tooled.cpp
    "$CX" -q --offline doc
    if grep -rq tooled_secret target/doc/tooled; then fail "a private function was documented"; fi
    "$CX" -q --offline doc --document-private-items
    grep -rq tooled_secret target/doc/tooled || fail "--document-private-items left out a private function"
else
    echo "(skipped cx doc: doxygen is not installed)"
fi
cd "$WORK"

step "CUDA sources behind a feature (built only where nvcc is)"
cd "$WORK"
"$CX" -q new gpuapp --vcs none
cd gpuapp
cat >> cx.toml <<'EOF'

[features]
cuda = []

[build.cuda]
required-features = ["cuda"]
EOF
mkdir -p include/gpuapp
echo 'int gpu_sum(int n);' > include/gpuapp/gpu.hpp
cat > src/gpu.cu <<'EOF'
#include <gpuapp/gpu.hpp>
__global__ void sum_kernel(int n, int* out) { atomicAdd(out, n); }
int gpu_sum(int n) {
    int devices = 0;
    if (cudaGetDeviceCount(&devices) != cudaSuccess || devices == 0) {
        return -1; // no GPU: the caller falls back to the CPU
    }
    int* out = nullptr;
    cudaMallocManaged(&out, sizeof(int));
    *out = 0;
    sum_kernel<<<1, 1>>>(n, out);
    cudaDeviceSynchronize();
    const int result = *out;
    cudaFree(out);
    return result;
}
EOF
cat > src/main.cpp <<'EOF'
#include <cstdio>
#ifdef CX_FEATURE_GPUAPP_CUDA
#include <gpuapp/gpu.hpp>
#endif
int main() {
    int sum = -1;
#ifdef CX_FEATURE_GPUAPP_CUDA
    sum = gpu_sum(6);
#endif
    if (sum < 0) {
        sum = 6; // the CPU path
    }
    std::printf("sum %d\n", sum);
}
EOF
# Without the feature, the CUDA source is left out and no toolkit is needed.
expect_eq "$("$CX" -q run 2>/dev/null)" "sum 6"
if command -v nvcc >/dev/null; then
    expect_eq "$("$CX" -q run --features cuda 2>/dev/null)" "sum 6"
    grep -q 'gpu.cu' target/debug/build/compile_commands.json || fail "gpu.cu was not compiled"
else
    if [[ -z "${CUDACXX:-}" ]]; then
        if out="$("$CX" build --features cuda 2>&1)"; then fail "a CUDA build without nvcc succeeded"; fi
        expect_contains "$out" "\`gpuapp\` has CUDA sources (.cu), but no CUDA compiler was found"
    fi
    echo "(skipped building CUDA: nvcc is not installed)"
fi
cd "$WORK"

step "cx mcp: build and test through the Model Context Protocol"
cd "$WORK"
"$CX" -q new mcpapp --vcs none
cd mcpapp
mkdir -p tests
echo 'int main() { return 1; }' > tests/fails.cpp
mcp_out="$(printf '%s\n' \
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{}}}' \
    '{"jsonrpc":"2.0","method":"notifications/initialized"}' \
    '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
    '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"build","arguments":{"release":true}}}' \
    '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"test"}}' | "$CX" mcp)"
expect_eq "$(printf '%s\n' "$mcp_out" | wc -l | tr -d ' ')" 4
expect_contains "$mcp_out" '"serverInfo":{"name":"cx"'
expect_contains "$mcp_out" '"name":"metadata"'
expect_contains "$mcp_out" '[cx exited with code 0 (success)]"}],"isError":false'
expect_contains "$mcp_out" '[cx exited with code 7 (tests-failed)]"}],"isError":true'
[[ -x target/release/mcpapp || -f target/release/mcpapp.exe ]] || fail "the build tool did not build"
cd "$WORK"

step "SYCL code behind a feature"
"$CX" -q new syclapp --vcs none
cd syclapp
cat >> cx.toml <<'EOF'

[features]
sycl = []

[build.sycl]
required-features = ["sycl"]
EOF
expect_contains "$("$CX" generate --features sycl >/dev/null 2>&1; cat target/cx/CMakeLists.txt)" \
    "target_link_options(cx_syclapp_bin PRIVATE -fsycl)"
"$CX" -q build >/dev/null 2>&1 || fail "the build without the sycl feature failed"
if out="$("$CX" build --features sycl 2>&1)"; then
    echo "(a SYCL compiler is installed: built with -fsycl)"
else
    expect_contains "$out" "doesn't accept -fsycl"
fi
cd "$WORK"

step "toolchains: compilers, a toolchain file with a runner, and min-version"
cd "$WORK"
"$CX" -q new tcapp --vcs none
cd tcapp
# <cstdio>, not <print>: the step uses the system's default g++ and clang++ (CC and CXX
# unset), which may predate <print> (Ubuntu 24.04's g++ is GCC 13).
cat > src/main.cpp <<'EOF'
#include <cstdio>
int main() {
#ifdef __clang__
    std::fputs("clang", stdout);
#else
    std::fputs("other", stdout);
#endif
#ifdef FROM_TOOLCHAIN_FILE
    std::fputs("+toolchain-file", stdout);
#endif
    std::puts("");
}
EOF
mkdir -p cmake
echo 'set(CMAKE_CXX_FLAGS_INIT "-DFROM_TOOLCHAIN_FILE=1")' > cmake/fake.cmake
printf '#!/bin/sh\necho "via runner"\nexec "$@"\n' > runner.sh
chmod +x runner.sh
printf '\n[target.fake-linux]\ncmake-toolchain-file = "cmake/fake.cmake"\nrunner = "%s"\n' "$WORK/tcapp/runner.sh" >> cx.toml
(
    unset CC CXX
    # On macOS, g++ is Apple Clang: it only counts when it doesn't define __clang__.
    if command -v clang++ >/dev/null && command -v g++ >/dev/null && [[ -z "$WINDOWS" ]] &&
        ! echo | g++ -dM -E -x c++ - 2>/dev/null | grep -q __clang__; then
        printf '\n[toolchain]\ncxx = "clang++"\n' >> cx.toml
        expect_eq "$("$CX" -q run 2>/dev/null)" "clang"
        # CXX in the environment wins, also over an existing build directory.
        out="$(CXX=g++ "$CX" build 2>&1)" || fail "the build with CXX=g++ failed: $out"
        expect_eq "$(CXX=g++ "$CX" -q run 2>/dev/null)" "other"
        expect_eq "$("$CX" -q run 2>/dev/null)" "clang"
    else
        echo "(skipped the compiler choice: needs clang++ and g++ that is GCC)"
    fi
    if [[ -z "$WINDOWS" ]]; then
        out="$("$CX" -q run --target fake-linux 2>/dev/null)"
        expect_contains "$out" "via runner"
        expect_contains "$out" "+toolchain-file"
        [[ -x target/fake-linux/debug/tcapp ]] || fail "--target did not build into target/fake-linux/debug"
    fi
    if out="$("$CX" build --target nope 2>&1)"; then fail "an unknown target was accepted"; fi
    expect_contains "$out" 'unknown target `nope`'
    mkdir -p .cx
    printf '[toolchain]\nmin-version = "999"\n' > .cx/config.toml
    if out="$("$CX" build 2>&1)"; then fail "min-version 999 was accepted"; fi
    expect_contains "$out" "toolchain.min-version"
    rm .cx/config.toml
)
cd "$WORK"

step "install: binaries, a library for plain CMake, from git, and uninstall"
cd "$WORK"
PREFIX="$WORK/prefix"
"$CX" -q new installme --vcs none
(cd installme && "$CX" -q install --root "$PREFIX" 2>/dev/null)
expect_eq "$("$PREFIX/bin/installme")" "Hello, world!"
expect_contains "$(cat "$PREFIX/.cx-installed.toml")" '"bin/installme'
# A library that bundles a native path dependency, used through find_package().
"$CX" -q new --lib instlib --vcs none
(
    cd instlib
    "$CX" -q add mathlib --path ../mathlib
    cat > include/instlib/instlib.hpp <<'EOF'
#pragma once
#include <mathlib/mathlib.hpp>
namespace instlib {
inline int answer() { return mathlib::add(40, 2); }
}
EOF
    "$CX" -q install --lib --root "$PREFIX" 2>/dev/null
)
[[ -f "$PREFIX/lib/cmake/instlib/instlibConfig.cmake" ]] || fail "no CMake package config was installed"
[[ -f "$PREFIX/include/mathlib/mathlib.hpp" ]] || fail "the bundled dependency's headers were not installed"
mkdir -p "$WORK/plain-consumer"
cat > "$WORK/plain-consumer/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(consumer CXX)
set(CMAKE_CXX_STANDARD 23)
find_package(instlib CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE instlib::instlib)
EOF
printf '#include <instlib/instlib.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", instlib::answer()); }\n' \
    > "$WORK/plain-consumer/main.cpp"
cmake -S "$WORK/plain-consumer" -B "$WORK/plain-consumer/build" -DCMAKE_PREFIX_PATH="$PREFIX" >/dev/null
cmake --build "$WORK/plain-consumer/build" --config Debug >/dev/null
consumer="$WORK/plain-consumer/build/consumer"
[[ -x "$consumer" ]] || consumer="$WORK/plain-consumer/build/Debug/consumer"
expect_eq "$("$consumer")" "42"
# From a git repository.
mkdir -p "$WORK/gittool/src"
printf '[package]\nname = "gittool"\nversion = "2.0.0"\n' > "$WORK/gittool/cx.toml"
printf '#include <print>\nint main() { std::println("gittool"); }\n' > "$WORK/gittool/src/main.cpp"
git -C "$WORK/gittool" init -q -b main
git -C "$WORK/gittool" add -A
git -C "$WORK/gittool" commit -qm v2
git -C "$WORK/gittool" tag v2
"$CX" -q install --git "${FILE_URL}$WORK/gittool" --tag v2 --root "$PREFIX" 2>/dev/null
expect_eq "$("$PREFIX/bin/gittool")" "gittool"
# Uninstalling removes exactly what was installed.
"$CX" -q uninstall instlib --root "$PREFIX"
[[ ! -e "$PREFIX/lib/cmake/instlib" && ! -e "$PREFIX/include/instlib" ]] || fail "uninstall left files behind"
[[ -x "$PREFIX/bin/installme" && -x "$PREFIX/bin/gittool" ]] || fail "uninstall removed other packages"
if out="$("$CX" uninstall nope --root "$PREFIX" 2>&1)"; then fail "uninstalling an unknown package succeeded"; fi
expect_contains "$out" "installed: gittool, installme"
cd "$WORK"

step "cx dist: release archives, their manifest and checksums, and an install script"
(
    cd "$WORK"
    rm -rf distapp && "$CX" -q new distapp --vcs none
    cd distapp
    echo "distapp's readme" > README.md
    printf '\n[dist]\ninclude = ["README.md", "generated/*"]\ninstallers = ["shell", "powershell"]\nurl = "%s"\nsbom = true\nstrip = true\n' \
        "${FILE_URL}$WORK/distreleases" >> cx.toml
    export SOURCE_DATE_EPOCH=1700000000
    "$CX" -q dist || fail "cx dist failed"
    ext=tar.gz
    [[ -n "$WINDOWS" ]] && ext=zip
    archive="$(cd target/dist && ls distapp-0.1.0-*."$ext")"
    [[ -n "$archive" ]] || fail "cx dist wrote no archive: $(ls target/dist)"
    for file in dist-manifest.toml SHA256SUMS install.sh install.ps1 distapp-0.1.0.cdx.json; do
        [[ -f "target/dist/$file" ]] || fail "cx dist wrote no $file"
    done
    expect_eq "$(cat target/dist/SHA256SUMS)" "$(sha256 "target/dist/$archive")  $archive"
    expect_contains "$(cat target/dist/dist-manifest.toml)" "sha256 = \"$(sha256 "target/dist/$archive")\""
    [[ ! -f target/dist/dist-manifest.toml.sig ]] || fail "an unsigned run left a signature"
    # A second run gives the same bytes.
    before="$(sha256 "target/dist/$archive")"
    "$CX" -q dist || fail "the second cx dist failed"
    expect_eq "$(sha256 "target/dist/$archive")" "$before"
    if [[ -z "$WINDOWS" ]]; then
        # The archive unpacks to a running program and the included files.
        mkdir -p unpacked && tar -xzf "target/dist/$archive" -C unpacked
        top="${archive%.tar.gz}"
        expect_eq "$(unpacked/"$top"/distapp)" "Hello, world!"
        expect_eq "$(cat unpacked/"$top"/README.md)" "distapp's readme"
        # install.sh installs it from a release in GitHub's layout.
        mkdir -p "$WORK/distreleases/latest/download" "$WORK/distreleases/download/v0.1.0"
        cp target/dist/* "$WORK/distreleases/latest/download/"
        cp target/dist/* "$WORK/distreleases/download/v0.1.0/"
        DISTAPP_INSTALL_DIR="$WORK/distbin" sh target/dist/install.sh 2>/dev/null || fail "install.sh failed"
        expect_eq "$("$WORK/distbin/distapp")" "Hello, world!"
        # A tampered archive is refused.
        printf 'x' >> "$WORK/distreleases/download/v0.1.0/$archive"
        if out="$(DISTAPP_INSTALL_DIR="$WORK/distbin2" sh target/dist/install.sh 2>&1)"; then
            fail "install.sh installed a tampered archive"
        fi
        expect_contains "$out" "but the release says sha256:"
    fi
    # --sign signs the manifest; --manifest-only describes the archives already there.
    "$CX" -q index keygen --out "$WORK/dist.key" > /dev/null
    "$CX" -q dist --manifest-only --sign "$WORK/dist.key" || fail "cx dist --manifest-only --sign failed"
    [[ -s target/dist/dist-manifest.toml.sig ]] || fail "--sign wrote no signature"
    printf 'other' > target/dist/distapp-0.1.0-x86_64-unknown-other.tar.gz
    "$CX" -q dist --manifest-only || fail "cx dist --manifest-only failed"
    expect_contains "$(cat target/dist/dist-manifest.toml)" 'platform = "x86_64-unknown-other"'
    expect_contains "$(cat target/dist/SHA256SUMS)" "distapp-0.1.0-x86_64-unknown-other.tar.gz"
    [[ ! -f target/dist/dist-manifest.toml.sig ]] || fail "the signature of the old manifest was kept"
    if out="$("$CX" dist --manifest-only --target x 2>&1)"; then fail "--manifest-only took --target"; fi
    # A package without programs has nothing to pack.
    cd "$WORK" && rm -rf distlib && "$CX" -q new distlib --lib --vcs none && cd distlib
    if out="$("$CX" dist 2>&1)"; then fail "cx dist packed a library"; fi
    expect_contains "$out" "has no programs"
)
cd "$WORK"

step "cx x and prebuilt binaries: run without installing, install without compiling"
(
    cd "$WORK"
    rm -rf xreg xtool xroot xroot2
    mkdir -p xreg && printf 'dl = "archives/{name}-{version}.tar.gz"\n' > xreg/config.toml
    export CX_REGISTRY="${FILE_URL}$WORK/xreg"
    "$CX" -q new xtool --vcs none
    cd xtool
    printf '#include <print>\nint main(int argc, char** argv) { std::println("xtool says {}", argc > 1 ? argv[1] : "-"); }\n' \
        > src/main.cpp
    edit 's/^\[package\]$/[package]\ndescription = "A tool"\nlicense = "MIT"/' cx.toml
    "$CX" -q publish --index "$WORK/xreg" --no-verify --no-semver-check || fail "publishing xtool failed"
    # Without binaries in the index, cx x builds once and reuses the build.
    out="$(cd "$WORK" && "$CX" x xtool -- one 2>&1)" || fail "cx x failed: $out"
    expect_contains "$out" "xtool says one"
    expect_contains "$out" "Finished"
    out="$(cd "$WORK" && "$CX" x xtool@0.1 -- two 2>&1)" || fail "the second cx x failed: $out"
    expect_contains "$out" "xtool says two"
    [[ "$out" != *"Finished"* ]] || fail "the second cx x built again: $out"
    expect_contains "$("$CX" cache info 2>&1)" "runs"
    if out="$("$CX" x --from xtool other 2>&1)"; then fail "cx x ran a program the package doesn't have"; fi
    expect_contains "$out" "has no program \`other\`"
    # 0.2.0 comes with the binaries cx dist wrote.
    edit 's/^version = "0.1.0"$/version = "0.2.0"/' cx.toml
    "$CX" -q dist || fail "cx dist failed"
    "$CX" -q publish --index "$WORK/xreg" --binaries target/dist --no-verify --no-semver-check ||
        fail "publishing with --binaries failed"
    expect_contains "$(cat "$WORK/xreg/xt/oo/xtool")" "[[version.binary]]"
    binary="$(cd "$WORK/xreg" && ls binaries/xtool/0.2.0/)"
    [[ -n "$binary" ]] || fail "the binary archive wasn't copied into the index"
    cd "$WORK"
    out="$("$CX" install xtool --root "$WORK/xroot" 2>&1)" || fail "cx install of a prebuilt binary failed: $out"
    expect_contains "$out" "prebuilt for"
    [[ "$out" != *"Finished"* ]] || fail "cx install compiled although a prebuilt binary was offered: $out"
    expect_eq "$("$WORK/xroot/bin/xtool" four)" "xtool says four"
    out="$("$CX" x xtool -- five 2>&1)" || fail "cx x with a prebuilt binary failed: $out"
    expect_contains "$out" "prebuilt for"
    expect_contains "$out" "xtool says five"
    # --build compiles anyway; a tampered binary is refused.
    out="$("$CX" install xtool --build --root "$WORK/xroot2" 2>&1)" || fail "cx install --build failed: $out"
    expect_contains "$out" "Finished"
    printf 'x' >> "$WORK/xreg/binaries/xtool/0.2.0/$binary"
    if out="$("$CX" install xtool --root "$WORK/xroot2" 2>&1)"; then fail "a tampered binary was installed"; fi
    expect_contains "$out" "but the index says"
)
cd "$WORK"

step "build scripts: [[generate]] and build.cmake"
cd "$WORK"
"$CX" -q new genapp --vcs none
cd genapp
mkdir -p tools data
cat > tools/embed.sh <<'EOF'
#!/bin/sh
# embed.sh INPUT OUTPUT: a header with INPUT's text, and a log of each run.
printf '#pragma once\ninline const char* message() { return "%s"; }\n' "$(cat "$1")" > "$2"
echo run >> runs.log
EOF
chmod +x tools/embed.sh
embed='"tools/embed.sh"' embed_file=tools/embed.sh
if [[ -n "$WINDOWS" ]]; then
    # Windows can't run a shell script as a program: the same generator as a CMake script.
    cat > tools/embed.cmake <<'EOF'
file(STRINGS "${CMAKE_ARGV3}" text LIMIT_COUNT 1)
file(WRITE "${CMAKE_ARGV4}" "#pragma once\ninline const char* message() { return \"${text}\"; }\n")
file(APPEND runs.log "run\n")
EOF
    embed='"cmake", "-P", "tools/embed.cmake"' embed_file=tools/embed.cmake
fi
echo hello > data/msg.txt
printf 'int generated_answer() { return 42; }\n' > data/answer.in
cat >> cx.toml <<EOF

[[generate]]
command = [$embed, "data/msg.txt", "{out}/message.hpp"]
inputs = ["data/msg.txt", "$embed_file"]
outputs = ["message.hpp"]

[[generate]]
command = ["cmake", "-E", "copy", "data/answer.in", "{out}/answer.cpp"]
inputs = ["data/answer.in"]
outputs = ["answer.cpp"]
EOF
echo 'target_compile_definitions(${CX_LIB_TARGET} PUBLIC FROM_BUILD_SCRIPT="${CX_PACKAGE_NAME}")' > build.cmake
cat > src/main.cpp <<'EOF'
#include <message.hpp>
#include <print>
int generated_answer();
int main() { std::println("{} {} {}", message(), generated_answer(), FROM_BUILD_SCRIPT); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "hello 42 genapp"
expect_eq "$("$CX" -q run 2>/dev/null)" "hello 42 genapp"
expect_eq "$(wc -l < runs.log | tr -d ' ')" "1"   # an unchanged input doesn't re-run it
echo bye > data/msg.txt
expect_eq "$("$CX" -q run 2>/dev/null)" "bye 42 genapp"
expect_eq "$(wc -l < runs.log | tr -d ' ')" "2"
edit 's/^command = .*"data\/msg.txt"/command = ["no-such-generator-tool", "data\/msg.txt"/' cx.toml
if out="$("$CX" build 2>&1)"; then fail "a generator with a missing tool was accepted"; fi
# (CMake wraps the message, so check its parts.)
expect_contains "$out" "the generator \`no-such-generator-tool\` of package 'genapp'"
expect_contains "$out" "which was not found"
cd "$WORK"

step "profiles: a profile's standard replaces package.standard for the members"
cd "$WORK"
"$CX" -q new stdprof --vcs none
cd stdprof
edit 's/^standard = 23/standard = 20/' cx.toml
cat >> cx.toml <<'EOF'

[profile.cxx23]
inherits = "debug"
standard = 23
EOF
cat > src/main.cpp <<'EOF'
#include <cstdio>
#ifdef _MSVC_LANG // MSVC leaves __cplusplus at 199711L
constexpr long standard = _MSVC_LANG;
#else
constexpr long standard = __cplusplus;
#endif
int main() { std::printf("%s\n", standard > 202002L ? "c++23" : "c++20"); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "c++20"
expect_eq "$("$CX" -q run --profile cxx23 2>/dev/null)" "c++23"
expect_contains "$("$CX" metadata --profile cxx23)" '"standard":23'
expect_contains "$("$CX" metadata)" '"standard":20'
expect_contains "$("$CX" why --profile cxx23 --flag -std=c++23 2>&1)" "profile.cxx23.standard = 23"
printf '\n[profile.old]\ninherits = "debug"\nstandard = 17\n' >> cx.toml
if out="$("$CX" build --profile old 2>&1)"; then fail "a profile lowering the standard was accepted"; fi
expect_contains "$out" "a profile may only raise the standard"
cd "$WORK"

step "modules: optional module units behind a feature"
cd "$WORK"
"$CX" -q new --lib optmod --vcs none
rm -rf optmod/src optmod/tests
mkdir -p optmod/modules
cat > optmod/include/optmod/optmod.hpp <<'EOF'
#pragma once
namespace optmod {
inline int twice(int x) { return 2 * x; }
}
EOF
cat > optmod/modules/optmod.cppm <<'EOF'
module;
#include <optmod/optmod.hpp>
export module optmod;
export namespace optmod {
using optmod::twice;
}
EOF
cat >> optmod/cx.toml <<'EOF'

[features]
module = []

[lib]
modules = { files = ["modules/*.cppm"], required-features = ["module"] }
EOF
expect_contains "$(cd optmod && "$CX" package --list 2>/dev/null)" "modules/optmod.cppm"
# Without the feature: a header-only library that needs no module support.
"$CX" -q new usehdr --vcs none
cd usehdr
"$CX" -q add optmod --path ../optmod
printf '#include <optmod/optmod.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", optmod::twice(21)); }\n' > src/main.cpp
out="$(CX_BUILD_BACKEND=cmake "$CX" -q build 2>&1)" || fail "the header-only use of an optional module failed: $out"
grep -q 'VERSION 3.25' target/cx/CMakeLists.txt || fail "an optional module that is off required CMake 3.28"
if grep -q 'CXX_MODULES' target/cx/CMakeLists.txt; then fail "an optional module that is off was built"; fi
expect_eq "$("$CX" -q run 2>/dev/null)" "42"
cd "$WORK"
# With the feature: a dependent imports it.
"$CX" -q new usemod --vcs none
cd usemod
"$CX" -q add optmod --path ../optmod --features module
printf 'import optmod;\n#include <cstdio>\nint main() { std::printf("%%d\\n", optmod::twice(21)); }\n' > src/main.cpp
if out="$("$CX" -q run 2>&1)"; then
    expect_contains "$out" "42"
else
    case "$out" in
        *"C++20 modules, which need the Ninja generator"*) ;;
        *"Clang builds with \`clang-scan-deps\`, but there is none"*) echo "(optional modules: no clang-scan-deps)" ;;
        *"C++20 modules, which CMake can't build with"*) echo "(optional modules: the compiler can't build them)" ;;
        *) fail "an optional modules build failed without saying why: $out" ;;
    esac
fi
cd "$WORK"
edit 's/required-features = \["module"\]/required-features = ["nope"]/' optmod/cx.toml
if out="$(cd optmod && "$CX" build 2>&1)"; then fail "an undefined module feature was accepted"; fi
expect_contains "$out" "\`lib.modules.required-features\` names the feature \`nope\`"

step "modules: a library exports a module and a binary imports it (needs Ninja)"
cd "$WORK"
"$CX" -q new --lib geom --vcs none
rm -rf geom/src/geom.cpp geom/include geom/tests
cat > geom/src/geom.cppm <<'EOF'
export module geom;
export namespace geom {
int area(int w, int h) { return w * h; }
}
EOF
"$CX" -q new modapp --vcs none
cd modapp
"$CX" -q add geom --path ../geom
printf 'import geom;\n#include <cstdio>\nint main() { std::printf("%%d\\n", geom::area(6, 7)); }\n' > src/main.cpp
# cx uses Ninja when it has one (in PATH, or managed by cx); without it the
# build must fail with a clear message instead.
if out="$("$CX" -q run 2>&1)"; then
    expect_contains "$out" "42"
    # `import std` never needs CMake's experimental gate: cx finds the module's sources
    # itself. A compiler that can't build it gets an error naming the ones that can.
    edit 's/^standard = 23/standard = 23\nimport-std = true/' cx.toml
    printf 'import std;\nimport geom;\nint main() { std::println("{}", geom::area(6, 7)); }\n' > src/main.cpp
    if out="$("$CX" -q run 2>&1)"; then
        expect_contains "$out" "42"
    else
        case "$out" in
            *"\`import std\` needs Clang 18 or newer"*) echo "(import std: the compiler can't build the module)" ;;
            *"which lists the standard library's module sources"*) echo "(import std: no module sources)" ;;
            *) fail "an import std build failed without saying why: $out" ;;
        esac
    fi
else
    # Without Ninja, or with a compiler CMake can't scan for modules (AppleClang, Clang without
    # clang-scan-deps), the error says what to do.
    case "$out" in
        *"C++20 modules, which need the Ninja generator"*) ;;
        *"Clang builds with \`clang-scan-deps\`, but there is none"*) echo "(modules: no clang-scan-deps)" ;;
        *"C++20 modules, which CMake can't build with"*) echo "(modules: the compiler can't build them)" ;;
        *) fail "a modules build failed without saying why: $out" ;;
    esac
fi
cd "$WORK"

step "import std: cx new --modules, one cached module per compiler and standard (needs Clang and Ninja)"
# Clang reads a prebuilt standard library module, so cx builds it once in <cache>/std-modules/
# and every project with the same compiler, standard and flags reuses it.
(
    cd "$WORK"
    if ! command -v ninja >/dev/null || ! command -v clang++ >/dev/null; then
        echo "(skipped: needs Ninja and clang++)"
        exit 0
    fi
    export CXX=clang++ CC=clang
    rm -rf stdmods stdmods2 && "$CX" -q new stdmods --modules --vcs none 2>/dev/null
    grep -q '^import-std = true' stdmods/cx.toml || fail "cx new --modules doesn't set import-std"
    grep -q '^import std;' stdmods/src/main.cpp || fail "cx new --modules doesn't use import std"
    if ! out="$(cd stdmods && "$CX" run 2>&1)"; then
        case "$out" in
            *"\`import std\` needs Clang 18 or newer"*|*"module sources"*|*"clang-scan-deps"*)
                echo "(skipped: this clang++ can't build the std module)"
                exit 0
                ;;
        esac
        fail "cx new --modules didn't build: $out"
    fi
    expect_contains "$out" "Hello, world!"
    expect_contains "$out" "Compiling std module"
    expect_contains "$("$CX" cache info 2>&1)" "std-modules"
    # A second project with the same compiler and standard compiles no std module.
    "$CX" -q new stdmods2 --modules --vcs none 2>/dev/null
    out="$(cd stdmods2 && "$CX" run -v 2>&1)" || fail "the second import std project failed: $out"
    expect_contains "$out" "Hello, world!"
    [[ "$out" != *"Compiling std module"* ]] || fail "the cached std module was compiled again"
    [[ "$out" != *"std.cc"* && "$out" != *"std.cppm"* ]] || fail "a std module source was compiled: $out"
    # Another standard is another module (GCC's, cached by the Ninja backend, may be there too).
    before="$(find "$CX_HOME/std-modules" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ')"
    edit 's/^standard = 23/standard = 26/' stdmods2/cx.toml
    out="$(cd stdmods2 && "$CX" run 2>&1)" || fail "import std with C++26 failed: $out"
    expect_contains "$out" "C++26"
    expect_eq "$(find "$CX_HOME/std-modules" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ')" "$((before + 1))"
    # --std below 23 can't import std.
    if out="$("$CX" new stdold --modules --std 20 --vcs none 2>&1)"; then fail "--modules --std 20 was accepted"; fi
    expect_contains "$out" "needs C++23 or newer"
)
cd "$WORK"

# Fails unless two build trees compile every source with the same flags: defines and include
# directories in the same order, the rest in any; files in a build tree (unity sources,
# precompiled headers) count by their path below it.
same_flags() {
    # MSVC's command lines aren't comparable like this: other quoting, and /Fo and /Fd name each backend's files.
    [[ -z "$WINDOWS" ]] || return 0
    "$PYTHON" -I - "$1" "$2" <<'PY' || fail "the backends compile differently ($1, $2)"
import json, os, shlex, sys
def flags(build):
    out = {}
    root = os.path.abspath(build)
    for e in json.load(open(os.path.join(build, "compile_commands.json"))):
        args = e.get("arguments") or shlex.split(e["command"])
        keep, skip = [], False
        for a in args[1:]:
            if skip:
                skip = False
                continue
            if a in ("-o", "-MF", "-MT"):
                skip = True
                continue
            if a in ("-c", "-MD", e["file"]):
                continue
            keep.append(a.replace(root, "<build>"))
        ordered = [a for i, a in enumerate(keep) if a.startswith(("-D", "-I")) or (i and keep[i - 1] == "-isystem")]
        out[os.path.normpath(e["file"]).replace(root, "<build>")] = (sorted(keep), ordered)
    return out
cmake, ninja = flags(sys.argv[1]), flags(sys.argv[2])
bad = [f for f in cmake if f in ninja and cmake[f] != ninja[f]]
for f in bad:
    print(f, "cmake:", sorted(set(cmake[f][0]) - set(ninja[f][0])), "ninja:", sorted(set(ninja[f][0]) - set(cmake[f][0])))
    if cmake[f][1] != ninja[f][1]:
        print("  defines and includes, in order:", cmake[f][1], ninja[f][1])
only = sorted(set(cmake) ^ set(ninja))
if only:
    print("compiled by one backend only:", only)
sys.exit(1 if bad or only or not cmake else 0)
PY
}

step "build backends: build.backend = \"ninja\" builds without CMake's configure; \"auto\" falls back"
(
    cd "$WORK"
    if ! command -v ninja >/dev/null || [[ -n "$WINDOWS" ]]; then
        echo "(skipped: needs Ninja, on Linux or macOS)"
        exit 0
    fi
    rm -rf nb && "$CX" -q new --lib nb --vcs none
    printf '#include <nb/nb.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", nb::add(20, 22)); }\n' \
        > nb/src/main.cpp
    cd nb
    printf '\n[features]\ndefault = ["fast"]\nfast = []\n' >> cx.toml
    out="$(CX_BUILD_BACKEND=ninja "$CX" run 2>&1)" || fail "the Ninja backend failed: $out"
    expect_contains "$out" "42"
    [[ -f target/debug/cx-ninja/build.ninja ]] || fail "no build.ninja in target/debug/cx-ninja"
    [[ ! -e target/debug/build ]] || fail "the Ninja backend ran CMake's configure"
    [[ -L compile_commands.json || -f compile_commands.json ]] || fail "no compile_commands.json in the project"
    CX_BUILD_BACKEND=ninja "$CX" -q test >/dev/null || fail "cx test with the Ninja backend failed"
    expect_eq "$(CX_BUILD_BACKEND=ninja "$CX" -q test --list 2>/dev/null)" "test_nb"
    # The same flags as the CMake backend for every source (order aside).
    CX_BUILD_BACKEND=cmake "$CX" -q test >/dev/null 2>&1 || fail "the CMake build failed"
    CX_BUILD_BACKEND=ninja "$CX" -q test >/dev/null || fail "the Ninja build failed"
    same_flags target/debug/build target/debug/cx-ninja
    # CFLAGS, CXXFLAGS and LDFLAGS reach every compile and link, as CMake applies them, and a changed
    # value takes effect in a build tree that was configured with another (CMake alone would keep the old).
    rm -rf ../nb-env && cp -R . ../nb-env && rm -rf ../nb-env/target
    (
        cd ../nb-env
        export CXXFLAGS=-DCX_FROM_ENV=1 LDFLAGS=-Wl,-rpath,/cx-from-env
        CX_BUILD_BACKEND=cmake "$CX" -q build >/dev/null 2>&1 || fail "the CMake build with CXXFLAGS failed"
        CX_BUILD_BACKEND=ninja "$CX" -q build >/dev/null || fail "the Ninja build with CXXFLAGS failed"
        grep -q -- "-DCX_FROM_ENV=1" target/debug/cx-ninja/compile_commands.json || fail "CXXFLAGS didn't reach Ninja"
        grep -q -- "-Wl,-rpath,/cx-from-env" target/debug/cx-ninja/build.ninja || fail "LDFLAGS didn't reach Ninja"
        same_flags target/debug/build target/debug/cx-ninja
        export CXXFLAGS=-DCX_FROM_ENV=2
        for backend in cmake ninja; do
            CX_BUILD_BACKEND=$backend "$CX" -q build >/dev/null 2>&1 || fail "$backend: a changed CXXFLAGS failed"
        done
        unset CXXFLAGS LDFLAGS
        for tree in build cx-ninja; do
            grep -q -- "-DCX_FROM_ENV=2" "target/debug/$tree/compile_commands.json" ||
                fail "$tree: a changed CXXFLAGS was ignored"
        done
        for backend in cmake ninja; do
            CX_BUILD_BACKEND=$backend "$CX" -q build >/dev/null 2>&1 || fail "$backend: the build without CXXFLAGS failed"
        done
        if grep -q "CX_FROM_ENV" target/debug/build/compile_commands.json target/debug/cx-ninja/compile_commands.json; then
            fail "an unset CXXFLAGS still reached the compiler"
        fi
        # So does a toolchain file in the environment, which CMake reads itself: the package's own
        # sources must be compiled like the dependencies CMake builds.
        echo 'set(CMAKE_CXX_FLAGS_INIT "-DCX_FROM_TOOLCHAIN=1")' > env-toolchain.cmake
        export CMAKE_TOOLCHAIN_FILE="$PWD/env-toolchain.cmake"
        for backend in cmake ninja; do
            CX_BUILD_BACKEND=$backend "$CX" -q build >/dev/null 2>&1 || fail "$backend: CMAKE_TOOLCHAIN_FILE failed"
        done
        for tree in build cx-ninja; do
            grep -q -- "-DCX_FROM_TOOLCHAIN=1" "target/debug/$tree/compile_commands.json" ||
                fail "$tree: CMAKE_TOOLCHAIN_FILE was ignored"
        done
        same_flags target/debug/build target/debug/cx-ninja
        unset CMAKE_TOOLCHAIN_FILE
        CX_BUILD_BACKEND=ninja "$CX" -q build >/dev/null 2>&1 || fail "the build without CMAKE_TOOLCHAIN_FILE failed"
        if grep -q "CX_FROM_TOOLCHAIN" target/debug/cx-ninja/compile_commands.json; then
            fail "an unset CMAKE_TOOLCHAIN_FILE still reached the compiler"
        fi
    )
    rm -rf ../nb-env
    # The compiler is asked what it is once, then again only when its program changes (as CMake
    # keeps its compiler identification): a wrapper logs every question.
    rm -rf ../nb-probe && cp -R . ../nb-probe && rm -rf ../nb-probe/target
    printf '#!/bin/sh\ncase "$*" in *-dM*) echo probe >> "%s/cxx-probes.log" ;; esac\nexec c++ "$@"\n' "$WORK" \
        > "$WORK/cxx-probe-wrapper"
    chmod +x "$WORK/cxx-probe-wrapper"
    rm -f "$WORK/cxx-probes.log"
    for i in 1 2; do
        (cd ../nb-probe && CXX="$WORK/cxx-probe-wrapper" CX_BUILD_BACKEND=ninja "$CX" -q build >/dev/null 2>&1) ||
            fail "the build with a wrapped compiler failed"
    done
    expect_eq "$(wc -l < "$WORK/cxx-probes.log" | tr -d ' ')" "1"
    touch -t 200001010000 "$WORK/cxx-probe-wrapper"
    (cd ../nb-probe && CXX="$WORK/cxx-probe-wrapper" CX_BUILD_BACKEND=ninja "$CX" -q build >/dev/null 2>&1) ||
        fail "the build with a changed compiler failed"
    expect_eq "$(wc -l < "$WORK/cxx-probes.log" | tr -d ' ')" "2"
    rm -rf ../nb-probe
    # A system dependency: CMake looks for it in the dependencies' project, and a missing one fails
    # there as it would with the CMake backend.
    edit 's/^\[dependencies\]$/[dependencies]\nnbsys = { system = "NbNoSuchPackage" }/' cx.toml
    if out="$(CX_BUILD_BACKEND=ninja "$CX" build 2>&1)"; then fail "a missing system package was found"; fi
    expect_contains "$out" "NbNoSuchPackage"
    edit 's/^nbsys = .*\n//' cx.toml
    mkdir -p .cx && printf '[build]\nbackend = "fast"\n' > .cx/config.toml
    if out="$("$CX" build 2>&1)"; then fail "an unknown backend was accepted"; fi
    expect_contains "$out" "build.backend"
    rm -rf .cx
    cd "$WORK"
    # The examples that are cx packages only build and pass their tests with the Ninja backend.
    rm -rf nb-examples && cp -R "$EXAMPLES" nb-examples && cd nb-examples && rm -rf ./*/target ./*/cx.lock
    export CX_BUILD_BACKEND=ninja
    expect_eq "$(cd 01-hello && "$CX" -q run -- Ada 2>/dev/null)" "Hello, Ada!"
    (cd 02-library && "$CX" -q test >/dev/null 2>&1) || fail "02-library: cx test failed with the Ninja backend"
    expect_eq "$(cd 03-c-project && "$CX" -q run -- 3 4 + 2 '*' 2>/dev/null)" "14"
    (cd 04-workspace && "$CX" -q test >/dev/null 2>&1) || fail "04-workspace: cx test failed with the Ninja backend"
    expect_eq "$(cd 05-features && "$CX" -q run --features shout 2>/dev/null)" "HELLO, WORLD!"
    expect_eq "$(cd 09-shared-library && "$CX" -q run 2>/dev/null)" "|(3, 4)| = 5"
    (cd 09-shared-library && "$CX" -q test >/dev/null 2>&1) || fail "09-shared-library: cx test failed"
    if out="$(cd 11-modules && "$CX" -q run 2>&1)"; then
        expect_contains "$out" "area 42, perimeter 26"
    else
        echo "(11-modules: this compiler can't build modules: $out)"
    fi
    # build.module-scan = "p1689": the compilers' scans decide module edges, so an import in a
    # false #if doesn't count, and running Ninja by hand after editing imports is enough.
    rm -rf 11-p1689 && cp -R 11-modules 11-p1689 && rm -rf 11-p1689/target
    printf '#if 0\nimport nowhere;\n#endif\n' | cat - 11-p1689/src/main.cpp > 11-p1689/main.tmp && mv 11-p1689/main.tmp 11-p1689/src/main.cpp
    if out="$(cd 11-p1689 && CX_MODULE_SCAN=p1689 "$CX" -q run 2>&1)"; then
        expect_contains "$out" "area 42, perimeter 26"
        printf 'export module extra;\nexport int answer() { return 42; }\n' > 11-p1689/src/extra.cppm
        (cd 11-p1689 && CX_MODULE_SCAN=p1689 "$CX" -q build >/dev/null 2>&1) || fail "11-p1689: the build failed"
        edit 's/^import shapes;/import shapes;\nimport extra;\nint use_extra() { return answer(); }/' 11-p1689/src/main.cpp
        ninja -C 11-p1689/target/debug/cx-ninja >/dev/null || fail "Ninja alone didn't follow the new import"
        if out="$(cd 11-p1689 && "$CX" -q build 2>&1)"; then fail "the textual scan didn't read the import in #if 0"; fi
        expect_contains "$out" "\`nowhere\`"
    else
        echo "(11-p1689: this compiler can't scan modules: $out)"
    fi
    # cx install copies the program and its shared library.
    (cd 09-shared-library && "$CX" -q install --root "$WORK/nb-install" >/dev/null 2>&1) || fail "cx install failed"
    expect_eq "$("$WORK/nb-install/bin/vecmath")" "|(3, 4)| = 5"
    [[ -f "$WORK/nb-install/lib/libvecmath.so" || -f "$WORK/nb-install/lib/libvecmath.dylib" ]] ||
        fail "the shared library wasn't installed"
    # [[generate]] with a build-dependency's program, precompiled headers, unity builds and
    # test cases: the same commands as with CMake.
    expect_contains "$(cd 07-codegen && "$CX" -q run 2>/dev/null)" "generated header"
    [[ -f 07-codegen/target/debug/cx-ninja/cx_tools/embed/embed ]] || fail "07-codegen didn't use Ninja"
    expect_eq "$(cd 08-profiles && "$CX" -q run 2>/dev/null)" "profiles: assertions on"
    expect_eq "$(cd 08-profiles && "$CX" -q run --profile ci 2>/dev/null)" "profiles: assertions off"
    [[ -f 08-profiles/target/ci/cx-ninja/CMakeFiles/cx_profiles.dir/Unity/unity_0_cxx.cxx ]] ||
        fail "08-profiles' unity build didn't use Ninja"
    expect_eq "$(cd 22-test-cases-and-baselines && "$CX" -q test --list 2>/dev/null | sed -n 1p)" \
        "checksums/adler32/empty"
    (cd 22-test-cases-and-baselines && "$CX" -q test fnv1a >/dev/null 2>&1) || fail "22: cx test fnv1a failed"
    for example in 07-codegen:debug 08-profiles:debug 08-profiles:ci 22-test-cases-and-baselines:debug; do
        dir="${example%%:*}" profile="${example##*:}"
        (cd "$dir" && CX_BUILD_BACKEND=cmake "$CX" -q test --profile "$profile" >/dev/null 2>&1) ||
            fail "$dir: the CMake build failed"
        same_flags "$dir/target/$profile/build" "$dir/target/$profile/cx-ninja"
    done
    # A plain CMake dependency: CMake builds it as an external step, the rest is Ninja's.
    rm -rf 06-plain && cp -R 06-cmake-interop 06-plain && rm -rf 06-plain/target && edit 's/^Threads = .*\n//' 06-plain/cx.toml
    expect_eq "$(cd 06-plain && "$CX" -q run --features loud 2>/dev/null)" "HELLO FROM GREET, on 4 threads"
    expect_eq "$(cd 06-plain && "$CX" -q run 2>/dev/null)" "hello from greet, on 4 threads"
    [[ -f 06-plain/target/debug/cx-ninja/cmake-deps/build/CMakeCache.txt ]] || fail "06-plain didn't use the Ninja backend"
    (cd 06-plain && CX_BUILD_BACKEND=cmake "$CX" -q build >/dev/null 2>&1) || fail "06-plain: the CMake build failed"
    same_flags 06-plain/target/debug/build 06-plain/target/debug/cx-ninja
    # A package that uses another one, both used by the program: the used library comes last, also when its
    # name is first and the program calls only the other.
    mkdir -p link-order/{base,user,app/src}
    printf 'cmake_minimum_required(VERSION 3.20)\nproject(base C)\nadd_library(base STATIC base.c)\n' > link-order/base/CMakeLists.txt
    printf 'int base(void) { return 7; }\n' > link-order/base/base.c
    printf 'cmake_minimum_required(VERSION 3.20)\nproject(user C)\nadd_library(user STATIC user.c)\ntarget_link_libraries(user PRIVATE base)\n' > link-order/user/CMakeLists.txt
    printf 'int base(void);\nint user(void) { return base(); }\n' > link-order/user/user.c
    printf '[package]\nname = "app"\nversion = "0.1.0"\n[dependencies]\nbase = { path = "../base", targets = ["base"] }\nuser = { path = "../user", targets = ["user"] }\n' > link-order/app/cx.toml
    printf '#include <cstdio>\nextern "C" int user(void);\nint main() { std::printf("%%d\\n", user()); }\n' > link-order/app/src/main.cpp
    expect_eq "$(cd link-order/app && CX_BUILD_BACKEND=ninja "$CX" -q run 2>/dev/null)" "7"
    # A system dependency too (CMake finds it in the dependencies' project)...
    expect_eq "$(cd 06-cmake-interop && CX_BUILD_BACKEND=auto "$CX" -q run 2>/dev/null | sed -n 1p)" \
        "$(cd 06-cmake-interop && CX_BUILD_BACKEND=cmake "$CX" -q run 2>/dev/null | sed -n 1p)"
    [[ -f 06-cmake-interop/target/debug/cx-ninja/build.ninja ]] || fail "06-cmake-interop didn't use the Ninja backend"
    # CMake builds only what it has to: greet's library, not the found Threads (nothing to build).
    shim_step="$(grep -A1 '^build cx_cmake_dependencies' 06-cmake-interop/target/debug/cx-ninja/build.ninja)"
    expect_contains "$shim_step" "cx_probe_greet"
    [[ "$shim_step" != *cx_probe_Threads* ]] || fail "the found Threads got a build step: $shim_step"
    # ...but "auto" uses CMake where the Ninja backend can't build (a `build.cmake` script, CMake code).
    rm -rf nb-script && "$CX" -q new nb-script --vcs none && printf '# build steps in CMake\n' > nb-script/build.cmake
    out="$(cd nb-script && CX_BUILD_BACKEND=auto "$CX" build -v 2>&1)" || fail "nb-script failed: $out"
    expect_contains "$out" "has a \`build.cmake\`"
    [[ ! -e nb-script/target/debug/cx-ninja ]] || fail "a build.cmake package used the Ninja backend"
)
cd "$WORK"

step "languages: c-flags, cxx-flags, c-standard and interface-standard in a package with C and C++"
if [[ -n "$WINDOWS" ]] || ! command -v ninja >/dev/null; then
    echo "(skipped: needs Ninja, on Linux or macOS)"
else
(
    mkdir -p langs/include/langs langs/src && cd langs
    cat > cx.toml <<'TOML'
[package]
name = "langs"
standard = 23
interface-standard = 17
c-standard = 11

[build]
c-flags = ["-Wstrict-prototypes"]
cxx-flags = ["-fno-rtti", "-DANGLE=(3>2)"]

[profile.debug]
c-flags = ["-DONLY_C=1"]
cxx-flags = ["-DONLY_CXX=1"]
TOML
    printf '#pragma once\n#ifdef __cplusplus\nextern "C"\n#endif\nint c_part(void);\nint cxx_part();\n' \
        > include/langs/langs.h
    cat > src/c_part.c <<'C'
#include <langs/langs.h>
#if __STDC_VERSION__ != 201112L || defined(ONLY_CXX) || defined(ANGLE)
#error "wrong flags for a C source"
#endif
int c_part(void) { return 20; }
C
    cat > src/cxx_part.cpp <<'CPP'
#include <langs/langs.h>
#if __cplusplus <= 202002L || defined(__GXX_RTTI) || !ANGLE || defined(ONLY_C)
#error "wrong flags for a C++ source"
#endif
int cxx_part() { return 22; }
CPP
    printf '#include <langs/langs.h>\n#include <cstdio>\nint main() { std::printf("%%d\\n", c_part() + cxx_part()); }\n' \
        > src/main.cpp
    for backend in cmake ninja; do
        out="$(CX_BUILD_BACKEND=$backend "$CX" run 2>&1)" || fail "$backend: the package with C and C++ failed: $out"
        expect_contains "$out" "42"
    done
    same_flags target/debug/build target/debug/cx-ninja
    # The profile's reach the root package only.
    expect_eq "$(grep -c -- "-DONLY_C=1" target/debug/cx-ninja/compile_commands.json)" "1"
    expect_eq "$(grep -c -- "-DONLY_CXX=1" target/debug/cx-ninja/compile_commands.json)" "2"
    expect_contains "$("$CX" why --flag=-fno-rtti 2>&1)" 'cxx-flags'
    # A C++17 program uses the C++23 library, and compiles as C++17.
    mkdir -p ../langs-user/src && cd ../langs-user
    printf '[package]\nname = "langs-user"\nstandard = 17\n[dependencies]\nlangs = { path = "../langs" }\n' > cx.toml
    printf '#include <langs/langs.h>\n#if __cplusplus != 201703L\n#error "not C++17"\n#endif\nint main() { return c_part() - 20; }\n' \
        > src/main.cpp
    for backend in cmake ninja; do
        out="$(CX_BUILD_BACKEND=$backend "$CX" run 2>&1)" || fail "$backend: a C++17 user of the library failed: $out"
        [[ "$out" != *"needs C++"* ]] || fail "$backend: a warning about a standard the headers don't need: $out"
    done
    same_flags target/debug/build target/debug/cx-ninja
)
fi
cd "$WORK"

step "build scripts: build.cpp under both backends, its stamps and its clean environment"
(
    cd "$WORK"
    rm -rf bsdep bsapp
    "$CX" -q new --lib bsdep --vcs none
    # A dependency's script: a generated header in CX_OUT_DIR, passed on to its users.
    cat > bsdep/build.cpp <<'EOF'
#include <cx/build.h>
#include <string>
int main() {
    std::string text = "#pragma once\n#define BSDEP_OS \"";
    text += cx_target_os();
    text += "\"\n";
    cx_write_out("include/bsdep_config.h", text.c_str());
    cx_add_out_include_dir("include");
    return 0;
}
EOF
    "$CX" -q new bsapp --vcs none
    cd bsapp
    edit 's/^\[dependencies\]/[dependencies]\nbsdep = { path = "..\/bsdep" }/' cx.toml
    printf '\n[features]\ndefault = ["loud"]\nloud = []\n' >> cx.toml
    echo 7 > version.txt
    cat > build.cpp <<'EOF'
#include <cx/build.h>
#include <cstdio>
#include <cstdlib>
#include <string>
int main() {
    // A log of the runs, next to the package (the e2e counts them).
    if (std::FILE* log = std::fopen("runs.log", "a")) {
        std::fputs("run\n", log);
        std::fclose(log);
    }
    std::string version = "0";
    if (std::FILE* f = std::fopen("version.txt", "r")) {
        char line[64] = {};
        if (std::fgets(line, sizeof line, f) != nullptr) {
            version = std::string{line}.substr(0, std::string{line}.find('\n'));
        }
        std::fclose(f);
    }
    std::string source = "int script_version() { return " + version + "; }\n";
    cx_write_out("gen/version.cpp", source.c_str());
    cx_add_out_source("gen/version.cpp");
    cx_add_define(cx_feature("loud") ? "LOUD=1" : "LOUD=0");
    cx_add_define(std::getenv("BS_SECRET") == nullptr ? "SEES_SECRET=0" : "SEES_SECRET=1");
    std::string flavor = "FLAVOR=\"" + std::string{cx_env("BS_FLAVOR")} + "\"";
    cx_add_define(flavor.c_str());
    cx_rerun_if_changed("version.txt");
    cx_rerun_if_changed("build.cpp");
    cx_rerun_if_env_changed("BS_FLAVOR");
    return 0;
}
EOF
    cat > src/main.cpp <<'EOF'
#include <bsdep_config.h>
#include <cstdio>
int script_version();
int main() { std::printf("%d %d %d %s [%s]\n", script_version(), LOUD, SEES_SECRET, BSDEP_OS, FLAVOR); }
EOF
    printf '/runs.log\n' >> .gitignore
    # Not a case inside $(...): macOS's bash 3.2 ends the substitution at a pattern's `)`.
    case "$(uname -s)" in
        Darwin) os=macos ;;
        MINGW* | MSYS* | CYGWIN*) os=windows ;;
        *) os=linux ;;
    esac
    # cx's own variables don't reach the script.
    out="$(BS_SECRET=1 "$CX" run 2>&1)" || fail "a package with build.cpp failed: $out"
    expect_contains "$out" "Running \`build.cpp\` of bsdep v0.1.0"
    expect_contains "$out" "Running \`build.cpp\` of bsapp v0.1.0"
    expect_contains "$out" "7 1 0 $os []"
    expect_eq "$(wc -l < runs.log | tr -d ' ')" "1"
    # Warm: neither compiled nor run again; an edit the script doesn't list doesn't rerun it.
    echo '// edited' >> src/main.cpp
    out="$("$CX" run 2>&1)"
    [[ "$out" != *"build.cpp"* ]] || fail "an unrelated edit reran a build script: $out"
    expect_eq "$(wc -l < runs.log | tr -d ' ')" "1"
    # A file it named, and a variable it named (cx passes that one through).
    echo 8 > version.txt
    out="$("$CX" run 2>&1)"
    [[ "$out" == *"8 1 0 $os []"* ]] ||
        fail "the changed version.txt didn't reach the program ($(cat target/debug/cx-build-scripts/bsapp/out/gen/version.cpp)): $out"
    expect_eq "$(wc -l < runs.log | tr -d ' ')" "2"
    expect_contains "$(BS_FLAVOR=spicy "$CX" run 2>&1)" "8 1 0 $os [spicy]"
    expect_eq "$(wc -l < runs.log | tr -d ' ')" "3"
    expect_contains "$("$CX" run --no-default-features 2>&1)" "8 0 0 $os []"
    # `cx why` names the script.
    expect_contains "$("$CX" why --define LOUD 2>&1)" "set by the build script \`build.cpp\` of \`bsapp\`"
    # The CMake backend builds the same result with the same flags.
    "$CX" -q build 2>/dev/null
    out="$(CX_BUILD_BACKEND=cmake "$CX" run 2>&1)" || fail "the CMake backend failed: $out"
    expect_contains "$out" "8 1 0 $os []"
    if [[ -f target/debug/cx-ninja/compile_commands.json && -f target/debug/build/compile_commands.json ]]; then
        same_flags target/debug/build target/debug/cx-ninja
    fi
    # The script is packaged; a dependency's script is pointed out like build.cmake.
    expect_contains "$("$CX" package --list 2>/dev/null)" "build.cpp"
    # A failing script stops the build (exit code 6) with its output; so does a result outside the package.
    printf '#include <cstdio>\nint main() { std::puts("no config found"); return 3; }\n' > build.cpp
    if out="$("$CX" build 2>&1)"; then fail "a failing build script was accepted"; fi
    expect_contains "$out" "failed (exit code 3)"
    expect_contains "$out" "no config found"
    set +e; "$CX" -q build >/dev/null 2>&1; code=$?; set -e
    expect_eq "$code" "6"
    printf '#include <cx/build.h>\nint main() { cx_add_source("/etc/hosts.c"); return 0; }\n' > build.cpp
    if out="$("$CX" build 2>&1)"; then fail "a source outside the package was accepted"; fi
    expect_contains "$out" "outside the package and \`CX_OUT_DIR\`"
)
cd "$WORK"

step "build backends: the Ninja backend with MSVC on Windows"
(
    cd "$WORK"
    if [[ -z "$WINDOWS" ]] || ! command -v ninja >/dev/null || ! command -v cl >/dev/null || [[ -z "${INCLUDE:-}" ]]; then
        echo "(skipped: needs Windows, Ninja and MSVC's developer environment)"
        exit 0
    fi
    rm -rf nb-msvc && cp -R "$EXAMPLES" nb-msvc && cd nb-msvc && rm -rf ./*/target ./*/cx.lock
    export CX_BUILD_BACKEND=ninja CC=cl CXX=cl
    # run_in DIR CMD...: CMD's output; its stderr only when it fails, since nobody can try it out on CI's machine.
    run_in() {
        local status=0
        (cd "$1" && shift && "$@" 2>"$WORK/run_in.err") || status=$?
        [[ "$status" == 0 ]] || { echo "exit status $status of $*:"; cat "$WORK/run_in.err"; } >&2
        return "$status"
    }
    expect_eq "$(run_in 01-hello "$CX" -q run -- Ada)" "Hello, Ada!"
    run_in 02-library "$CX" -q test >/dev/null || fail "02-library: cx test failed with MSVC and Ninja"
    expect_eq "$(run_in 09-shared-library "$CX" -q run)" "|(3, 4)| = 5"
    run_in 09-shared-library "$CX" -q test >/dev/null || fail "09-shared-library: cx test failed with MSVC"
    [[ -f 01-hello/target/debug/cx-ninja/build.ninja ]] || fail "01-hello didn't use the Ninja backend"
    # The static runtime through a toolchain file, as cx's own releases are built: cl gets its flags and
    # link.exe doesn't, and the program needs none of the Visual C++ redistributable's DLLs.
    echo 'set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING "" FORCE)' > static-runtime.cmake
    export CMAKE_TOOLCHAIN_FILE=../static-runtime.cmake
    expect_eq "$(run_in 01-hello "$CX" -q run --release -- Ada)" "Hello, Ada!"
    exe="$(find 01-hello/target/release -maxdepth 1 -name '*.exe')"
    [[ -n "$exe" ]] || fail "01-hello built no program in target/release"
    if grep -qaiE 'msvcp140|vcruntime140' "$exe"; then fail "$exe needs the Visual C++ runtime's DLLs"; fi
    out="$(cd 09-shared-library && "$CX" build --release 2>&1)" || fail "a DLL with a toolchain file failed: $out"
)
cd "$WORK"

step "Windows: MSVC is found without a Developer Prompt"
(
    if [[ -z "$WINDOWS" ]]; then
        echo "(skipped: needs Windows)"
        exit 0
    fi
    # The environment of a plain terminal: nothing vcvarsall.bat sets, and no cl.exe in PATH.
    while IFS='=' read -r name _; do
        case "$name" in
            INCLUDE | EXTERNAL_INCLUDE | LIB | LIBPATH | CC | CXX | VCINSTALLDIR | VSINSTALLDIR | VCTools* | VCIDE* | \
                VisualStudioVersion | VS[0-9]*COMNTOOLS | VSCMD_* | __VSCMD* | WindowsSd* | WindowsSDK* | WindowsLib* | \
                UCRTVersion | UniversalCRT* | DevEnvDir | ExtensionSdkDir)
                unset "$name"
                ;;
        esac
    done < <(env)
    plain_path=""
    while IFS= read -r -d: dir; do
        # Git Bash's own link.exe directory stays; everything with a cl.exe goes.
        [[ -n "$dir" && ! -e "$dir/cl.exe" ]] && plain_path="$plain_path${plain_path:+:}$dir"
    done <<< "$PATH:"
    export PATH="$plain_path"
    if command -v cl >/dev/null || [[ -n "${INCLUDE:-}" ]]; then fail "the Developer Prompt's environment is still set"; fi
    cd "$WORK"
    "$CX" -q new plain-prompt --vcs none
    cd plain-prompt
    expect_eq "$("$CX" -q run)" "Hello, world!"
    # MSVC built it, also where a MinGW g++ is in PATH.
    out="$("$CX" why --toolchain 2>&1)"
    expect_contains "$(tr '[:upper:]' '[:lower:]' <<< "$out")" "/cl.exe"
    printf '\n[toolchain]\ncompiler = "msvc"\n' >> cx.toml
    expect_eq "$("$CX" -q run)" "Hello, world!"
)

step "MinGW-w64: --target x86_64-w64-mingw32 uses the cross compiler in PATH"
(
    # CC and CXX win over --target's compilers, and CI sets them to the host's.
    unset CC CXX
    cd "$WORK"
    rm -rf mingw && mkdir -p mingw/include/mingw mingw/src && cd mingw
    printf '[package]\nname = "mingw"\nstandard = 20\n' > cx.toml
    printf '#pragma once\nint twice(int x);\n' > include/mingw/twice.hpp
    printf '#include <mingw/twice.hpp>\n#ifndef _WIN32\n#error not Windows\n#endif\nint twice(int x) { return 2 * x; }\n' \
        > src/twice.cpp
    printf '#include <mingw/twice.hpp>\n#include <iostream>\nint main() { std::cout << twice(21) << "\\n"; }\n' > src/main.cpp
    if ! command -v x86_64-w64-mingw32-g++ >/dev/null || ! command -v x86_64-w64-mingw32-gcc >/dev/null; then
        if out="$("$CX" build --target x86_64-w64-mingw32 2>&1)"; then fail "built for MinGW without a MinGW compiler"; fi
        expect_contains "$out" "needs MinGW-w64, but \`x86_64-w64-mingw32-g"
        echo "(skipped the build: x86_64-w64-mingw32-g++ is not installed)"
        exit 0
    fi
    for backend in ninja cmake; do
        if [[ "$backend" == ninja ]] && { [[ -n "$WINDOWS" ]] || ! command -v ninja >/dev/null; }; then continue; fi
        CX_BUILD_BACKEND="$backend" "$CX" -q build --target x86_64-w64-mingw32 >/dev/null 2>&1 ||
            fail "the MinGW build failed with the $backend backend"
        exe=target/x86_64-w64-mingw32/debug/mingw.exe
        expect_contains "$("$CX" why --toolchain --target x86_64-w64-mingw32)" "chosen by --target x86_64-w64-mingw32"
        [[ "$(head -c 2 "$exe")" == MZ ]] || fail "$exe is not a Windows program"
        # Linked statically: no compiler DLLs to copy next to it.
        if grep -qa 'libstdc++-6.dll' "$exe"; then fail "$exe needs libstdc++-6.dll"; fi
        if [[ -n "$WINDOWS" ]]; then expect_eq "$("./$exe")" "42"; fi
        "$CX" -q clean
    done
    # A DLL: the Ninja backend leaves it to CMake.
    printf '[lib]\nkind = "shared"\n' >> cx.toml
    printf '#pragma once\n#include <mingw/export.hpp>\nMINGW_EXPORT int twice(int x);\n' > include/mingw/twice.hpp
    "$CX" -q build --target x86_64-w64-mingw32 >/dev/null 2>&1 || fail "the MinGW build of a DLL failed"
    [[ -f target/x86_64-w64-mingw32/debug/libmingw.dll ]] || fail "the MinGW build made no DLL"
)
cd "$WORK"

step "lints: [lints] levels, --deny-warnings and CX_DENY_WARNINGS"
(
    cd "$WORK"
    rm -rf lints && "$CX" -q new lints --vcs none
    cd lints
    printf 'int main() {\n    int unused = 1;\n    return 0;\n}\n' > src/main.cpp
    out="$("$CX" build -v 2>&1)" || fail "a warning failed the build: $out"
    expect_contains "$out" "unused"
    if out="$("$CX" build --deny-warnings 2>&1)"; then fail "--deny-warnings built a package with a warning"; fi
    if out="$(CX_DENY_WARNINGS=1 "$CX" build 2>&1)"; then fail "CX_DENY_WARNINGS=1 built a package with a warning"; fi
    # Without the option it builds again: the setting is a cache variable, not a new tree.
    "$CX" -q build 2>/dev/null || fail "the build failed after --deny-warnings was dropped"
    printf '\n[lints]\nlevel = "strict"\nunused-variable = "allow"\nno-such-lint = "warn"\n' >> cx.toml
    out="$("$CX" build --deny-warnings 2>&1)" || fail "unused-variable = \"allow\" didn't silence it: $out"
    expect_contains "$out" "unknown lint \`no-such-lint\`"
    shadow=-Wshadow
    [[ -n "$WINDOWS" ]] && shadow=4456 # MSVC's number for it
    grep -q -- "$shadow" "$(build_tree target/debug)/compile_commands.json" || fail "level = \"strict\" didn't add $shadow"
    # deny-warnings in cx.toml, and build.warnings next to [lints].
    edit 's/^level = "strict"$/level = "strict"\ndeny-warnings = true/' cx.toml
    edit 's/^unused-variable = "allow"$/unused-variable = "warn"/' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "lints.deny-warnings built a package with a warning"; fi
    printf '\n[build]\nwarnings = false\n' >> cx.toml
    if out="$("$CX" build 2>&1)"; then fail "build.warnings and [lints] were both accepted"; fi
    expect_contains "$out" "sets both \`build.warnings\` and \`[lints]\`"
    if command -v ninja >/dev/null && [[ -z "$WINDOWS" ]]; then
        # The Ninja backend gets the same flags.
        edit 's/^warnings = false$//' cx.toml
        edit 's/^deny-warnings = true$//' cx.toml
        if out="$(CX_BUILD_BACKEND=ninja "$CX" build --deny-warnings 2>&1)"; then
            fail "the Ninja backend ignored --deny-warnings"
        fi
        CX_BUILD_BACKEND=ninja "$CX" -q build 2>/dev/null || fail "the Ninja backend failed on a warning"
        grep -q -- "-Wshadow" target/debug/cx-ninja/compile_commands.json || fail "the Ninja backend has no -Wshadow"
    fi
)
cd "$WORK"

# --- registry -----------------------------------------------------------------
# A local file:// index with real archives and checksums.

INDEX="$WORK/index"
mkdir -p "$INDEX/archives"
echo 'dl = "archives/{name}-{version}.tar.gz"' > "$INDEX/config.toml"
export CX_REGISTRY="${FILE_URL}$INDEX"

index_file() {
    local n="$1"
    case ${#n} in
        1) echo "1/$n" ;;
        2) echo "2/$n" ;;
        3) echo "3/${n:0:1}/$n" ;;
        *) echo "${n:0:2}/${n:2:2}/$n" ;;
    esac
}

# publish NAME VERSION BUILD SRC_DIR [DEP=REQ...]
publish() {
    local name="$1" version="$2" build="$3" src="$4"
    shift 4
    rm -rf "$WORK/stage" && mkdir -p "$WORK/stage"
    cp -r "$src" "$WORK/stage/$name-$version"
    tar -czf "$INDEX/archives/$name-$version.tar.gz" -C "$WORK/stage" "$name-$version"
    local sum file
    sum="$(sha256 "$INDEX/archives/$name-$version.tar.gz")"
    file="$INDEX/$(index_file "$name")"
    mkdir -p "$(dirname "$file")"
    {
        printf '[[version]]\nversion = "%s"\nbuild = "%s"\nchecksum = "sha256:%s"\n' "$version" "$build" "$sum"
        # PUBLISHED=<RFC 3339 time>: when the version was published (the index's `published`).
        if [[ -n "${PUBLISHED:-}" ]]; then printf 'published = "%s"\n' "$PUBLISHED"; fi
        if [[ $# -gt 0 ]]; then
            echo "[version.dependencies]"
            for dep in "$@"; do echo "${dep%%=*} = \"${dep#*=}\""; done
        fi
        echo
    } >> "$file"
}

# A header-only cx package whose header reports its own version.
make_mathx() {
    local dir="$WORK/src/mathx-$1"
    mkdir -p "$dir/include/mathx"
    printf '[package]\nname = "mathx"\nversion = "%s"\n' "$1" > "$dir/cx.toml"
    printf 'namespace mathx { inline const char* version() { return "%s"; } }\n' "$2" > "$dir/include/mathx/mathx.hpp"
    echo "$dir"
}
for v in 1.0.0 1.1.0 2.0.0; do publish mathx "$v" cx "$(make_mathx "$v" "$v")"; done

# A plain CMake project that links a cx package from the same registry.
mkdir -p "$WORK/src/greet/include"
cat > "$WORK/src/greet/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(greet LANGUAGES CXX)
add_library(greet INTERFACE)
target_include_directories(greet INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(greet INTERFACE mathx::mathx)
EOF
cat > "$WORK/src/greet/include/greet.hpp" <<'EOF'
#include <mathx/mathx.hpp>
#include <string>
inline std::string greet() { return std::string{"greet+"} + mathx::version(); }
EOF
publish greet 1.0.0 cmake "$WORK/src/greet" "mathx=^1.0.0"

step "registry: add pins the resolved version"
"$CX" -q new regapp --vcs none
cd regapp
no_tar "$CX" -q add mathx
expect_contains "$(cat cx.toml)" 'mathx = "^2.0.0"'
cat > src/main.cpp <<'EOF'
#include <mathx/mathx.hpp>
#include <print>
int main() { std::println("{}", mathx::version()); }
EOF
expect_eq "$(no_tar "$CX" -q run 2>/dev/null)" "2.0.0"
expect_contains "$(cat cx.lock)" "source = \"registry+${FILE_URL}$INDEX\""
expect_contains "$(cat cx.lock)" 'checksum = "sha256:'

step "registry: explicit requirement, and a CMake package depending on a cx package"
"$CX" -q add mathx@^1
expect_contains "$(cat cx.toml)" 'mathx = "^1"'
"$CX" -q add greet
cat > src/main.cpp <<'EOF'
#include <greet.hpp>
#include <print>
int main() { std::println("{}", greet()); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.1.0"
"$CX" -q build --locked >/dev/null 2>&1 || fail "--locked build failed with an up-to-date lockfile"

step "registry: locked versions stay until cx update"
publish mathx 1.2.0 cx "$(make_mathx 1.2.0 1.2.0)"
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.1.0"
"$CX" -q update mathx
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0"
expect_contains "$(cat cx.lock)" 'version = "1.2.0"'

step "registry: --resolution=lowest"
"$CX" -q update --resolution=lowest
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.0.0"
"$CX" -q update
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0"

step "registry: conflicts are explained and rolled back"
mkdir -p "$WORK/src/newapi"
echo 'cmake_minimum_required(VERSION 3.20)
project(newapi LANGUAGES CXX)
add_library(newapi INTERFACE)' > "$WORK/src/newapi/CMakeLists.txt"
publish newapi 1.0.0 cmake "$WORK/src/newapi" "mathx=^2.0.0"
before="$(cat cx.toml)"
if out="$("$CX" add newapi 2>&1)"; then fail "conflicting add succeeded"; fi
expect_contains "$out" "failed to resolve dependencies"
expect_contains "$out" "every version of newapi depends on mathx ^2.0.0"
expect_contains "$out" "version solving failed."
expect_eq "$(cat cx.toml)" "$before"

step "registry: unknown packages"
if out="$("$CX" add no-such-package 2>&1)"; then fail "adding a missing package succeeded"; fi
expect_contains "$out" "there are no versions of no-such-package"
expect_contains "$out" "is not in the registry"

step "upgrade: raising requirements in cx.toml, and restoring them when they don't resolve"
(
    # An index of its own, so later steps don't see these versions.
    cp -r "$INDEX" "$WORK/upindex"
    INDEX="$WORK/upindex"
    export CX_REGISTRY="${FILE_URL}$INDEX"
    make_uplib() {
        local dir="$WORK/src/uplib-$1"
        mkdir -p "$dir/include/uplib"
        printf '[package]\nname = "uplib"\nversion = "%s"\n' "$1" > "$dir/cx.toml"
        printf 'inline const char* uplib_version() { return "%s"; }\n' "$1" > "$dir/include/uplib/uplib.hpp"
        echo "$dir"
    }
    publish uplib 1.0.0 cx "$(make_uplib 1.0.0)"
    cd "$WORK"
    rm -rf upapp && "$CX" -q new upapp --vcs none
    cd upapp
    "$CX" -q add uplib@^1.0
    "$CX" -q add mathx@=1.0.0
    edit 's/^uplib = "\^1.0"$/uplib = "^1.0" # keep this comment/' cx.toml
    for v in 1.1.0 2.0.0; do publish uplib "$v" cx "$(make_uplib "$v")"; done
    before="$(cat cx.toml)"
    out="$("$CX" upgrade --dry-run 2>&1)" || fail "cx upgrade --dry-run failed: $out"
    expect_contains "$out" "Upgrading uplib ^1.0 -> ^1.1.0"
    expect_contains "$out" "1 incompatible upgrade not applied (uplib ^1.0 -> ^2.0.0); use --incompatible"
    expect_eq "$(cat cx.toml)" "$before"
    expect_eq "$("$CX" update --upgrade --dry-run 2>&1)" "$out"
    if out="$("$CX" update --dry-run 2>&1)"; then fail "--dry-run without --upgrade succeeded"; fi
    expect_contains "$out" "only applies with \`--upgrade\`"
    if out="$("$CX" upgrade --locked 2>&1)"; then fail "cx upgrade --locked succeeded"; fi
    expect_contains "$out" "can't run with \`--locked\`"
    if out="$("$CX" update --upgrade --precise 1.1.0 uplib 2>&1)"; then fail "--upgrade took --precise"; fi
    expect_contains "$out" "\`--upgrade\` can't be combined with \`--precise\`"
    # `cx update --upgrade` is `cx upgrade`.
    "$CX" -q update --upgrade 2>/dev/null || fail "cx update --upgrade failed"
    expect_contains "$(cat cx.toml)" 'uplib = "^1.1.0" # keep this comment'
    # The pinned requirement stays unless named.
    expect_contains "$(cat cx.toml)" 'mathx = "=1.0.0"'
    expect_contains "$(cat cx.lock)" $'name = "uplib"\nversion = "1.1.0"'
    # A dependent that needs ^1 makes --incompatible fail: cx.toml is put back byte for byte.
    mkdir -p "$WORK/src/upuser"
    printf 'cmake_minimum_required(VERSION 3.20)\nproject(upuser LANGUAGES CXX)\nadd_library(upuser INTERFACE)\n' \
        > "$WORK/src/upuser/CMakeLists.txt"
    publish upuser 1.0.0 cmake "$WORK/src/upuser" "uplib=^1.0.0"
    "$CX" -q add upuser
    before="$(cat cx.toml)"
    if out="$("$CX" upgrade --incompatible 2>&1)"; then fail "a conflicting upgrade succeeded"; fi
    expect_contains "$out" "version solving failed"
    expect_eq "$(cat cx.toml)" "$before"
    "$CX" -q remove upuser
    "$CX" -q update --upgrade --incompatible uplib 2>/dev/null || fail "cx update --upgrade --incompatible failed"
    expect_contains "$(cat cx.toml)" 'uplib = "^2.0.0" # keep this comment'
    expect_contains "$(cat cx.lock)" $'name = "uplib"\nversion = "2.0.0"'
    expect_contains "$(cat cx.toml)" 'mathx = "=1.0.0"'
    "$CX" -q upgrade mathx --incompatible 2>/dev/null || fail "upgrading a named pin failed"
    expect_contains "$(cat cx.toml)" 'mathx = "=2.0.0"'
    if out="$("$CX" upgrade no-such-dep 2>&1)"; then fail "upgrading an undeclared name succeeded"; fi
    expect_contains "$out" "is not a registry dependency"
)
cd "$WORK"

step "resolver: constraints, overrides and cx update --precise"
(
    cd "$WORK"
    rm -rf consapp && "$CX" -q new consapp --vcs none
    cd consapp
    # greet needs mathx ^1.0.0: the newest is 1.2.0.
    "$CX" -q add greet
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "1.2.0"'
    # --precise steps back one version, changing nothing else.
    "$CX" -q update mathx --precise 1.0.0 || fail "cx update --precise failed"
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "1.0.0"'
    if out="$("$CX" update mathx --precise 2.0.0 2>&1)"; then fail "--precise outside the requirements succeeded"; fi
    expect_contains "$out" "\`cx update mathx --precise 2.0.0\` allows only mathx 2.0.0"
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "1.0.0"'
    if out="$("$CX" update mathx newapi --precise 1.0.0 2>&1)"; then fail "--precise took two packages"; fi
    # A constraint raises the transitive dependency without making it the root's: --locked notices.
    printf '\n[resolver.constraints]\nmathx = ">=1.1.0"\nnewapi = "^1"\n' >> cx.toml
    if out="$("$CX" build --locked 2>&1)"; then fail "--locked accepted a lockfile the constraint rules out"; fi
    "$CX" -q lock || fail "cx lock failed with a constraint"
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "1.2.0"'
    [[ "$(cat cx.lock)" != *'name = "newapi"'* ]] || fail "a constraint pulled newapi in"
    [[ "$("$CX" tree --depth 1 2>/dev/null)" != *"mathx"* ]] || fail "mathx became a direct dependency"
    edit 's/^mathx = ">=1.1.0"$/mathx = ">=1.3.0"/' cx.toml
    if out="$("$CX" lock 2>&1)"; then fail "a constraint without versions resolved"; fi
    expect_contains "$out" "\`[resolver.constraints] mathx\` in cx.toml allows only mathx >=1.3.0"
    edit 's/^mathx = ">=1.3.0"$/mathx = ">=1.1.0"/' cx.toml
    # newapi needs mathx ^2.0.0, greet ^1.0.0: an override settles it for every dependent.
    if out="$("$CX" add newapi 2>&1)"; then fail "the conflicting add succeeded"; fi
    printf '\n[resolver.overrides]\nmathx = "^2"\n' >> cx.toml
    "$CX" -q add newapi 2>/dev/null || fail "the override didn't settle the conflict"
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "2.0.0"'
    expect_contains "$("$CX" tree 2>/dev/null)" "(overridden: ^2)"
    expect_contains "$("$CX" tree --invert mathx 2>/dev/null)" "(overridden: ^2)"
)
cd "$WORK"

step "resolver: exclude-newer and a cooldown"
(
    cd "$WORK"
    # datedlib 1.0.0 (January), 1.1.0 (June) and 1.2.0 (just now).
    for release in "1.0.0 2026-01-01T00:00:00Z" "1.1.0 2026-06-01T00:00:00Z" "1.2.0 $(date -u +%Y-%m-%dT%H:%M:%SZ)"; do
        set -- $release
        mkdir -p "$WORK/src/datedlib-$1/include/datedlib"
        printf '[package]\nname = "datedlib"\nversion = "%s"\n' "$1" > "$WORK/src/datedlib-$1/cx.toml"
        PUBLISHED="$2" publish datedlib "$1" cx "$WORK/src/datedlib-$1"
    done
    rm -rf datedapp && "$CX" -q new datedapp --vcs none
    cd datedapp
    printf 'datedlib = "^1"\nmathx = "^1"\n' >> cx.toml
    printf '\n[resolver]\nexclude-newer = "2026-03-01"\n' >> cx.toml
    out="$("$CX" lock 2>&1)" || fail "cx lock with exclude-newer failed: $out"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.0.0"'
    # mathx's index entries have no dates: they count as old enough, and cx says so.
    expect_contains "$out" "doesn't say when some versions of \`mathx\` were published"
    expect_contains "$(cat cx.lock)" $'name = "mathx"\nversion = "1.2.0"'
    "$CX" -q update --exclude-newer 2026-07-01T00:00:00Z || fail "cx update --exclude-newer failed"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.1.0"'
    if out="$("$CX" update --exclude-newer yesterday 2>&1)"; then fail "a bad --exclude-newer was accepted"; fi
    expect_contains "$out" "RFC 3339"
    # A week's cooldown keeps out the release from just now; cx outdated shows it held back.
    edit 's/^exclude-newer = .*$/cooldown = "7d"/' cx.toml
    "$CX" -q update || fail "cx update with a cooldown failed"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.1.0"'
    out="$("$CX" outdated 2>/dev/null)"
    expect_contains "$out" "Held back"
    expect_contains "$(printf '%s\n' "$out" | grep '^datedlib')" "1.2.0"
    # --cooldown 0 takes it now, and a later cx update with the cooldown never goes back.
    "$CX" -q update datedlib --cooldown 0 || fail "cx update --cooldown 0 failed"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.2.0"'
    "$CX" -q update || fail "cx update after --cooldown 0 failed"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.2.0"'
    # Nothing old enough: the report says which version was excluded and why.
    rm cx.lock
    edit 's/^datedlib = "\^1"$/datedlib = "^1.2"/' cx.toml
    if out="$("$CX" lock 2>&1)"; then fail "a requirement only a fresh release meets resolved under a cooldown"; fi
    expect_contains "$out" "\`datedlib\` 1.2.0 is excluded (published"
    expect_contains "$out" "cooldown 7d"
    # SOURCE_DATE_EPOCH pins "now": a week later, the release is old enough.
    SOURCE_DATE_EPOCH="$(( $(date +%s) + 8 * 86400 ))" "$CX" -q lock || fail "the cooldown ignored SOURCE_DATE_EPOCH"
    expect_contains "$(cat cx.lock)" $'name = "datedlib"\nversion = "1.2.0"'
)
cd "$WORK"

step "exit codes say what failed"
# The exit code of a command, without stopping the script.
code_of() { "$@" >/dev/null 2>&1 && echo 0 || echo $?; }
cd "$WORK"
"$CX" -q new codes --vcs none
cd codes
cp cx.toml cx.toml.good
expect_eq "$(code_of "$CX" build --no-such-flag)" 2
expect_eq "$(code_of "$CX" no-such-command)" 2
expect_eq "$(code_of "$CX" help --format yaml)" 2
echo 'broken = ' >> cx.toml
expect_eq "$(code_of "$CX" build)" 3
cp cx.toml.good cx.toml
echo 'mathx = "^99"' >> cx.toml
expect_eq "$(code_of "$CX" build)" 4
# A git dependency never fetched (an empty cache), with --offline. (The test registry is a local
# directory, which --offline may read.)
cp cx.toml.good cx.toml
echo "greeter = { git = \"${FILE_URL}$WORK/gitdep\", tag = \"v1\" }" >> cx.toml
expect_eq "$(CX_HOME="$WORK/cold-home" code_of "$CX" --offline build)" 5
rm -rf "$WORK/cold-home"
cp cx.toml.good cx.toml
echo 'mathx = "^1"' >> cx.toml
"$CX" -q build >/dev/null 2>&1 || fail "the build with mathx failed"
cp src/main.cpp main.cpp.good
echo 'int main() { return not_declared; }' > src/main.cpp
expect_eq "$(code_of "$CX" build)" 6
# The last JSON message says the same.
json_out="$("$CX" build --message-format json 2>/dev/null || true)"
expect_eq "$(printf '%s\n' "$json_out" | tail -n 1)" \
    '{"reason":"exit","format_version":1,"code":6,"kind":"build-failed"}'
cp main.cpp.good src/main.cpp
mkdir -p tests
echo 'int main() { return 1; }' > tests/fails.cpp
expect_eq "$(code_of "$CX" test)" 7
expect_contains "$("$CX" test 2>&1 || true)" "error: 1 test failed; run one again with \`cx test --exact fails\`"
rm tests/fails.cpp
edit 's/mathx = "\^1"/mathx = "=1.0.0"/' cx.toml
expect_eq "$(code_of "$CX" build --locked)" 8
expect_contains "$("$CX" build --message-format json 2>/dev/null | tail -n 1)" '"code":0,"kind":"success"'

step "cx help --format json|markdown, and cx skills"
"$CX" help --format json > help.json
"$PYTHON" -I - help.json <<'PY'
import json, sys
doc = json.load(open(sys.argv[1], encoding="utf-8"))
names = {c["name"] for c in doc["commands"]}
for name in ("build", "test", "add", "skills", "help"):
    assert name in names, name
assert any(c["code"] == 6 and c["kind"] == "build-failed" and c["meaning"] for c in doc["exit_codes"]), doc["exit_codes"]
why = next(c for c in doc["commands"] if c["name"] == "why")
assert "### Build settings" in why["description"], why["description"]
build = next(c for c in doc["commands"] if c["name"] == "build")
assert any(o["long"] == "--profile" and "Profiles" in o["details"] for o in build["options"]), build["options"]
PY
expect_contains "$("$CX" help build --format markdown)" '# cx build'
expect_contains "$("$CX" help cache gc --format markdown)" '| `--max-age <AGE>` |'
# The book's commands reference is this output (only the title differs), so it can't drift from the
# command table; the failure says how to regenerate it.
REFERENCE="$EXAMPLES/../docs/src/reference/commands.md"
if ! diff <(tail -n +2 "$REFERENCE" | tr -d '\r') <("$CX" help --format markdown | tail -n +2 | tr -d '\r') > reference.diff; then
    head -40 reference.diff >&2
    fail "docs/src/reference/commands.md is out of date; regenerate it with: { echo '# Commands {#reference-commands}'; cx help --format markdown | tail -n +2; } > docs/src/reference/commands.md"
fi
# `--help` has the long description and the options' details; `-h` only the summary lines.
expect_contains "$("$CX" why --help)" "Build settings"
expect_contains "$("$CX" help why)" "Build settings"
[[ "$("$CX" why -h)" != *"Build settings"* ]] || fail "cx why -h printed the long description"
expect_contains "$("$CX" skills list)" "cx-project"
"$CX" -q skills install
[[ -f .claude/skills/cx-project/SKILL.md ]] || fail "cx skills install wrote no cx-project skill"
"$CX" -q skills install --dir "$WORK/agent-skills" --skill cx-ci
[[ -f "$WORK/agent-skills/cx-ci/SKILL.md" && ! -e "$WORK/agent-skills/cx-project" ]] || fail "--skill installed the wrong skills"
cd "$WORK/regapp"

step "registry: cx info --usage reads the package's usage notes"
notes_dir="$WORK/src/notes-1.0.0"
mkdir -p "$notes_dir/include"
printf '[package]\nname = "notes"\nversion = "1.0.0"\n' > "$notes_dir/cx.toml"
echo 'inline int notes() { return 1; }' > "$notes_dir/include/notes.hpp"
printf '# notes\n\nNotes.\n\n## Usage\n\nCall `notes()`.\n\n## License\n\nMIT\n' > "$notes_dir/README.md"
publish notes 1.0.0 cx "$notes_dir"
expect_eq "$("$CX" info notes --usage 2>/dev/null)" $'## Usage\n\nCall `notes()`.'
cp -r "$notes_dir" "$WORK/src/notes-1.1.0" && notes_dir="$WORK/src/notes-1.1.0"
printf '[package]\nname = "notes"\nversion = "1.1.0"\nusage = "AGENTS.md"\n' > "$notes_dir/cx.toml"
echo "Prefer notes() over reading the header." > "$notes_dir/AGENTS.md"
publish notes 1.1.0 cx "$notes_dir"
expect_eq "$("$CX" info notes@1.1.0 --usage 2>/dev/null)" "Prefer notes() over reading the header."

step "registry: checksums are verified"
publish mathx 1.3.0 cx "$(make_mathx 1.3.0 1.3.0)"
echo "tampered" > "$INDEX/archives/mathx-1.3.0.tar.gz"
if out="$("$CX" update mathx 2>&1)"; then fail "tampered archive was accepted"; fi
expect_contains "$out" "checksum mismatch for \`mathx\` 1.3.0"
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0"

step "registry: a path dependency in the root overrides the registry"
local_mathx="$(make_mathx 1.5.0 local)"
"$CX" -q add mathx --path "$local_mathx"
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+local"
tree_out="$(slashes "$("$CX" tree)")"
expect_contains "$tree_out" "greet v1.0.0"
expect_contains "$tree_out" "mathx v1.5.0 ($local_mathx)"
cd "$WORK"

step "registry: cx tree --invert and cx why follow a three-level chain"
# chain_a -> chain_b -> chain_c, each a header-only cx package declaring the next.
make_chain() {
    local dir="$WORK/src/$1"
    mkdir -p "$dir/include/$1"
    printf '[package]\nname = "%s"\nversion = "1.0.0"\n' "$1" > "$dir/cx.toml"
    if [[ -n "$2" ]]; then printf '\n[dependencies]\n%s = "^1"\n' "$2" >> "$dir/cx.toml"; fi
    echo '#pragma once' > "$dir/include/$1/$1.hpp"
    echo "$dir"
}
publish chain_c 1.0.0 cx "$(make_chain chain_c "")"
publish chain_b 1.0.0 cx "$(make_chain chain_b chain_c)" "chain_c=^1"
publish chain_a 1.0.0 cx "$(make_chain chain_a chain_b)" "chain_b=^1"
"$CX" -q new whyapp --vcs none
cd whyapp
"$CX" -q add chain_a
expect_eq "$(slashes "$("$CX" why chain_c 2>/dev/null)")" "whyapp v0.1.0 ($WORK/whyapp)
└── chain_a v1.0.0 (chain_a = \"^1.0.0\", [dependencies] of whyapp)
    └── chain_b v1.0.0 (chain_b = \"^1\", [dependencies] of chain_a v1.0.0)
        └── chain_c v1.0.0 (chain_c = \"^1\", [dependencies] of chain_b v1.0.0)"
expect_eq "$("$CX" tree --invert chain_c 2>/dev/null)" "chain_c v1.0.0
└── chain_b v1.0.0
    └── chain_a v1.0.0
        └── whyapp v0.1.0"
expect_eq "$("$CX" tree -i chain_c --depth 1 2>/dev/null)" "chain_c v1.0.0
└── chain_b v1.0.0"
expect_eq "$(slashes "$("$CX" tree --depth 1 2>/dev/null)")" "whyapp v0.1.0 ($WORK/whyapp)
└── chain_a v1.0.0"
if out="$("$CX" why mathx 2>&1)"; then fail "cx why succeeded for a package that isn't a dependency"; fi
expect_contains "$out" "\`mathx\` is not a dependency of \`whyapp\`"
if out="$("$CX" why chain_c[nope] 2>&1)"; then fail "cx why succeeded for a feature that is off"; fi
expect_contains "$out" "its feature \`nope\` is not enabled"
cd "$WORK"

# --- HTTP registry --------------------------------------------------------------
# The same index, served by Python's http.server (which answers If-Modified-Since
# with 304). The tampered mathx 1.3.0 from above is yanked first.
edit 's/^(version = "1\.3\.0")$/$1\nyanked = true/' "$INDEX/$(index_file mathx)"

# The test server: Python's http.server, plus an optional bearer token
# (CX_TEST_TOKEN) that every request must carry. Authorization headers are logged.
# Each file in the served directory's stale-signatures/ is sent once in place of files.toml.sig,
# as if the index were being published between a client's two requests.
# The publish API is tested against cx-registry instead.
cat > "$WORK/server.py" <<'PY'
import http.server, os, sys

class Handler(http.server.SimpleHTTPRequestHandler):
    def authorized(self):
        got = self.headers.get("Authorization")
        if got:
            sys.stderr.write("AUTH %s %s\n" % (self.path, got))
        token = os.environ.get("CX_TEST_TOKEN")
        if token and got != "Bearer " + token:
            self.send_error(401)
            return False
        return True

    def do_GET(self):
        if not self.authorized():
            return
        stale = os.path.join(self.directory, "stale-signatures")
        if self.path.split("?")[0] == "/files.toml.sig" and os.path.isdir(stale) and os.listdir(stale):
            name = os.path.join(stale, sorted(os.listdir(stale))[0])
            with open(name, "rb") as f:
                body = f.read()
            os.remove(name)
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        super().do_GET()

    def do_HEAD(self):
        if self.authorized():
            super().do_HEAD()

directory = sys.argv[1]
handler = lambda *a, **k: Handler(*a, directory=directory, **k)
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
print("Serving HTTP on 127.0.0.1 port %d" % server.server_address[1], flush=True)
server.serve_forever()
PY

# start_server [DIR]: serves DIR (default: the test index) on a free port, in $PORT.
start_server() {
    # Emptied here, not only by the redirection below: that happens in the background, so the loop could
    # still read the last server's port.
    : > "$WORK/server.log"
    "$PYTHON" -u -I "$WORK/server.py" "${1:-$INDEX}" > "$WORK/server.log" 2>&1 &
    SERVER_PID=$!
    # Up to 30s: a busy CI machine (macOS especially) can take seconds to start Python.
    for _ in $(seq 300); do
        PORT="$(sed -n 's/.*port \([0-9]*\).*/\1/p' "$WORK/server.log" | head -1)"
        [[ -n "$PORT" ]] && return 0
        kill -0 "$SERVER_PID" 2>/dev/null || break
        sleep 0.1
    done
    fail "the HTTP server did not start: $(cat "$WORK/server.log")"
}
stop_server() {
    kill "$SERVER_PID"
    wait "$SERVER_PID" 2>/dev/null || true
    SERVER_PID=""
}

# start_registry ROOT [ARGS...]: runs `cx-registry serve` on a free port, in $REGISTRY_PORT.
start_registry() {
    local root="$1"
    shift
    : > "$WORK/registry.log" # as in start_server
    PATH="$WORK/no-tar:$PATH" "$CX_REGISTRY_BIN" serve "$root" --listen 127.0.0.1:0 "$@" > "$WORK/registry.log" 2>&1 &
    REGISTRY_PID=$!
    # Up to 30s, as in start_server.
    for _ in $(seq 300); do
        REGISTRY_PORT="$(sed -n 's/.*Listening on http:\/\/127.0.0.1:\([0-9]*\).*/\1/p' "$WORK/registry.log" | head -1)"
        [[ -n "$REGISTRY_PORT" ]] && return 0
        kill -0 "$REGISTRY_PID" 2>/dev/null || break
        sleep 0.1
    done
    fail "cx-registry did not start: $(cat "$WORK/registry.log")"
}
stop_registry() {
    kill "$REGISTRY_PID"
    wait "$REGISTRY_PID" 2>/dev/null || true
    REGISTRY_PID=""
}

start_server
export CX_REGISTRY="http://127.0.0.1:$PORT"

step "http registry: resolve, download and build; yanked versions are skipped"
"$CX" -q new httpapp --vcs none
cd httpapp
"$CX" -q add greet
"$CX" -q add mathx@^1
printf '#include <greet.hpp>\n#include <print>\nint main() { std::println("{}", greet()); }\n' > src/main.cpp
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0"
expect_contains "$(cat cx.lock)" "source = \"registry+http://127.0.0.1:$PORT\""
grep -q 'GET /gr/ee/greet' "$WORK/server.log" || fail "the index file was not fetched over HTTP"

step "seed index: upstream archives (zip, strip-prefix, options) and overlays"
# seedcm: a plain CMake project from its "upstream" zip, with a top directory of its own and
# an option the index sets. seedcx: an archive without cx.toml, made native by an overlay.
mkdir -p "$WORK/stage/seedcm-src-2.1/include" "$INDEX/upstream"
cat > "$WORK/stage/seedcm-src-2.1/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(seedcm LANGUAGES CXX)
if(NOT SEEDCM_GREETING)
    message(FATAL_ERROR "SEEDCM_GREETING is not set")
endif()
add_library(seedcm INTERFACE)
add_library(seedcm::seedcm ALIAS seedcm)
target_include_directories(seedcm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(seedcm INTERFACE "SEEDCM_GREETING=\"${SEEDCM_GREETING}\"")
EOF
echo 'inline const char* seedcm() { return SEEDCM_GREETING; }' > "$WORK/stage/seedcm-src-2.1/include/seedcm.hpp"
(cd "$WORK/stage" && "$PYTHON" -I -c '
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as z:
    for root, _, files in os.walk("seedcm-src-2.1"):
        for f in files:
            z.write(os.path.join(root, f))
' "$INDEX/upstream/seedcm-2.1.zip")
mkdir -p "$WORK/stage/seedcx-1.0.0/include/seedcx"
echo 'namespace seedcx { inline int answer() { return 42; } }' > "$WORK/stage/seedcx-1.0.0/include/seedcx/seedcx.hpp"
tar -czf "$INDEX/upstream/seedcx-1.0.0.tar.gz" -C "$WORK/stage" seedcx-1.0.0
mkdir -p "$INDEX/overlays/seedcx/1.0.0"
printf '[package]\nname = "seedcx"\nversion = "1.0.0"\n' > "$INDEX/overlays/seedcx/1.0.0/cx.toml"
mkdir -p "$INDEX/$(dirname "$(index_file seedcm)")" "$INDEX/$(dirname "$(index_file seedcx)")"
cat > "$INDEX/$(index_file seedcm)" <<EOF
[[version]]
version = "2.1.0"
upstream-version = "2.1"
build = "cmake"
checksum = "sha256:$(sha256 "$INDEX/upstream/seedcm-2.1.zip")"
url = "http://127.0.0.1:$PORT/upstream/seedcm-2.1.zip"
strip-prefix = "seedcm-src-2.1"
targets = ["seedcm::seedcm"]
options = { SEEDCM_GREETING = "from the index" }
EOF
cat > "$INDEX/$(index_file seedcx)" <<EOF
[[version]]
version = "1.0.0"
build = "cx"
checksum = "sha256:$(sha256 "$INDEX/upstream/seedcx-1.0.0.tar.gz")"
url = "upstream/seedcx-1.0.0.tar.gz"

[version.overlay]
"cx.toml" = "sha256:$(sha256 "$INDEX/overlays/seedcx/1.0.0/cx.toml")"
EOF
cd "$WORK"
"$CX" -q new seedapp --vcs none
cd seedapp
"$CX" -q add seedcm
"$CX" -q add seedcx
expect_contains "$(cat cx.toml)" 'seedcm = "^2.1.0"'
printf '#include <seedcm.hpp>\n#include <seedcx/seedcx.hpp>\n#include <print>\nint main() { std::println("{} {}", seedcm(), seedcx::answer()); }\n' > src/main.cpp
expect_eq "$("$CX" -q run 2>/dev/null)" "from the index 42"
grep -q 'GET /upstream/seedcm-2.1.zip' "$WORK/server.log" || fail "the archive's own url was not used"
grep -q 'GET /overlays/seedcx/1.0.0/cx.toml' "$WORK/server.log" || fail "the overlay was not downloaded"
# A dependent's own options win over the index's.
edit 's/^seedcm = .*/seedcm = { version = "^2.1.0", options = ["SEEDCM_GREETING=mine"] }/' cx.toml
expect_eq "$("$CX" -q run 2>/dev/null)" "mine 42"
# Locked and cached: offline makes no request.
requests="$(grep -c 'GET ' "$WORK/server.log")"
rm -rf target
expect_eq "$(CX_OFFLINE=1 "$CX" -q run 2>/dev/null)" "mine 42"
expect_eq "$(grep -c 'GET ' "$WORK/server.log")" "$requests"
# A changed upstream archive or overlay fails its checksum.
rm -rf "$CX_HOME"/registry/*/src/seed* "$CX_HOME"/registry/*/archives/seed*
(cd "$WORK/stage" && "$PYTHON" -I -c '
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "a") as z:
    z.writestr("seedcm-src-2.1/extra.txt", "retagged")
' "$INDEX/upstream/seedcm-2.1.zip")
out="$("$CX" build 2>&1)" && fail "a changed upstream archive was accepted"
expect_contains "$out" "checksum mismatch for \`seedcm\` 2.1.0"
edit 's/^seedcm = .*//' cx.toml
printf '#include <seedcx/seedcx.hpp>\nint main() { return seedcx::answer() == 42 ? 0 : 1; }\n' > src/main.cpp
printf '\n[dependencies]\n' >> "$INDEX/overlays/seedcx/1.0.0/cx.toml"
out="$("$CX" build 2>&1)" && fail "a changed overlay file was accepted"
expect_contains "$out" "checksum mismatch for the overlay file \`cx.toml\` of \`seedcx\` 1.0.0"
cd "$WORK"

step "cx index: import a vcpkg port and a Conan recipe, check, bump and the site"
(
# upstream VERSION [LINE]: "wave" as its project releases it, served by the test server.
upstream() {
    local dir="$WORK/stage/wave-$1"
    mkdir -p "$dir/include/wave" "$INDEX/upstream"
    printf '#pragma once\nint wave();\n%s\n' "${2:-}" > "$dir/include/wave/wave.h"
    printf '#include <wave/wave.h>\nint wave() { return 0; }\n' > "$dir/wave.cpp"
    cat > "$dir/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(wave LANGUAGES CXX)
if(NOT WAVE_READY)
    message(FATAL_ERROR "WAVE_READY is not set")
endif()
add_library(wave wave.cpp)
add_library(wave::wave ALIAS wave)
target_include_directories(wave PUBLIC include)
EOF
    echo "wave says <hello>" > "$dir/README.md"
    tar -czf "$INDEX/upstream/wave-$1.tar.gz" -C "$WORK/stage" "wave-$1"
}
upstream 1.0.0
index="$WORK/seed"
mkdir -p "$index" "$WORK/ports/wave" "$WORK/recipes/ripple/all"
echo 'dl = "archives/{name}-{version}.tar.gz"' > "$index/config.toml"
sha512="$("$PYTHON" -I -c 'import hashlib, sys; print(hashlib.sha512(open(sys.argv[1], "rb").read()).hexdigest())' "$INDEX/upstream/wave-1.0.0.tar.gz")"
sha256="$(sha256 "$INDEX/upstream/wave-1.0.0.tar.gz")"
cat > "$WORK/ports/wave/vcpkg.json" <<'EOF'
{"name": "wave", "version": "1.0.0", "description": "Waves", "license": "MIT",
 "dependencies": [{"name": "vcpkg-cmake", "host": true}]}
EOF
cat > "$WORK/ports/wave/portfile.cmake" <<EOF
vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:$PORT/upstream/wave-\${VERSION}.tar.gz"
    FILENAME wave.tar.gz
    SHA512 $sha512)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "\${ARCHIVE}" PATCHES answer.patch)
vcpkg_cmake_configure(SOURCE_PATH "\${SOURCE_PATH}" OPTIONS -DWAVE_READY=ON)
EOF
cat > "$WORK/ports/wave/answer.patch" <<'EOF'
--- a/wave.cpp
+++ b/wave.cpp
@@ -1,2 +1,2 @@
 #include <wave/wave.h>
-int wave() { return 0; }
+int wave() { return 42; }
EOF
cd "$index"
expect_contains "$("$CX" index import vcpkg "$WORK/ports" wave --dry-run 2>/dev/null)" 'options = { WAVE_READY = "ON" }'
[[ ! -e wa ]] || fail "--dry-run wrote an entry"
"$CX" -q index import vcpkg "$WORK/ports" wave
expect_contains "$(cat wa/ve/wave)" "published = "
expect_contains "$(cat wa/ve/wave)" "checksum = \"sha256:$sha256\""
expect_contains "$(cat wa/ve/wave)" '"wave.cpp" = "sha256:'
expect_contains "$(cat search.toml)" 'name = "wave"'
expect_contains "$("$CX" index import vcpkg "$WORK/ports" wave 2>&1)" "already in the index"
# An archive that isn't the one the port pins is refused.
mkdir "$WORK/seed2" && cp config.toml "$WORK/seed2/"
edit 's/SHA512 \w+/SHA512 0123/' "$WORK/ports/wave/portfile.cmake"
out="$("$CX" index import vcpkg "$WORK/ports" wave --index "$WORK/seed2" 2>&1)" && fail "an archive with another hash was imported"
expect_contains "$out" "doesn't match the recipe's SHA-512"
# Conan: the same project under another name.
printf 'versions:\n  "1.0.0":\n    folder: all\n' > "$WORK/recipes/ripple/config.yml"
cat > "$WORK/recipes/ripple/all/conandata.yml" <<EOF
sources:
  "1.0.0":
    url: "http://127.0.0.1:$PORT/upstream/wave-1.0.0.tar.gz"
    sha256: "$sha256"
EOF
cat > "$WORK/recipes/ripple/all/conanfile.py" <<'EOF'
class RippleConan(ConanFile):
    license = "MIT"

    def generate(self):
        tc = CMakeToolchain(self)
        tc.variables["WAVE_READY"] = True

    def package_info(self):
        self.cpp_info.set_property("cmake_target_name", "wave::wave")
EOF
"$CX" -q index import conan "$WORK/recipes" ripple
expect_contains "$(cat ri/pp/ripple)" 'targets = ["wave::wave"]'
# The check builds it as a user would, and cx add works from the index.
"$CX" -q index check wave@1.0.0 --record 2>"$WORK/check.log" || fail "the check failed: $(cat "$WORK/check.log")"
expect_contains "$(cat checks.toml)" "ok = true"
cd "$WORK"
"$CX" -q new waveapp --vcs none
cd waveapp
export CX_REGISTRY="${FILE_URL}$index"
"$CX" -q add wave
printf '#include <wave/wave.h>\n#include <print>\nint main() { std::println("{}", wave()); }\n' > src/main.cpp
expect_eq "$("$CX" -q run 2>/dev/null)" "42"
# bump: the newest release after this one, by trying the next versions; 1.2.0 doesn't build.
cd "$index"
expect_contains "$("$CX" index bump wave 2>&1)" "upstream's newest release"
upstream 1.0.1
upstream 1.1.0
"$CX" -q index bump wave 2>"$WORK/bump.log" || fail "the bump failed: $(cat "$WORK/bump.log")"
expect_contains "$(cat wa/ve/wave)" 'version = "1.1.0"'
[[ -f overlays/wave/1.1.0/wave.cpp ]] || fail "the overlay was not copied"
upstream 1.2.0 '#error broken'
cp wa/ve/wave "$WORK/wave.before"
out="$("$CX" index bump wave 2>&1)" && fail "a release that doesn't build was added"
expect_contains "$out" "\`wave\` 1.2.0 doesn't build"
cmp wa/ve/wave "$WORK/wave.before" || fail "a failed bump changed the index"
[[ ! -e overlays/wave/1.2.0 ]] || fail "a failed bump left its overlay"
"$CX" -q index bump wave --version 1.2.0 --no-check 2>/dev/null
code=0; "$CX" index check wave --record >/dev/null 2>&1 || code=$?
expect_eq "$code" 6
expect_contains "$(cat checks.toml)" "ok = false"
# The site.
"$CX" -q index site . "$WORK/site" --url https://packages.example --readme
expect_contains "$(cat "$WORK/site/packages/wave/index.html")" "cx add wave"
expect_contains "$(cat "$WORK/site/packages/wave/index.html")" "wave says &lt;hello&gt;"
expect_contains "$(cat "$WORK/site/index.html")" "packages/ripple/index.html"
expect_contains "$(cat "$WORK/site/feed.xml")" "https://packages.example/packages/wave/index.html"
"$PYTHON" -I -c 'import json, sys, xml.dom.minidom as x; json.load(open(sys.argv[1])); x.parse(sys.argv[2])' "$WORK/site/index.json" "$WORK/site/feed.xml"
[[ -s "$WORK/site/site.js" && ! -e "$WORK/site/outside.json" ]] || fail "cx index site wrote the wrong files"
# Other package managers' libraries: listed for the search, with a command that cx add accepts.
mkdir -p "$WORK/outside/xmake/packages/q/quill-x"
printf 'package("quill-x")\n    set_homepage("https://quill.example")\n    add_versions("v2.1", "00")\n' \
    > "$WORK/outside/xmake/packages/q/quill-x/xmake.lua"
"$CX" -q index site . "$WORK/site2" --outside "$WORK/outside" --intro --repository https://github.com/o/index/
expect_contains "$(cat "$WORK/site2/index.html")" "install.sh"
expect_contains "$(cat "$WORK/site2/packages/wave/index.html")" "https://github.com/o/index/blob/HEAD/"
add="$("$PYTHON" -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["packages"][0]["from"][0]["add"])' "$WORK/site2/outside.json")"
expect_eq "$add" 'cx add quill-x --xmake "quill-x v2.1"'
if out="$("$CX" index site . "$WORK/site3" --repository 'javascript:x' 2>&1)"; then fail "a repository that is no link was accepted"; fi
expect_contains "$out" "--repository"
# archives: what upstream still has, and the copies an index can name for the rest.
"$CX" -q index archives --out "$WORK/mirror" || fail "the archives aren't as the index says"
cmp "$INDEX/upstream/wave-1.0.0.tar.gz" "$WORK/mirror/archives/$sha256" || fail "the archive was not kept"
mv "$INDEX/upstream/wave-1.0.0.tar.gz" "$WORK/wave-1.0.0.gone"
out="$("$CX" index archives 2>&1)" && fail "a missing archive was not reported"
expect_contains "$out" "\`ripple\` 1.0.0: " # the same archive as wave's, so it is listed once
expect_contains "$out" "answered HTTP 404"
cp config.toml "$WORK/config.before"
rm -rf "$WORK/mirror-home"
cd "$WORK/waveapp"
sed 's/^wave = .*/wave = "=1.0.0"/' cx.toml > cx.toml.new && mv cx.toml.new cx.toml
out="$(CX_HOME="$WORK/mirror-home" "$CX" build 2>&1)" && fail "a build without its archive passed"
expect_contains "$out" "could not download \`wave\` 1.0.0"
printf 'archive-mirror = "%s"\n' "$FILE_URL$WORK/mirror" >> "$index/config.toml"
out="$(CX_HOME="$WORK/mirror-home" "$CX" build 2>&1)" || fail "the index's copy was not used: $out"
expect_contains "$out" "came from the index's mirror"
# A copy that was changed is as good as none.
echo changed >> "$WORK/mirror/archives/$sha256"
rm -rf "$WORK/mirror-home"
out="$(CX_HOME="$WORK/mirror-home" "$CX" build 2>&1)" && fail "a changed copy was accepted"
expect_contains "$out" "could not download \`wave\` 1.0.0"
mv "$WORK/wave-1.0.0.gone" "$INDEX/upstream/wave-1.0.0.tar.gz"
cp "$WORK/config.before" "$index/config.toml"
cd "$index"
# platforms: cx add warns when this machine isn't listed.
edit 's/^(build = .*)/$1\nplatforms = ["cfg(target_os = \\"none\\")"]/' ri/pp/ripple
cd "$WORK/waveapp"
expect_contains "$("$CX" add ripple 2>&1)" "is only known to build on"
)

step "cx index: drafts that are finished, overlays, objects that don't link, and checks that run at once and resume"
(
mkdir -p "$WORK/reef-index" "$INDEX/upstream"
cd "$WORK/reef-index"
echo 'dl = "archives/{name}-{version}.tar.gz"' > config.toml
MIT='Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.'
# pack NAME VERSION: upstream's archive of $WORK/stage/NAME-VERSION.
pack() { tar -czf "$INDEX/upstream/$1-$2.tar.gz" -C "$WORK/stage" "$1-$2"; }
# port NAME VERSION [DEPENDENCIES]: a vcpkg port of it, without a license, options or a usage file.
port() {
    mkdir -p "$WORK/reef-ports/$1"
    printf '{"name": "%s", "version": "%s", "description": "A test", "dependencies": [%s]}\n' "$1" "$2" "${3:-}" \
        > "$WORK/reef-ports/$1/vcpkg.json"
    printf 'vcpkg_download_distfile(ARCHIVE URLS "http://127.0.0.1:%s/upstream/%s-%s.tar.gz" FILENAME a.tar.gz SHA512 %s)\nvcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")\n' \
        "$PORT" "$1" "$2" "$("$PYTHON" -I -c 'import hashlib, sys; print(hashlib.sha512(open(sys.argv[1], "rb").read()).hexdigest())' "$INDEX/upstream/$1-$2.tar.gz")" \
        > "$WORK/reef-ports/$1/portfile.cmake"
}
# kelp: a CMake project with a library and a tool, which needs moss. Neither port says what they're called.
dir="$WORK/stage/moss-1.0.0"
mkdir -p "$dir/include/moss"
printf '#pragma once\ninline int moss() { return 3; }\n' > "$dir/include/moss/moss.h"
printf 'cmake_minimum_required(VERSION 2.8)\nproject(moss CXX)\nadd_library(moss_headers INTERFACE)\nadd_library(moss::headers ALIAS moss_headers)\ntarget_include_directories(moss_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)\n' > "$dir/CMakeLists.txt"
printf 'MIT License\n\nCopyright (c) 2020 Somebody\n\n%s\n' "$MIT" > "$dir/LICENSE"
pack moss 1.0.0
port moss 1.0.0
dir="$WORK/stage/kelp-2.0.0"
mkdir -p "$dir/include" "$dir/tests"
printf '#pragma once\nint kelp();\n' > "$dir/include/forest.h"
printf '#include <moss/moss.h>\n#include "forest.h"\nint kelp() { return moss(); }\n' > "$dir/kelp.cpp"
printf 'cmake_minimum_required(VERSION 3.16)\nproject(kelp CXX)\nadd_library(kelpcore kelp.cpp)\ntarget_include_directories(kelpcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)\ntarget_link_libraries(kelpcore PUBLIC moss::headers)\nadd_library(kelp::kelp ALIAS kelpcore)\n' > "$dir/CMakeLists.txt"
printf 'add_library(kelp_test_helper helper.cpp)\n' > "$dir/tests/CMakeLists.txt"
printf '%s\n\nIt may not be used at sea.\n' "$MIT" > "$dir/LICENSE" # not the MIT license any more
pack kelp 2.0.0
port kelp 2.0.0 '"moss"'
out="$("$CX" index import vcpkg "$WORK/reef-ports" kelp --with-dependencies 2>&1)" || fail "the import failed: $out"
expect_contains "$(cat ke/lp/kelp)" 'targets = ["kelp::kelp"]'
[[ "$(cat ke/lp/kelp)" != *'license = "MIT'* ]] || fail "a changed license was taken for the MIT license"
expect_contains "$(cat mo/ss/moss)" 'targets = ["moss::headers"]'
expect_contains "$(cat mo/ss/moss)" 'license = "MIT"'
expect_contains "$(cat mo/ss/moss)" 'CMAKE_POLICY_VERSION_MINIMUM = "3.5"'
# reef: no build system at all.
dir="$WORK/stage/reef-1.0.0"
mkdir -p "$dir/include" "$dir/src"
printf '#pragma once\nint reef(void);\n' > "$dir/include/reef.h"
printf 'int coral(void);\nint reef(void) { return coral(); }\n' > "$dir/src/reef.c"
printf 'int coral(void) { return 5; }\n' > "$dir/src/coral.c"
pack reef 1.0.0
mkdir -p re/ef
printf '[[version]]\nversion = "1.0.0"\ndescription = "A reef"\nlicense = "MIT"\nlanguage = "c"\nbuild = "cmake"\nurl = "http://127.0.0.1:%s/upstream/reef-1.0.0.tar.gz"\nstrip-prefix = "reef-1.0.0"\nchecksum = "sha256:%s"\n' \
    "$PORT" "$(sha256 "$INDEX/upstream/reef-1.0.0.tar.gz")" > re/ef/reef
git init -q -b main && git add config.toml && git commit -qm "Nothing is published" && git branch empty
expect_contains "$("$CX" index overlay reef --changed-since empty 2>&1)" "cx index overlay reef --sources 'src/*.c' --include include"
code=0; "$CX" index overlay reef --header-only --sources 'src/*.c' >/dev/null 2>&1 || code=$?
expect_eq "$code" 2
# The header compiles without coral.c, and so does a program that uses nothing. Linking every object finds it.
"$CX" -q index overlay reef --sources src/reef.c --changed-since empty
expect_contains "$(cat re/ef/reef)" 'targets = ["reef::reef"]'
if out="$("$CX" index check reef --profile debug 2>&1)"; then fail "a library without one of its sources passed: $out"; fi
if [[ -z "$WINDOWS" ]]; then expect_contains "$out" "coral (used in reef.c"; else expect_contains "$out" "coral"; fi
expect_contains "$out" "overlays/reef/1.0.0/CMakeLists.txt"
# An entry can say that its users define the rest. lint wants to know why.
cp re/ef/reef "$WORK/reef.entry"
edit 's/^(targets = .*)/$1\nlink-all = false/' re/ef/reef
"$CX" -q index check reef --profile debug || fail "link-all = false was ignored"
if out="$("$CX" index lint 2>&1)"; then fail "link-all = false passed without a reason"; fi
expect_contains "$out" "no-reason: \`reef\` sets \`link-all\`"
edit 's/^(link-all = .*)/$1 # the program grows its own coral/' re/ef/reef
[[ "$("$CX" index lint 2>&1)" != *"no-reason"* ]] || fail "the reason was not seen"
cp "$WORK/reef.entry" re/ef/reef
# After an edit, the same command brings the checksum up to date. cx never replaces the file itself.
if out="$("$CX" index overlay reef --sources 'src/*.c' --changed-since empty 2>&1)"; then fail "an overlay was replaced"; fi
expect_contains "$out" "cx doesn't replace it"
edit 's#src/reef.c#src/reef.c src/coral.c#' overlays/reef/1.0.0/CMakeLists.txt
if out="$("$CX" index check reef --profile debug 2>&1)"; then fail "an overlay with another checksum passed"; fi
"$CX" -q index overlay reef --changed-since empty
"$CX" -q index check reef --profile debug 2>"$WORK/reef.log" || fail "the finished overlay failed: $(cat "$WORK/reef.log")"
git add . && git commit -qm "Publish"
if out="$("$CX" index overlay reef --changed-since main 2>&1)"; then fail "a published entry was changed"; fi
expect_contains "$out" "cx index revise reef@1.0.0"
# Several at once: each has a log, one failure doesn't stop the others, and --resume checks only what is left.
cp overlays/reef/1.0.0/CMakeLists.txt "$WORK/reef.cmake"
edit 's# src/coral.c##' overlays/reef/1.0.0/CMakeLists.txt
"$CX" -q index overlay reef --changed-since empty
code=0; out="$("$CX" index check --all --jobs 2 --profile debug --record 2>&1)" || code=$?
expect_eq "$code" 6
expect_contains "$out" "Passed kelp v2.0.0"
expect_contains "$out" "Failed reef v1.0.0"
expect_contains "$out" "2 passed, 1 failed"
expect_contains "$(cat target/index-check/reef-1.0.0.log)" "coral"
expect_contains "$(cat checks.toml)" "ok = false"
cp "$WORK/reef.cmake" overlays/reef/1.0.0/CMakeLists.txt
"$CX" -q index overlay reef --changed-since empty
expect_contains "$("$CX" index check reef --resume --profile debug 2>&1)" "0 passed, 0 failed, 1 skipped" # as it was
echo "# repaired" >> overlays/reef/1.0.0/CMakeLists.txt
"$CX" -q index overlay reef --changed-since empty
out="$("$CX" index check --all --resume --profile debug 2>&1)" || fail "the resumed check failed: $out"
expect_contains "$out" "1 passed, 0 failed, 2 skipped"
# A change of a dependency counts as one of its dependents'.
edit 's/^description = .*/description = "Another test"/' mo/ss/moss
out="$("$CX" index check --all --resume --jobs 3 --profile debug 2>&1)" || fail "the resumed check failed: $out"
expect_contains "$out" "2 passed, 0 failed, 1 skipped"
expect_contains "$("$CX" cache info 2>&1)" "index-checks"
# --isolated, with a Podman that runs cx here: what matters is what it is asked. The real one is only used in CI.
if [[ "$(uname -s)" == Linux ]]; then
    mkdir -p "$WORK/podman-bin"
    cat > "$WORK/podman-bin/podman" <<'SH'
#!/usr/bin/env bash
echo "$*" >> "$PODMAN_LOG"
case "$1" in
info) exit 0 ;;
image) echo sha256:0123 ;;
run)
    shift
    while [[ "$1" == --* ]]; do
        case "$1" in
        --env=*) export "${1#--env=}" ;;
        --workdir=*) cd "${1#--workdir=}" ;;
        --mount=*target=/usr/local/bin/cx,readonly) cx="${1#*source=}"; cx="${cx%%,*}" ;;
        esac
        shift
    done
    shift
    exec "$cx" "$@"
    ;;
*) exit 1 ;;
esac
SH
    chmod +x "$WORK/podman-bin/podman"
    export PODMAN_LOG="$WORK/podman.log"
    out="$(PATH="$WORK/podman-bin:$PATH" "$CX" index check kelp --isolated --profile debug 2>&1)" || fail "the isolated check failed: $out"
    expect_contains "$out" "Passed kelp v2.0.0"
    expect_contains "$(cat "$PODMAN_LOG")" "--network=none"
    expect_contains "$(cat "$PODMAN_LOG")" "--env=CX_OFFLINE=1"
    # A build that downloads something itself: the message says which line of the package does.
    dir="$WORK/stage/drift-1.0.0"
    mkdir -p "$dir"
    printf 'int drift();\n' > "$dir/drift.h"
    printf 'cmake_minimum_required(VERSION 3.16)\nproject(drift CXX)\nexecute_process(COMMAND ${CMAKE_COMMAND} -E echo "Could not resolve host: example.invalid")\nmessage(FATAL_ERROR "no sources")\n' > "$dir/CMakeLists.txt"
    pack drift 1.0.0
    mkdir -p dr/if
    printf '[[version]]\nversion = "1.0.0"\nbuild = "cmake"\nurl = "http://127.0.0.1:%s/upstream/drift-1.0.0.tar.gz"\nstrip-prefix = "drift-1.0.0"\nchecksum = "sha256:%s"\n' \
        "$PORT" "$(sha256 "$INDEX/upstream/drift-1.0.0.tar.gz")" > dr/if/drift
    if out="$(PATH="$WORK/podman-bin:$PATH" "$CX" index check drift --isolated --profile debug 2>&1)"; then fail "a build without its download passed"; fi
    expect_contains "$out" "CMakeLists.txt:4"
fi
)

step "cx index init: a repository whose workflows check what changed and propose upstream's releases"
(
cd "$WORK"
"$CX" -q index init idx
if out="$("$CX" index init idx 2>&1)"; then fail "an index was overwritten"; fi
expect_contains "$out" "never overwrites"
grep -qxF -- '* -text' idx/.gitattributes || fail "git may change the line endings of an index's overlays"
git init -q --bare idx-origin.git
cd idx
git init -q -b main && git add . && git commit -qm "Start the index" && git push -q ../idx-origin.git main
git remote add origin ../idx-origin.git && git fetch -q origin
upstream() { # VERSION [LINE]
    local dir="$WORK/stage/tide-$1"
    mkdir -p "$dir/include/tide" "$INDEX/upstream"
    printf '#pragma once\ninline int tide() { return 1; }\n%s\n' "${2:-}" > "$dir/include/tide/tide.h"
    printf '[package]\nname = "tide"\nversion = "%s"\n' "$1" > "$dir/cx.toml"
    tar -czf "$INDEX/upstream/tide-$1.tar.gz" -C "$WORK/stage" "tide-$1"
}
upstream 1.0.0
mkdir -p ti/de
printf '[[version]]\nversion = "1.0.0"\nurl = "http://127.0.0.1:%s/upstream/tide-1.0.0.tar.gz"\nstrip-prefix = "tide-1.0.0"\nchecksum = "sha256:%s"\n' \
    "$PORT" "$(sha256 "$INDEX/upstream/tide-1.0.0.tar.gz")" > ti/de/tide
# Only what differs from the branch is built.
out="$("$CX" index check --changed-since origin/main 2>&1)" || fail "checking the changed version failed: $out"
expect_contains "$out" "Passed tide v1.0.0"
git add ti && git commit -qm "tide 1.0.0" && git push -q origin main && git fetch -q origin
expect_contains "$("$CX" index check --changed-since origin/main 2>&1)" "no version to check has changed"
if out="$("$CX" index check --changed-since nowhere 2>&1)"; then fail "an unknown branch was accepted"; fi
expect_contains "$out" "git doesn't know \`nowhere\`"
# lint: a published version can be yanked, but not changed or removed.
if out="$("$CX" index lint 2>&1)"; then fail "an entry without a license passed"; fi
expect_contains "$out" "no-license: \`tide\` 1.0.0"
"$CX" -q index lint --changed-since origin/main || fail "an unchanged index has problems"
cp ti/de/tide "$WORK/tide.before"
echo 'yanked = true' >> ti/de/tide
"$CX" -q index lint --changed-since origin/main || fail "a version can't be yanked"
sed 's/^strip-prefix = .*/strip-prefix = "other"/' "$WORK/tide.before" > ti/de/tide
if out="$("$CX" index lint --changed-since origin/main 2>&1)"; then fail "a published version was changed"; fi
expect_contains "$out" "changed-version: \`tide\` 1.0.0"
rm ti/de/tide
if out="$("$CX" index lint --changed-since origin/main 2>&1)"; then fail "a published version was removed"; fi
expect_contains "$out" "removed-version: \`tide\` 1.0.0"
cp "$WORK/tide.before" ti/de/tide
# --dependents, --all, --shard, the entry's header and feature sets.
mkdir -p "$WORK/stage/surf-1.0.0/include/deep" su/rf
printf '#pragma once\n#include <tide/tide.h>\n#ifdef CX_FEATURE_SURF_BIG\ninline int big() { return 2; }\n#endif\n' > "$WORK/stage/surf-1.0.0/include/deep/water.h"
printf '[package]\nname = "surf"\nversion = "1.0.0"\n[features]\nbig = []\n[dependencies]\ntide = { version = "^1", public = true }\n' > "$WORK/stage/surf-1.0.0/cx.toml"
tar -czf "$INDEX/upstream/surf-1.0.0.tar.gz" -C "$WORK/stage" surf-1.0.0
printf '[[version]]\nversion = "1.0.0"\nurl = "http://127.0.0.1:%s/upstream/surf-1.0.0.tar.gz"\nheader = "deep/water.h"\nchecksum = "sha256:%s"\n[version.dependencies]\ntide = { version = "^1", public = true }\n[version.features]\nbig = []\n' \
    "$PORT" "$(sha256 "$INDEX/upstream/surf-1.0.0.tar.gz")" > su/rf/surf
out="$("$CX" index check --all --shard 1/2 --profile debug --feature-sets 2>&1)" || fail "checking a shard failed: $out"
expect_contains "$out" "Checking surf v1.0.0 with all features"
expect_contains "$out" "Passed surf v1.0.0"
[[ "$out" != *"Passed tide"* ]] || fail "a shard built the other one's package"
expect_contains "$("$CX" index check --all --shard 3/3 2>&1)" "shard 3/3 has no version to check"
code=0; "$CX" index check --all --shard 3/2 >/dev/null 2>&1 || code=$?
expect_eq "$code" 2
sed 's/^strip-prefix = .*/platforms = []\n&/; s/^checksum/description = "Tides"\n&/' "$WORK/tide.before" > ti/de/tide
out="$("$CX" index check --changed-since origin/main --dependents --profile debug 2>&1)" || fail "checking the dependents failed: $out"
expect_contains "$out" "nothing depends on what has changed"
git add su && git commit -qm surf && git push -q origin main && git fetch -q origin
out="$("$CX" index check --changed-since origin/main --dependents --profile debug 2>&1)" || fail "checking the dependents failed: $out"
expect_contains "$out" "Passed surf v1.0.0"
cp "$WORK/tide.before" ti/de/tide
# bump.yml's script, with a \`gh\` that only writes down what it was asked.
upstream 1.0.1 '#error broken'
"$CX" -q index bump --all --no-check
if [[ -z "$WINDOWS" ]]; then
    mkdir -p "$WORK/gh-bin"
    printf '#!/bin/sh\necho "$@" >> "%s/gh.log"\n' "$WORK" > "$WORK/gh-bin/gh" && chmod +x "$WORK/gh-bin/gh"
    "$PYTHON" -I -c 'import sys, textwrap
print(textwrap.dedent(open(".github/workflows/bump.yml").read().split("run: |\n")[-1]))' > "$WORK/bump.sh"
    PATH="$WORK/gh-bin:$PATH" MAIN=origin/main bash -e "$WORK/bump.sh" >/dev/null 2>&1 || fail "bump.yml's script failed"
    expect_contains "$(cat "$WORK/gh.log")" "pr create --head bump/tide --title tide 1.0.1"
    expect_contains "$(cat "$WORK/gh.log")" "workflow run check.yml --ref bump/tide"
    git fetch -q origin
    git checkout -q -f -B review origin/bump/tide
    expect_eq "$(git diff --name-only origin/main)" "ti/de/tide"
    if out="$("$CX" index check --changed-since origin/main 2>&1)"; then fail "a broken release passed the check"; fi
    expect_contains "$out" "the check failed for \`tide\` 1.0.1"
    # The next night finds the same release, and leaves the pull request alone.
    rm "$WORK/gh.log"
    git checkout -q -f -B main origin/main
    "$CX" -q index bump --all --no-check
    edit 's/^published = .*/published = "2001-01-01T00:00:00Z"/' ti/de/tide
    grep -q '^published = "2001' ti/de/tide || fail "the new entry doesn't say when it was published"
    PATH="$WORK/gh-bin:$PATH" MAIN=origin/main bash -e "$WORK/bump.sh" >/dev/null 2>&1
    [[ ! -e "$WORK/gh.log" ]] || fail "the same update was proposed again: $(cat "$WORK/gh.log")"
fi
)

step "vendor: builds need neither the registry, git, nor the cache"
cd "$WORK"
"$CX" -q new vendapp --vcs none
cd vendapp
"$CX" -q add greet
"$CX" -q add greeter --git "${FILE_URL}$WORK/gitdep" --tag v1
cat > src/main.cpp <<'EOF'
#include <greet.hpp>
#include <greeter.hpp>
#include <print>
int main() { std::println("{} {}", greet(), greeting()); }
EOF
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0 v1"
out="$("$CX" -q vendor)"
expect_contains "$out" "[source]"
expect_contains "$out" 'vendor = "vendor"'
[[ -f vendor/greet-1.0.0/.cx-checksum.toml && -f vendor/mathx-1.2.0/include/mathx/mathx.hpp ]] ||
    fail "the registry packages were not vendored"
ls vendor | grep -q '^greeter-' || fail "the git dependency was not vendored"
mkdir -p .cx
printf '[source]\nvendor = "vendor"\n' > .cx/config.toml
cp cx.lock "$WORK/vendapp-lock"
(
    export CX_HOME="$WORK/empty-cx-home" CX_REGISTRY="http://127.0.0.1:9"
    mv "$WORK/gitdep" "$WORK/gitdep-away"
    "$CX" -q clean
    out="$("$CX" -q run 2>&1)"
    mv "$WORK/gitdep-away" "$WORK/gitdep"
    expect_contains "$out" "greet+1.2.0 v1"
    [[ ! -e "$WORK/empty-cx-home/registry" && ! -e "$WORK/empty-cx-home/git" ]] || fail "a vendored build used the cache"
    cmp -s cx.lock "$WORK/vendapp-lock" || fail "building from vendored sources changed cx.lock"
    # Edits to vendored sources are detected.
    echo '// patched' >> vendor/mathx-1.2.0/include/mathx/mathx.hpp
    if out="$("$CX" build 2>&1)"; then fail "a modified vendored file was accepted"; fi
    expect_contains "$(slashes "$out")" "vendor/mathx-1.2.0/include/mathx/mathx.hpp"
    expect_contains "$out" "was modified"
)
cd "$WORK/httpapp"

step "http registry: a locked build needs no network"
stop_server
"$CX" -q clean
expect_eq "$("$CX" -q run 2>/dev/null)" "greet+1.2.0"
"$CX" -q build --locked >/dev/null 2>&1 || fail "locked build without the server failed"

step "http registry: --offline uses caches and explains what is missing"
expect_eq "$("$CX" -q --offline run 2>/dev/null)" "greet+1.2.0"
if out="$("$CX" --offline add newapi 2>&1)"; then fail "offline add of an uncached package succeeded"; fi
expect_contains "$out" "offline"
# Without the server, update falls back to the cached index and says so.
out="$("$CX" update 2>&1)" || fail "update with an unreachable server failed: $out"
expect_contains "$out" "using the cached copy"
cd "$WORK"

step "cx fetch: downloads everything, so a build needs neither the registry nor git"
for v in fetchlib fetchwin; do
    mkdir -p "$WORK/src/$v/include/$v"
    printf '[package]\nname = "%s"\nversion = "1.0.0"\n' "$v" > "$WORK/src/$v/cx.toml"
    printf '#pragma once\ninline int %s() { return 41; }\n' "$v" > "$WORK/src/$v/include/$v/$v.hpp"
    publish "$v" 1.0.0 cx "$WORK/src/$v"
done
rm -rf fetchgit && "$CX" -q new --lib fetchgit --vcs none
rm -rf fetchgit/src fetchgit/tests
printf '#pragma once\ninline int fetchgit() { return 1; }\n' > fetchgit/include/fetchgit/fetchgit.hpp
(cd fetchgit && git init -q -b main . && git add . && git commit -qm init)
locked_registry="$CX_REGISTRY"
start_server
export CX_REGISTRY="http://127.0.0.1:$PORT"
mkdir -p fetchapp/patches && cd fetchapp
cat > cx.toml <<EOF2
[package]
name = "fetchapp"

[dependencies]
fetchlib = "^1.0"
fetchgit = { git = "$FILE_URL$WORK/fetchgit", branch = "main" }

[target.'cfg(target_os = "haiku")'.dependencies]
fetchwin = "^1.0"

[patch.fetchlib]
files = ["patches/one.patch"]
EOF2
printf -- '--- a/include/fetchlib/fetchlib.hpp\n+++ b/include/fetchlib/fetchlib.hpp\n@@ -1,2 +1,2 @@\n #pragma once\n-inline int fetchlib() { return 41; }\n+inline int fetchlib() { return 1; }\n' \
    > patches/one.patch
# --locked needs a cx.lock; without it, fetch writes one. There are no sources yet, as in a container build.
# (A cache of its own: --locked compares cx.lock only after downloading what it resolved.)
if out="$(CX_HOME="$WORK/fetch-home" "$CX" fetch --locked 2>&1)"; then fail "cx fetch --locked wrote a cx.lock"; fi
[[ ! -e cx.lock ]] || fail "cx fetch --locked left a cx.lock"
out="$("$CX" fetch --target x86_64-unknown-linux-gnu 2>&1)" || fail "cx fetch --target failed: $out"
expect_contains "$out" "Fetched 2 packages for \`x86_64-unknown-linux-gnu\`"
expect_contains "$(cat cx.lock)" 'name = "fetchwin"'
if grep -rqs 'int fetchwin()' "$CX_HOME/registry"; then fail "cx fetch --target fetched another platform's package"; fi
out="$("$CX" fetch --locked --tools 2>&1)" || fail "cx fetch failed: $out"
expect_contains "$out" "Fetched 3 packages for every platform"
grep -rqs 'int fetchwin()' "$CX_HOME/registry" || fail "cx fetch left out another platform's package"
[[ ! -e target ]] || fail "cx fetch wrote into target/"
stop_server
mv "$WORK/fetchgit" "$WORK/fetchgit-gone"
mkdir src
printf '#include <fetchgit/fetchgit.hpp>\n#include <fetchlib/fetchlib.hpp>\nint main() { return fetchlib() + fetchgit() - 2; }\n' \
    > src/main.cpp
"$CX" -q build --offline --locked >/dev/null 2>&1 || fail "an offline build after cx fetch failed"
"$CX" -q run --offline 2>/dev/null || fail "the fetched patch wasn't applied"
export CX_REGISTRY="$locked_registry"
cd "$WORK"

# --- examples/ -------------------------------------------------------------------

step "examples: every project in examples/ builds and does what its cx.toml says"
(
    cp -R "$EXAMPLES" "$WORK/examples"
    cd "$WORK/examples"
    rm -rf ./*/target ./*/build ./*/cx.lock # left by somebody who built them in place
    # run_in DIR CMD...: CMD's output; its stderr only when it fails.
    run_in() {
        local status=0
        (cd "$1" && shift && "$@" 2>"$WORK/run_in.err") || status=$?
        [[ "$status" == 0 ]] || cat "$WORK/run_in.err" >&2
        return "$status"
    }
    # Keeping going, one example's failure doesn't hide the others'.
    EXAMPLES_FAILED=""
    if [[ -n "$KEEP_GOING" ]]; then
        fail() {
            printf 'FAIL: %s\n' "$*" >&2
            [[ "$BASH_SUBSHELL" == 1 ]] || exit 1
            EXAMPLES_FAILED=1
        }
    fi
    expect_eq "$(run_in 01-hello "$CX" -q run -- Ada)" "Hello, Ada!"
    run_in 02-library "$CX" -q test >/dev/null || fail "02-library: cx test failed"
    expect_eq "$(printf 'one two\nthree\n' | run_in 02-library "$CX" -q run --example wc)" "2 3 14"
    expect_contains "$(run_in 02-library "$CX" -q bench)" "count:"
    expect_eq "$(run_in 03-c-project "$CX" -q run -- 3 4 + 2 '*')" "14"
    run_in 03-c-project "$CX" -q test >/dev/null || fail "03-c-project: cx test failed"
    expect_eq "$(run_in 04-workspace "$CX" -q run -p shapes -- 3 4)" "area 12, perimeter 14"
    run_in 04-workspace "$CX" -q test >/dev/null || fail "04-workspace: cx test failed"
    expect_eq "$(run_in 05-features "$CX" -q run)" "Hello, world!"
    expect_eq "$(run_in 05-features "$CX" -q run --no-default-features)" "Hello, world"
    expect_eq "$(run_in 05-features "$CX" -q run --features shout)" "HELLO, WORLD!"
    expect_eq "$(run_in 06-cmake-interop "$CX" -q run)" "hello from greet, on 4 threads"
    expect_eq "$(run_in 06-cmake-interop "$CX" -q run --features loud)" "HELLO FROM GREET, on 4 threads"
    expect_contains "$(run_in 07-codegen "$CX" -q run)" "generated header"
    expect_eq "$(run_in 08-profiles "$CX" -q run)" "profiles: assertions on"
    expect_eq "$(run_in 08-profiles "$CX" -q run --release)" "profiles: assertions off"
    expect_eq "$(run_in 08-profiles "$CX" -q run --profile fast)" "profiles: assertions off, fast path"
    expect_eq "$(run_in 08-profiles "$CX" -q run --profile ci)" "profiles: assertions off"
    # The ci profile is a unity build: CMake's unity sources, or the Ninja backend's (the same files).
    unity=CMakeFiles/cx_profiles.dir/Unity/unity_0_cxx.cxx
    [[ -f 08-profiles/target/ci/build/$unity || -f 08-profiles/target/ci/cx-ninja/$unity ]] ||
        fail "08-profiles: no unity build"
    # MSVC has no UBSan, and some compilers lack the runtimes (CI's clang-20 has no ASan), as in
    # the profiles step above.
    if [[ -n "$WINDOWS" ]]; then
        :
    elif echo 'int main() { return 0; }' |
        "${CXX:-c++}" -fsanitize=address,undefined -x c++ - -o "$WORK/asan-ubsan-probe" 2>/dev/null; then
        expect_eq "$(run_in 08-profiles "$CX" -q run --profile asan)" "profiles: assertions on"
    else
        echo "(skipped 08-profiles --profile asan: the compiler has no ASan/UBSan runtime)"
    fi
    expect_eq "$(run_in 09-shared-library "$CX" -q run)" "|(3, 4)| = 5"
    run_in 09-shared-library "$CX" -q test >/dev/null || fail "09-shared-library: cx test failed"
    expect_contains "$(run_in 10-platform-deps "$CX" -q run)" "Running on "
    expect_contains "$(run_in 10-platform-deps "$CX" tree --target x86_64-pc-windows-msvc)" "windows_info"
    # Modules need Ninja and a compiler CMake can scan (not AppleClang, Clang with clang-scan-deps);
    # without them the error says so, as in the modules step above.
    if out="$(cd 11-modules && "$CX" -q run 2>&1)"; then
        expect_contains "$out" "area 42, perimeter 26"
        run_in 11-modules "$CX" -q check >/dev/null || fail "11-modules: cx check failed"
    else
        case "$out" in
            *"C++20 modules, which need the Ninja generator"*) ;;
            *"Clang builds with \`clang-scan-deps\`, but there is none"*) ;;
            *"C++20 modules, which CMake can't build with"*) ;;
            *) fail "11-modules failed without saying why: $out" ;;
        esac
    fi
    # 12 (git), 13 (vcpkg) and 15 (git, vcpkg) download their dependencies, so they aren't run here.
    if command -v autoreconf >/dev/null && command -v automake >/dev/null && command -v make >/dev/null; then
        expect_eq "$(run_in 14-configure-dependencies "$CX" -q run -- the)" '"the" occurs 4 times'
        expect_contains "$(run_in 14-configure-dependencies "$CX" tree)" "wordcount v0.0.0"
        [[ ! -e 14-configure-dependencies/third_party/wordcount/configure ]] ||
            fail "the configure build wrote into the dependency's sources"
    else
        echo "(skipped 14-configure-dependencies: Autotools is not installed)"
    fi
    # 16: the cx.toml is what `cx init --from CMakeLists.txt` drafts, and it builds.
    expect_eq "$(run_in 16-migrate-cmake "$CX" -q run -- 100C -40F)" \
        $'   100.0C   212.0F   373.1K\n   -40.0C   -40.0F   233.1K'
    run_in 16-migrate-cmake "$CX" -q test >/dev/null || fail "16-migrate-cmake: cx test failed"
    mkdir "$WORK/migrate-draft"
    cp -R 16-migrate-cmake/CMakeLists.txt 16-migrate-cmake/src 16-migrate-cmake/include 16-migrate-cmake/tests \
        16-migrate-cmake/third_party "$WORK/migrate-draft/"
    draft="$(cd "$WORK/migrate-draft" &&
        "$CX" init --from CMakeLists.txt --dry-run --vcs none --author-from none 2>/dev/null)" ||
        fail "16-migrate-cmake: cx init --from failed"
    expect_eq "$(sed -n '/^\[package\]/,$p' <<<"$draft")" "$(sed -n '/^\[package\]/,$p' 16-migrate-cmake/cx.toml)"
    rm -rf "$WORK/migrate-draft"
    # 17: coverage with whichever compiler has its tools; fuzzing only with Clang's libFuzzer.
    run_in 17-coverage-fuzzing "$CX" -q test >/dev/null || fail "17-coverage-fuzzing: cx test failed"
    expect_eq "$(run_in 17-coverage-fuzzing "$CX" fuzz list)" "parse"
    # GCC's coverage: the job's compiler if it is GCC (CI's g++-14), else the system's g++, which
    # may predate <print> (Ubuntu 24.04's is GCC 13). cx finds the gcov that matches it.
    cov_cc=gcc cov_cxx=g++
    if [[ -n "${CXX:-}" ]] && ! echo | "$CXX" -dM -E -x c++ - 2>/dev/null | grep -q __clang__; then
        cov_cc="${CC:-gcc}" cov_cxx="$CXX"
    fi
    printf '#include <print>\nint main() { std::println("ok"); }\n' > "$WORK/covprobe17.cpp"
    if command -v gcov >/dev/null && command -v "$cov_cxx" >/dev/null &&
        ! echo | "$cov_cxx" -dM -E -x c++ - 2>/dev/null | grep -q __clang__ &&
        "$cov_cxx" -std=c++23 "$WORK/covprobe17.cpp" -o "$WORK/covprobe17" >/dev/null 2>&1; then # linked: MinGW's needs more
        out="$(cd 17-coverage-fuzzing && CC="$cov_cc" CXX="$cov_cxx" "$CX" test --coverage 2>&1)" ||
            fail "17-coverage-fuzzing: cx test --coverage failed: $out"
        expect_contains "$out" "src/roman.cpp"
    else
        echo "(skipped 17-coverage-fuzzing --coverage: needs gcov and a GCC with <print>)"
    fi
    # Linked, not only compiled: Apple Clang accepts -fsanitize=fuzzer-no-link but has no
    # libFuzzer runtime, so only linking a target with -fsanitize=fuzzer tells.
    printf '#include <cstddef>\n#include <cstdint>\nextern "C" int LLVMFuzzerTestOneInput(const std::uint8_t*, std::size_t) { return 0; }\n' \
        > "$WORK/fuzzprobe17.cpp"
    if command -v clang++ >/dev/null && clang++ -fsanitize=fuzzer,address,undefined "$WORK/fuzzprobe17.cpp" \
        -o "$WORK/fuzzprobe17" >/dev/null 2>&1; then
        out="$(cd 17-coverage-fuzzing && CC=clang CXX=clang++ "$CX" -q fuzz run parse --time 3 2>&1)" ||
            fail "17-coverage-fuzzing: cx fuzz run failed (or the fuzzer found a problem): $out"
    else
        echo "(skipped 17-coverage-fuzzing fuzz run: clang++ has no libFuzzer runtime)"
    fi
    # 18: a script with its manifest inside, using a path dependency next to it.
    expect_eq "$(printf 'the cat and the dog and the bird\n' | run_in 18-single-file "$CX" -q run top-words.cpp -- 2)" \
        $'   3 the\n   2 and'
    [[ ! -e 18-single-file/target ]] || fail "18-single-file: the script was built next to itself"
    # 19: a registry at an address that doesn't exist, read from its mirror directory, and a patch.
    expect_eq "$(run_in 19-mirror-and-patch "$CX" -q run -- 1 2 3 4)" "mean 2.5, median 2.5"
    grep -q 'source = "registry+https://registry.example.com/index"' 19-mirror-and-patch/cx.lock ||
        fail "19-mirror-and-patch: cx.lock doesn't name the registry: $(cat 19-mirror-and-patch/cx.lock)"
    grep -q '^patches = \["sha256:' 19-mirror-and-patch/cx.lock ||
        fail "19-mirror-and-patch: cx.lock has no patch hash: $(cat 19-mirror-and-patch/cx.lock)"
    # 20: zlib through pkg-config, where its .pc file is installed.
    if command -v pkg-config >/dev/null && pkg-config --exists zlib; then
        expect_contains "$(run_in 20-pkg-config "$CX" -q run)" "1000 bytes -> "
        run_in 20-pkg-config "$CX" -q install --lib --root "$WORK/squeeze-prefix" >/dev/null ||
            fail "20-pkg-config: cx install --lib failed"
        grep -q '^Requires: zlib >= 1.2.0$' "$WORK/squeeze-prefix/lib/pkgconfig/squeeze.pc" ||
            fail "20-pkg-config: unexpected squeeze.pc: $(cat "$WORK/squeeze-prefix/lib/pkgconfig/squeeze.pc")"
    else
        echo "(skipped 20-pkg-config: pkg-config or zlib's .pc file is missing)"
    fi
    # 21: aliases from .cx/config.toml, and an external command (a shell script, so not on Windows).
    expect_eq "$(run_in 21-aliases-and-commands "$CX" -q hi Ada)" "Hello, Ada!"
    expect_eq "$(run_in 21-aliases-and-commands "$CX" version)" "greeter 0.3.0"
    if [[ -z "$WINDOWS" ]]; then
        expect_eq "$(PATH="$PWD/21-aliases-and-commands/tools:$PATH" run_in 21-aliases-and-commands "$CX" lines)" \
            "greeter 0.3.0: 1 source file, 7 lines"
    fi
    # 22: a test program's cases through the `cx` protocol, and a bench baseline (no --threshold:
    # timings vary on CI machines).
    expect_eq "$(run_in 22-test-cases-and-baselines "$CX" -q test --list | grep '^checksums/' | tr '\n' ' ')" \
        "checksums/adler32/empty checksums/adler32/wikipedia checksums/fnv1a/empty checksums/fnv1a/abc "
    expect_contains "$(cd 22-test-cases-and-baselines && "$CX" test adler32 2>&1)" "Finished 2 passed"
    run_in 22-test-cases-and-baselines "$CX" -q bench --save-baseline main >/dev/null ||
        fail "22-test-cases-and-baselines: cx bench --save-baseline failed"
    [[ -f 22-test-cases-and-baselines/target/bench/main/checksums.json ]] || fail "22: no saved baseline"
    out="$(cd 22-test-cases-and-baselines && "$CX" -q bench --baseline main 2>/dev/null)" ||
        fail "22-test-cases-and-baselines: cx bench --baseline failed"
    expect_contains "$out" "adler32 64 KiB"
    # 23: the policy passes thanks to its exception and fails without it; the release build reproduces.
    run_in 23-policy-and-reproducible "$CX" -q lock || fail "23-policy-and-reproducible: cx lock failed"
    expect_contains "$(cd 23-policy-and-reproducible && "$CX" audit --policy-only 2>&1)" \
        "Checked 2 packages against [policy]"
    run_in 23-policy-and-reproducible "$CX" -q test >/dev/null || fail "23-policy-and-reproducible: cx test failed"
    expect_eq "$(run_in 23-policy-and-reproducible "$CX" -q run --release -- 2)" $'n  n^2\n1  1\n2  4'
    expect_contains "$(cd 23-policy-and-reproducible && "$CX" verify --rebuild --release 2>&1)" \
        "Verified 1 outputs are the same when built at another path"
    sed '/^\[\[policy.exception\]\]/,$d' 23-policy-and-reproducible/cx.toml > "$WORK/policy-cx.toml"
    cp "$WORK/policy-cx.toml" 23-policy-and-reproducible/cx.toml
    if out="$(cd 23-policy-and-reproducible && "$CX" audit --policy-only 2>&1)"; then
        fail "23-policy-and-reproducible: the GPL dev-dependency passed without its exception"
    fi
    expect_contains "$out" "slowdiff v0.2.0 (dev-dependency): is licensed \`GPL-3.0-or-later\`"
    # 24: a package from the template, with a placeholder given, one defaulted and names replaced.
    "$CX" -q new greeter24 --template 24-project-template --define greeting=Howdy --vcs none </dev/null ||
        fail "24-project-template: cx new --template failed"
    [[ -f greeter24/include/greeter24/greeter24.hpp && -f greeter24/tests/test_greeter24.cpp ]] ||
        fail "24-project-template: file names weren't rendered: $(cd greeter24 && find . -type f)"
    [[ ! -e greeter24/cx-template.toml ]] || fail "24-project-template: cx-template.toml was copied"
    expect_contains "$(cat greeter24/cx.toml)" 'license = "MIT"'
    expect_contains "$(cat greeter24/.github/workflows/ci.yml)" 'runs-on: ${{ matrix.os }}'
    expect_eq "$(run_in greeter24 "$CX" -q run -- Ada)" "Howdy, Ada!"
    expect_contains "$(cd greeter24 && "$CX" test 2>&1)" "Finished 2 passed"
    rm -rf greeter24
    # 25: a CMake project whose find_package(textutil) cx answers.
    (
        cd 25-cmake-provider
        if out="$("$CX" build 2>&1)"; then fail "25-cmake-provider: cx build built it"; fi
        expect_contains "$out" "cmake --preset cx"
        PATH="$(dirname "$CX"):$PATH" cmake --preset cx >/dev/null 2>&1 || fail "25-cmake-provider: cmake --preset cx failed"
        cmake --build build/cx >/dev/null 2>&1 || fail "25-cmake-provider: the CMake build failed"
        program=build/cx/wordfreq
        [[ -n "$WINDOWS" ]] && program="$(find build/cx -name wordfreq.exe | head -n 1)"
        expect_eq "$(printf 'The cat. the CAT and a dog\n' | "$program" | tr -d '\r')" $'   2 cat\n   2 the\n   1 a'
    ) || fail "25-cmake-provider failed"
    # 26: feature sets (the empty one skipped), metadata, and the inspection commands.
    expect_eq "$(run_in 26-inspection-and-metadata "$CX" -q run -- warn disk full)" "[warn] disk full"
    expect_eq "$(run_in 26-inspection-and-metadata "$CX" -q run --features jsonw -- warn disk full)" \
        '{"level": "warn", "message": "disk full"}'
    expect_contains "$(cd 26-inspection-and-metadata && "$CX" check --unused-deps 2>&1)" "every dependency is used"
    out="$(cd 26-inspection-and-metadata && "$CX" check --each-feature 2>&1)" ||
        fail "26-inspection-and-metadata: cx check --each-feature failed: $out"
    expect_contains "$out" "Finished 3 feature sets"
    expect_contains "$(run_in 26-inspection-and-metadata "$CX" metadata)" '"tag-prefix":"logfmt-v"'
    expect_contains "$(run_in 26-inspection-and-metadata "$CX" expand src/logfmt.cpp)" 'std::format("[{}] {}"'
    expect_contains "$(run_in 26-inspection-and-metadata "$CX" asm src/logfmt.cpp logfmt::escape --release)" \
        "logfmt::escape"
    # 27 downloads Conan, xmake and their packages, so it isn't run here.
    # 28: import std, where the compiler can build the std module (and Ninja can scan modules).
    if out="$(cd 28-import-std && "$CX" -q run -- 3 4 5 2>&1)"; then
        expect_contains "$out" "perimeter 12, area 6"
        run_in 28-import-std "$CX" -q test >/dev/null || fail "28-import-std: cx test failed"
        run_in 28-import-std "$CX" -q check >/dev/null || fail "28-import-std: cx check failed"
    else
        case "$out" in
            *"\`import std\` needs Clang 18 or newer"* | *"module sources"* | *"need the Ninja generator"* | \
                *"clang-scan-deps"* | *"C++20 modules, which CMake can't build with"*) ;;
            *) fail "28-import-std failed without saying why: $out" ;;
        esac
    fi
    # 29: "auto" builds with Ninja where it's installed, else with CMake; the same results.
    expect_eq "$(echo "the cat and the hat and the bat" | run_in 29-ninja-backend "$CX" -q run -- 2)" "the: 3, and: 2"
    expect_eq "$(run_in 29-ninja-backend "$CX" -q run --features ignore-case -- 1 <<<"The the THE")" "the: 3"
    run_in 29-ninja-backend "$CX" -q test >/dev/null || fail "29-ninja-backend: cx test failed"
    if command -v ninja >/dev/null && [[ -z "$WINDOWS" ]]; then
        [[ -f 29-ninja-backend/target/debug/cx-ninja/build.ninja ]] || fail "29-ninja-backend didn't use Ninja"
    fi
    # 30: firmware, built for the host (the Cortex-M build needs arm-none-eabi-gcc).
    expect_eq "$(run_in 30-firmware "$CX" -q run)" "blinked 6 times"
    run_in 30-firmware "$CX" -q test >/dev/null || fail "30-firmware: cx test failed"
    # 31: the host build; the musl one where musl-gcc is installed.
    expect_eq "$(run_in 31-static-musl "$CX" -q run -- 360)" "360 = 2 * 2 * 2 * 3 * 3 * 5"
    run_in 31-static-musl "$CX" -q test >/dev/null || fail "31-static-musl: cx test failed"
    if command -v musl-gcc >/dev/null && [[ "$(uname -m)" == "x86_64" ]]; then
        run_in 31-static-musl "$CX" -q build --target x86_64-linux-musl >/dev/null || fail "31-static-musl: musl build failed"
        expect_eq "$(31-static-musl/target/x86_64-linux-musl/debug/factor 97)" "97 = 97"
    fi
    # [workspace.lints], a member's own [lints] and --deny-warnings: the examples' code has no warnings.
    run_in 32-lints "$CX" -q test --deny-warnings >/dev/null || fail "32-lints: cx test --deny-warnings failed"
    expect_eq "$(run_in 32-lints "$CX" -q run -p summary -- 1 2 3 4)" "mean 2.5, range 3"
    if [[ -z "$WINDOWS" ]]; then
        grep -q -- "-Wold-style-cast" "$(build_tree 32-lints/target/debug)/compile_commands.json" ||
            fail "32-lints: summary's pedantic level didn't apply"
    fi
    # Constraints, overrides, --precise and cx upgrade, with the registry in the example.
    expect_eq "$(run_in 33-upgrade-and-resolver "$CX" -q run)" "units 2.0.1, ticker 1.1.0: 2500 m ##"
    grep -q 'source = "registry+https://registry.example.com/demo"' 33-upgrade-and-resolver/cx.lock ||
        fail "33-upgrade-and-resolver: cx.lock doesn't name the registry"
    expect_contains "$(run_in 33-upgrade-and-resolver "$CX" tree)" "units v2.0.1 (overridden: ^2)"
    # chart asks for units ^2.0.0 itself, so its edge isn't marked.
    [[ "$(run_in 33-upgrade-and-resolver "$CX" tree | grep -A1 chart)" != *"overridden"* ]] ||
        fail "33-upgrade-and-resolver: an edge the override doesn't change is marked"
    out="$(cd 33-upgrade-and-resolver && "$CX" update units --precise 2.0.0 2>&1)" &&
        fail "33-upgrade-and-resolver: --precise 2.0.0 succeeded"
    expect_contains "$out" "\`[resolver.constraints] units\` in cx.toml allows only units >=2.0.1"
    # Resolving as of a date: the example's index entries are dated.
    run_in 33-upgrade-and-resolver "$CX" -q update ticker --exclude-newer 2026-11-01 ||
        fail "33: --exclude-newer failed"
    expect_eq "$(run_in 33-upgrade-and-resolver "$CX" -q run)" "units 2.0.1, ticker 1.0.0: 2500 m ##"
    run_in 33-upgrade-and-resolver "$CX" -q update ticker || fail "33: cx update ticker failed"
    expect_eq "$(run_in 33-upgrade-and-resolver "$CX" -q run)" "units 2.0.1, ticker 1.1.0: 2500 m ##"
    run_in 33-upgrade-and-resolver "$CX" -q update ticker --precise 1.0.0 || fail "33: --precise 1.0.0 failed"
    expect_eq "$(run_in 33-upgrade-and-resolver "$CX" -q run)" "units 2.0.1, ticker 1.0.0: 2500 m ##"
    out="$(cd 33-upgrade-and-resolver && "$CX" upgrade --dry-run 2>&1)"
    expect_contains "$out" "Upgrading ticker ^1.0 -> ^1.1.0"
    expect_contains "$out" "(ticker ^1.0 -> ^2.0.0); use --incompatible"
    run_in 33-upgrade-and-resolver "$CX" -q upgrade --incompatible || fail "33: cx upgrade --incompatible failed"
    grep -q '^ticker = { version = "\^2.0.0", registry = "demo" }$' 33-upgrade-and-resolver/cx.toml ||
        fail "33: ticker wasn't upgraded"
    expect_eq "$(run_in 33-upgrade-and-resolver "$CX" -q run)" "units 2.0.1, ticker 2.0.0: 2500 m ##"
    # A build script: a generated table and header, a feature, a variable it asked for, both backends.
    expect_eq "$(run_in 34-build-script "$CX" -q run -- 3 mi km)" "3 mi = 4.828 km"
    expect_contains "$(run_in 34-build-script "$CX" -q run -- --list)" "8 units, table built for "
    expect_eq "$(run_in 34-build-script "$CX" -q run --features nautical -- 2 nmi km)" "2 nmi = 3.704 km"
    expect_contains "$(run_in 34-build-script "$CX" why --define CONVERT_NAUTICAL --features nautical)" \
        "set by the build script \`build.cpp\` of \`convert\`"
    expect_eq "$(CONVERT_EXTRA_UNITS="league=4828.032" run_in 34-build-script "$CX" -q run -- 1 league mi)" \
        "1 league = 3.000 mi"
    expect_eq "$(CX_BUILD_BACKEND=cmake run_in 34-build-script "$CX" -q run -- 3 mi km)" "3 mi = 4.828 km"
    run_in 34-build-script "$CX" -q test >/dev/null || fail "34-build-script: cx test failed"
    # Resources next to the programs (and a test's fixture), and a release archive with them.
    expect_eq "$(run_in 35-resources-and-dist "$CX" -q run)" \
        "Nothing in life is to be feared, it is only to be understood. (Marie Curie)"
    expect_eq "$(run_in 35-resources-and-dist "$CX" -q run -- --topic computing)" \
        "Simplicity is prerequisite for reliability. (Edsger W. Dijkstra)"
    run_in 35-resources-and-dist "$CX" -q test >/dev/null || fail "35-resources-and-dist: cx test failed"
    expect_contains "$(run_in 35-resources-and-dist "$CX" why --define QUOTES_DEFAULT_TOPIC)" "(cx.toml:25)"
    run_in 35-resources-and-dist "$CX" -q dist >/dev/null || fail "35-resources-and-dist: cx dist failed"
    [[ -f 35-resources-and-dist/target/dist/SHA256SUMS && -f 35-resources-and-dist/target/dist/install.sh ]] ||
        fail "35-resources-and-dist: cx dist wrote no SHA256SUMS or install.sh"
    if [[ -z "$WINDOWS" ]]; then
        listing="$(tar -tzf 35-resources-and-dist/target/dist/quotes-0.1.0-*.tar.gz)"
        expect_contains "$listing" "share/quotes/data/science.txt"
        expect_contains "$listing" "README.md"
    fi
    # Scoped packages: a registry one next to a package without the scope, its feature, and a path one behind `dep:`.
    expect_eq "$(run_in 36-scoped-packages "$CX" -q run -- hello big world)" "HELLO BIG WORLD (3 words)"
    expect_eq "$(run_in 36-scoped-packages "$CX" -q run --features title,frame -- hello big world)" \
        "[ Hello Big World (3 words) ]"
    expect_contains "$(run_in 36-scoped-packages "$CX" tree)" "acme/text v1.0.0"
    # The line to add names the registry it was looked up in.
    expect_contains "$(run_in 36-scoped-packages "$CX" info acme/text --registry demo)" \
        '"acme/text" = { version = "^1.0.0", registry = "demo" }'
    expect_contains "$(run_in 36-scoped-packages "$CX" tree)" "text v2.1.0"
    # A program with a source file per platform; the Windows one where MinGW-w64 is installed.
    if [[ -n "$WINDOWS" ]]; then joined='docs\src\main.cpp'; else joined="docs/src/main.cpp"; fi
    expect_eq "$(run_in 37-windows-programs "$CX" -q run -- docs src main.cpp)" "$joined"
    run_in 37-windows-programs "$CX" -q test >/dev/null || fail "37-windows-programs: cx test failed"
    if command -v x86_64-w64-mingw32-g++ >/dev/null && command -v x86_64-w64-mingw32-gcc >/dev/null; then
        # Without CC and CXX, which win over --target's compilers.
        (unset CC CXX && run_in 37-windows-programs "$CX" -q build --deny-warnings --target x86_64-w64-mingw32 >/dev/null) ||
            fail "37-windows-programs: the MinGW build failed"
        [[ "$(head -c 2 37-windows-programs/target/x86_64-w64-mingw32/debug/pathkit.exe)" == MZ ]] ||
            fail "37-windows-programs: pathkit.exe is not a Windows program"
    fi
    # cx fetch from the example's registry over HTTP, then a build after the server is gone.
    (
        cd 38-fetch-offline
        export CX_HOME="$WORK/fetch-example-home"
        export CX_REGISTRY_MIRROR_DEMO
        start_server "$WORK/examples/38-fetch-offline/registry"
        CX_REGISTRY_MIRROR_DEMO="http://127.0.0.1:$PORT"
        out="$("$CX" fetch 2>&1)" || fail "38-fetch-offline: cx fetch failed: $out"
        expect_contains "$out" "Fetched 2 packages for every platform"
        stop_server
        [[ ! -e target ]] || fail "38-fetch-offline: cx fetch built something"
        expect_eq "$("$CX" -q run --offline --locked -- 2026 2>/dev/null)" "2026 = MMXXVI"
    ) || fail "38-fetch-offline failed"
    # C and C++ with their own standards and flags, with both backends. rle.c isn't valid C23.
    for backend in auto cmake; do
        export CX_BUILD_BACKEND="$backend"
        rm -rf 39-c-and-cpp/target
        expect_eq "$(run_in 39-c-and-cpp "$CX" -q run -- aaabccdd)" "3a1b2c2d"
        expect_eq "$(run_in 39-c-and-cpp "$CX" -q run -- --decode 3a1b2c2d)" "aaabccdd"
        expect_eq "$(run_in 39-c-and-cpp "$CX" -q run --profile small -- xx)" "2x"
        run_in 39-c-and-cpp "$CX" -q test >/dev/null || fail "39-c-and-cpp: cx test failed"
    done
    unset CX_BUILD_BACKEND
    expect_contains "$(run_in 39-c-and-cpp "$CX" why --flag=-fno-rtti)" "the C++ sources of \`codec\`"
    out="$(run_in 39-c-and-cpp "$CX" why --source codec/src/rle.c)"
    expect_contains "$out" "-std=gnu11"
    [[ "$out" != *"-fno-rtti"* && "$out" != *"-std=c++"* ]] || fail "39-c-and-cpp: C++ settings on a C source: $out"
    # Each mistake is reported with its line, and with the fix where there is one.
    expect_eq "$(run_in 40-readable-errors "$CX" -q run)" "HELLO!"
    for mistake in 'version|+ version = "1.0.0"' 'quotes|possible fix: put it in quotes' 'brackets|+ [[bin]]' \
        'sources|help: remove the others' 'feature|possible fix: did you mean `color`?'; do
        dir="40-readable-errors/mistakes/${mistake%%|*}"
        status=0
        out="$(cd "$dir" && "$CX" tree 2>&1)" || status=$?
        expect_eq "$status" "3"
        expect_contains "$out" "${mistake#*|}"
    done
    # An index made from a vcpkg port, then upstream's next release. The server stands for upstream.
    (
        cd 41-library-index
        start_server "$PWD/upstream"
        edit "s/127\.0\.0\.1:8000/127.0.0.1:$PORT/" ports/slug/portfile.cmake
        "$CX" -q index init target/index
        "$CX" -q index import vcpkg ports slug --index target/index
        out="$("$CX" index check slug --index target/index 2>&1)" || fail "41-library-index: the check failed: $out"
        expect_contains "$out" "Passed slug v1.0.0"
        expect_eq "$("$CX" -q run -- "Hello, World!" 2>/dev/null)" "hello-world- (slug 1.0.0)"
        out="$("$CX" index bump slug --index target/index 2>&1)" || fail "41-library-index: the bump failed: $out"
        expect_contains "$out" "Added slug v1.1.0"
        "$CX" -q update
        expect_eq "$("$CX" -q run -- "Hello, World!" 2>/dev/null)" "hello-world (slug 1.1.0)"
        "$CX" -q index site target/index target/site
        [[ -f target/site/packages/slug/index.html ]] || fail "41-library-index: the site has no page for slug"
        stop_server
    ) || fail "41-library-index failed"
    # A workspace published to a cx-registry, whose packages belong to who published them first.
    (
        cd 42-team-registry
        "$CX_REGISTRY_BIN" init target/registry 2>/dev/null
        CX_TOKEN_TEAM="$("$CX_REGISTRY_BIN" user add target/registry alice 2>/dev/null | tr -d '\r')"
        bob="$("$CX_REGISTRY_BIN" user add target/registry bob 2>/dev/null | tr -d '\r')"
        start_registry target/registry --quota 100 --max-uploads-per-hour 60
        export CX_TOKEN_TEAM CX_REGISTRY_TEAM="http://127.0.0.1:$REGISTRY_PORT"
        "$CX" -q test >/dev/null 2>&1 || fail "42-team-registry: cx test failed"
        expect_eq "$("$CX" -q run -p howlong -- 1h30m 2>/dev/null)" "1h30m = 5400 s"
        out="$("$CX" publish --workspace --registry team 2>&1)" || fail "42-team-registry: cx publish failed: $out"
        expect_contains "$out" "Published howlong v0.1.0"
        [[ "$out" != *"warning:"* ]] || fail "42-team-registry: publishing warns: $out"
        expect_contains "$("$CX" publish --workspace --registry team 2>&1)" "nothing to publish"
        expect_eq "$("$CX" -q x howlong --registry team -- 2h 2>/dev/null)" "2h = 7200 s"
        if out="$(CX_TOKEN_TEAM="$bob" "$CX" yank durations@0.1.0 --registry team 2>&1)"; then
            fail "42-team-registry: bob yanked alice's package"
        fi
        expect_contains "$out" "not an owner"
        "$CX" -q owner add durations bob --registry team
        expect_contains "$("$CX" owner list durations --registry team)" "bob"
        stop_registry
    ) || fail "42-team-registry failed"
    # Ports that say little: the targets, the old CMake minimum and the missing dependency come from the sources.
    (
        cd 43-index-drafts
        start_server "$PWD/upstream"
        edit "s/127\.0\.0\.1:8000/127.0.0.1:$PORT/" ports/hue/portfile.cmake
        edit "s/127\.0\.0\.1:8000/127.0.0.1:$PORT/" ports/palette/portfile.cmake
        "$CX" -q index init target/index
        "$CX" -q index import vcpkg ports palette --with-dependencies --index target/index
        expect_contains "$(cat target/index/3/h/hue)" 'targets = ["hue::hue"]'
        expect_contains "$(cat target/index/3/h/hue)" 'CMAKE_POLICY_VERSION_MINIMUM = "3.5"'
        expect_contains "$(cat target/index/3/h/hue)" 'set `license = "MIT"`'
        expect_contains "$(cat target/index/pa/le/palette)" 'targets = ["palette::palette"]'
        out="$("$CX" index check --all --link-all --index target/index 2>&1)" || fail "43-index-drafts: the check failed: $out"
        expect_contains "$out" "2 passed, 0 failed"
        for backend in auto cmake; do
            expect_eq "$(CX_BUILD_BACKEND="$backend" "$CX" -q run -- 3 2>/dev/null)" $'#ff0000\n#00ff00\n#0000ff'
        done
        stop_server
    ) || fail "43-index-drafts failed"
    # Overlays: one that misses a source file, checks at once and resumed, and a release with a new file.
    (
        cd 44-index-overlays
        export CX_HOME="$WORK/overlays-example-home" # nothing has passed there yet
        start_server "$PWD/upstream"
        edit "s/127\.0\.0\.1:8000/127.0.0.1:$PORT/" ports/morse/portfile.cmake
        edit "s/127\.0\.0\.1:8000/127.0.0.1:$PORT/" ports/rot13/portfile.cmake
        "$CX" -q index init target/index
        "$CX" -q index import vcpkg ports morse rot13 --index target/index
        expect_contains "$("$CX" index overlay morse --index target/index 2>&1)" "--sources 'src/*.c' --include include"
        "$CX" -q index overlay rot13 --header-only --index target/index
        "$CX" -q index overlay morse --sources src/encode.c --index target/index
        if out="$("$CX" index check morse --index target/index 2>&1)"; then
            fail "44-index-overlays: morse passed without table.c"
        fi
        expect_contains "$out" "morse_code"
        edit 's#src/encode\.c#src/encode.c\n    src/table.c#' target/index/overlays/morse/1.0.0/CMakeLists.txt
        "$CX" -q index overlay morse --index target/index
        out="$("$CX" index check --all --jobs 2 --index target/index 2>&1)" || fail "44-index-overlays: the check failed: $out"
        expect_contains "$out" "2 passed, 0 failed"
        [[ -f target/index-check/morse-1.0.0.log ]] || fail "44-index-overlays: morse has no log"
        expect_contains "$("$CX" index check --all --resume --index target/index 2>&1)" "0 passed, 0 failed, 2 skipped"
        out="$("$CX" index bump morse --index target/index 2>&1)" || fail "44-index-overlays: the bump failed: $out"
        expect_contains "$out" "Added morse v1.1.0"
        expect_contains "$out" "src/decode.c"
        edit 's#src/encode\.c#src/decode.c\n    src/encode.c#' target/index/overlays/morse/1.1.0/CMakeLists.txt
        "$CX" -q index overlay morse --index target/index
        out="$("$CX" index check --all --resume --index target/index 2>&1)" || fail "44-index-overlays: the check failed: $out"
        expect_contains "$out" "1 passed, 0 failed, 1 skipped"
        expect_eq "$("$CX" -q run -- "cx 42" 2>/dev/null)" "-.-. -..- / ....- ..--- = CX 42 (rot13: PK 42)"
        stop_server
    ) || fail "44-index-overlays failed"
    [[ -z "$EXAMPLES_FAILED" ]]
)
cd "$WORK"

# --- cx self update --------------------------------------------------------------

# Releases in GitHub's layout (<base>/download/v<version>/, <base>/latest/download/) in
# a local directory. The new "cx" is a script that prints its version, so a copy of cx
# can be replaced and checked. Not on Windows, where the programs must be .exe files.
if [[ -z "$WINDOWS" ]]; then
step "self update: latest, a given version, checksums, signatures and broken builds"
(
    SELF="$WORK/self"
    mkdir -p "$SELF/bin" "$SELF/releases/latest/download"
    export CX_SELF_UPDATE_URL="$SELF/releases"
    current="$("$CX" --version | cut -d' ' -f2)"
    platform="$("$CX" self version | sed -E 's/^cx [^ ]+ \(([^,]+).*/\1/')"
    fresh_cx() { rm -rf "$SELF/bin"; mkdir -p "$SELF/bin"; cp "$CX" "$SELF/bin/cx"; }
    # make_release VERSION [REPORTED]: a release whose cx says `cx REPORTED` (default VERSION).
    make_release() {
        local dir="$SELF/releases/download/v$1" name="cx-$1-$platform"
        mkdir -p "$dir/$name"
        printf '#!/bin/sh\necho "cx %s"\n' "${2:-$1}" > "$dir/$name/cx"
        printf '#!/bin/sh\necho "cx-registry %s"\n' "$1" > "$dir/$name/cx-registry"
        chmod +x "$dir/$name/cx" "$dir/$name/cx-registry"
        tar -czf "$dir/$name.tar.gz" -C "$dir" "$name"
        rm -rf "${dir:?}/$name"
        printf 'version = "%s"\n\n[[asset]]\nplatform = "%s"\nfile = "%s.tar.gz"\nsha256 = "%s"\n' \
            "$1" "$platform" "$name" "$(sha256 "$dir/$name.tar.gz")" > "$dir/cx-release.toml"
    }
    make_release 99.0.0
    cp "$SELF/releases/download/v99.0.0/cx-release.toml" "$SELF/releases/latest/download/"

    fresh_cx
    expect_contains "$("$SELF/bin/cx" self update --dry-run 2>&1)" "cx v99.0.0 (this is v$current)"
    expect_eq "$("$SELF/bin/cx" --version)" "cx $current"

    # cx and the cx-registry next to it are both replaced, and nothing is left behind.
    cp "$CX_REGISTRY_BIN" "$SELF/bin/cx-registry"
    expect_contains "$(no_tar "$SELF/bin/cx" self update 2>&1)" "Updated cx v$current -> v99.0.0"
    expect_eq "$("$SELF/bin/cx" --version)" "cx 99.0.0"
    expect_eq "$("$SELF/bin/cx-registry")" "cx-registry 99.0.0"
    expect_eq "$(ls -A "$SELF/bin" | tr '\n' ' ')" "cx cx-registry "

    # Already the latest version.
    printf 'version = "%s"\n' "$current" > "$SELF/releases/latest/download/cx-release.toml"
    fresh_cx
    expect_contains "$("$SELF/bin/cx" self update 2>&1)" "cx v$current is the latest version"

    # A given version, also an older one (here: newer, as the script can't tell).
    make_release 98.0.0
    expect_contains "$("$SELF/bin/cx" self update v98.0.0 2>&1)" "Updated cx v$current -> v98.0.0"
    expect_eq "$("$SELF/bin/cx" --version)" "cx 98.0.0"

    fresh_cx
    if out="$("$SELF/bin/cx" self update 97.0.0 2>&1)"; then fail "a missing version was installed"; fi
    expect_contains "$out" "there is no cx v97.0.0"

    # A wrong checksum, or a build that isn't the version it claims, changes nothing.
    edit 's/^sha256 = "[0-9a-f]{64}"/"sha256 = \"" . ("0" x 64) . "\""/e' "$SELF/releases/download/v98.0.0/cx-release.toml"
    if out="$("$SELF/bin/cx" self update 98.0.0 2>&1)"; then fail "a wrong checksum was accepted"; fi
    expect_contains "$out" "checksum"
    make_release 96.0.0 1.0.0
    if out="$("$SELF/bin/cx" self update 96.0.0 2>&1)"; then fail "a broken build was installed"; fi
    expect_contains "$out" "isn't v96.0.0"
    expect_eq "$("$SELF/bin/cx" --version)" "cx $current"
    expect_eq "$(ls -A "$SELF/bin")" "cx"

    # With release keys, cx-release.toml must be signed by one of them.
    "$CX" -q index keygen --out "$SELF/release.key" > "$SELF/release.pub"
    export CX_SELF_UPDATE_KEYS="$(cat "$SELF/release.pub")"
    if out="$("$SELF/bin/cx" self update 99.0.0 2>&1)"; then fail "an unsigned release was installed"; fi
    expect_contains "$out" "not signed"
    "$CX" -q index sign --key "$SELF/release.key" "$SELF/releases/download/v99.0.0/cx-release.toml"
    expect_contains "$("$SELF/bin/cx" self update 99.0.0 2>&1)" "-> v99.0.0"

    # --offline never touches the network.
    fresh_cx
    if out="$(CX_SELF_UPDATE_URL=http://127.0.0.1:9/releases "$SELF/bin/cx" --offline self update 2>&1)"; then
        fail "self update ran offline"
    fi
    expect_contains "$out" "offline"
)
cd "$WORK"
fi

# --- configuration files and credentials ------------------------------------------

step "config: a project .cx/config.toml names the registry"
(
    unset CX_REGISTRY
    "$CX" -q new cfgapp --vcs none
    cd cfgapp
    mkdir -p .cx
    printf '[registries]\ndefault = "%s"\n' "${FILE_URL}$INDEX" > .cx/config.toml
    "$CX" -q add mathx@^1
    expect_contains "$(cat cx.lock)" "source = \"registry+${FILE_URL}$INDEX\""
    list="$("$CX" config list)"
    expect_contains "$list" "registries.default = \"${FILE_URL}$INDEX\""
    expect_contains "$list" "project config"
    expect_eq "$("$CX" config get registries.default)" "${FILE_URL}$INDEX"
    # Environment variables win over the files.
    expect_eq "$(CX_REGISTRY=${FILE_URL}elsewhere "$CX" config get registries.default)" "${FILE_URL}elsewhere"
    "$CX" -q config set build.jobs 3
    expect_contains "$(cat "$XDG_CONFIG_HOME/cx/config.toml")" "jobs = 3"
    expect_contains "$("$CX" config list)" "build.jobs = 3"
    "$CX" -q config unset build.jobs
    if out="$("$CX" config set build.jobs lots 2>&1)"; then fail "an invalid value was accepted"; fi
    expect_contains "$out" "must be a number"
    if out="$("$CX" config get no.such.key 2>&1)"; then fail "an unknown key was accepted"; fi
    expect_contains "$out" "unknown configuration key"
)

step "config: tokens are sent to the registry, and never printed"
CX_TEST_TOKEN=s3cret-token start_server
(
    unset CX_REGISTRY
    "$CX" -q new tokapp --vcs none
    cd tokapp
    mkdir -p .cx
    printf '[registries]\ndefault = "http://127.0.0.1:%s"\n' "$PORT" > .cx/config.toml
    if out="$("$CX" add mathx 2>&1)"; then fail "the registry accepted a request without a token"; fi
    expect_contains "$out" "HTTP 401"
    expect_contains "$out" "cx login"
    echo "s3cret-token" | "$CX" -q login
    if [[ -z "$WINDOWS" ]]; then
        [[ "$(file_mode "$XDG_CONFIG_HOME/cx/credentials.toml")" == 600 ]] || fail "credentials.toml is not mode 600"
    fi
    out="$("$CX" -v add mathx@^1 2>&1)" || fail "add with a token failed: $out"
    [[ "$out" != *s3cret* ]] || fail "the token appeared in verbose output"
    expect_contains "$out" "with an authorization token"
    grep -q "AUTH /config.toml Bearer s3cret-token" "$WORK/server.log" || fail "the token was not sent"
    expect_contains "$("$CX" config list)" "token.default = <hidden>"
    [[ "$("$CX" config list)" != *s3cret* ]] || fail "the token appeared in cx config list"
    # Credentials other users can read are refused (Windows has no such mode bits).
    if [[ -z "$WINDOWS" ]]; then
        chmod 644 "$XDG_CONFIG_HOME/cx/credentials.toml"
        out="$("$CX" tree 2>&1)" || true
        expect_contains "$out" "can be read by other users"
        chmod 600 "$XDG_CONFIG_HOME/cx/credentials.toml"
    fi
    "$CX" -q logout
    if grep -q s3cret "$XDG_CONFIG_HOME/cx/credentials.toml"; then fail "logout kept the token"; fi
)
stop_server

# --- features -------------------------------------------------------------------
# fancy: default = ["std"]; `color` enables the optional dependency mathx.
fancy="$WORK/src/fancy"
mkdir -p "$fancy/include/fancy"
printf '%s\n' \
    '[package]' 'name = "fancy"' 'version = "1.0.0"' '' \
    '[dependencies]' 'mathx = { version = "^1", optional = true }' '' \
    '[features]' 'default = ["std"]' 'std = []' 'color = ["dep:mathx"]' > "$fancy/cx.toml"
printf '%s\n' \
    '#pragma once' \
    '#include <string>' \
    '#ifdef CX_FEATURE_FANCY_COLOR' \
    '#include <mathx/mathx.hpp>' \
    '#endif' \
    'namespace fancy {' \
    'inline std::string info() {' \
    '    std::string s = "fancy";' \
    '#ifdef CX_FEATURE_FANCY_STD' \
    '    s += "+std";' \
    '#endif' \
    '#ifdef CX_FEATURE_FANCY_COLOR' \
    '    s += std::string{"+color("} + mathx::version() + ")";' \
    '#endif' \
    '    return s;' \
    '}' \
    '} // namespace fancy' > "$fancy/include/fancy/fancy.hpp"
publish fancy 1.0.0 cx "$fancy"
# The publish helper only writes plain requirements; add the optional dependency and features.
printf '%s\n' \
    '[version.dependencies]' 'mathx = { version = "^1", optional = true }' \
    '[version.features]' 'default = ["std"]' 'std = []' 'color = ["dep:mathx"]' >> "$INDEX/$(index_file fancy)"
start_server
export CX_REGISTRY="http://127.0.0.1:$PORT"

step "features: defaults, dependency features and --no-default-features"
"$CX" -q new featapp --vcs none
cd featapp
printf '#include <fancy/fancy.hpp>\n#include <print>\nint main() { std::println("{}", fancy::info()); }\n' > src/main.cpp
"$CX" -q add fancy
expect_eq "$("$CX" -q run 2>/dev/null)" "fancy+std"
"$CX" -q add fancy --features color
expect_contains "$(cat cx.toml)" 'features = ["color"]'
expect_eq "$("$CX" -q run 2>/dev/null)" "fancy+std+color(1.2.0)"
expect_contains "$("$CX" tree)" "fancy v1.0.0 [color, default, std]"
"$CX" -q add fancy --no-default-features
expect_eq "$("$CX" -q run 2>/dev/null)" "fancy"

step "features: root features select what is built, not what is locked"
printf '\n[features]\npretty = ["fancy/color"]\n' >> cx.toml
"$CX" -q build >/dev/null 2>&1
cp cx.lock "$WORK/lock-before"
expect_eq "$("$CX" -q run 2>/dev/null)" "fancy"
expect_eq "$("$CX" -q run --features pretty 2>/dev/null)" "fancy+color(1.2.0)"
cmp -s cx.lock "$WORK/lock-before" || fail "cx.lock changed with --features"
"$CX" -q build --locked --all-features >/dev/null 2>&1 || fail "--all-features changed the lockfile"

step "features: dep?/feature only applies when the dependency is enabled anyway"
cd "$WORK"
mkdir -p "$WORK/colorlib/include/colorlib"
printf '[package]\nname = "colorlib"\nversion = "1.0.0"\n\n[features]\nserde = []\n' > "$WORK/colorlib/cx.toml"
cat > "$WORK/colorlib/include/colorlib/colorlib.hpp" <<'EOF'
#pragma once
namespace colorlib {
inline const char* info() {
#ifdef CX_FEATURE_COLORLIB_SERDE
    return "color+serde";
#else
    return "color";
#endif
}
} // namespace colorlib
EOF
"$CX" -q new weakapp --vcs none
cd weakapp
cat >> cx.toml <<'EOF'
colorlib = { path = "../colorlib", optional = true }

[features]
serde = ["colorlib?/serde"]
color = ["dep:colorlib"]
EOF
cat > src/main.cpp <<'EOF'
#include <print>
#ifdef CX_FEATURE_WEAKAPP_COLOR
#include <colorlib/colorlib.hpp>
#endif
int main() {
#ifdef CX_FEATURE_WEAKAPP_COLOR
    std::println("{}", colorlib::info());
#else
    std::println("none");
#endif
}
EOF
expect_eq "$("$CX" -q run --features serde 2>/dev/null)" "none"
expect_eq "$("$CX" -q run --features color 2>/dev/null)" "color"
expect_eq "$("$CX" -q run --features serde,color 2>/dev/null)" "color+serde"
cd "$WORK"

step "features: a feature sets a CMake option of a plain CMake dependency"
mkdir -p "$WORK/flavor/include"
cat > "$WORK/flavor/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(flavor LANGUAGES CXX)
set(FLAVOR "plain" CACHE STRING "")
add_library(flavor INTERFACE)
target_compile_definitions(flavor INTERFACE "FLAVOR_NAME=\"${FLAVOR}\"")
EOF
"$CX" -q new flavorapp --vcs none
cd flavorapp
cat >> cx.toml <<'EOF'
flavor = { path = "../flavor", options = ["FLAVOR=mild"] }

[features]
spicy = ["flavor/FLAVOR=spicy"]
other = ["flavor/FLAVOR=sweet"]
EOF
printf '#include <print>\nint main() { std::println("{}", FLAVOR_NAME); }\n' > src/main.cpp
expect_eq "$("$CX" -q run 2>/dev/null)" "mild"
expect_eq "$("$CX" -q run --features spicy 2>/dev/null)" "spicy"
if out="$("$CX" build --features spicy,other 2>&1)"; then fail "conflicting CMake option features were accepted"; fi
expect_contains "$out" "set the CMake option \`FLAVOR\` of \`flavor\` to different values"
cd "$WORK/featapp"

step "features: unknown features are reported"
if out="$("$CX" build --features bogus 2>&1)"; then fail "an unknown root feature was accepted"; fi
expect_contains "$out" 'has no feature `bogus` (available: pretty)'
if out="$("$CX" add fancy --features nope 2>&1)"; then fail "an unknown dependency feature was accepted"; fi
expect_contains "$out" "no versions of fancy[nope]"
stop_server
cd "$WORK"

# --- publishing ------------------------------------------------------------------

PUBINDEX="$WORK/pubindex"
mkdir -p "$PUBINDEX"
echo 'dl = "archives/{name}-{version}.tar.gz"' > "$PUBINDEX/config.toml"

# make_pubmath VERSION: a library whose header reports its version.
make_pubmath() {
    rm -rf "$WORK/pubmath"
    "$CX" -q new --lib pubmath --vcs none
    edit "s/^version = \"0.1.0\"/version = \"$1\"\ndescription = \"Math for tests\"\nlicense = \"MIT\"/" pubmath/cx.toml
    printf '#pragma once\nnamespace pubmath { inline const char* version() { return "%s"; } }\n' "$1" \
        > pubmath/include/pubmath/pubmath.hpp
    rm -f pubmath/src/*.cpp pubmath/tests/*.cpp
}

step "publish: cx package is reproducible and verified"
make_pubmath 1.0.0
cd pubmath
no_tar "$CX" -q package
sum1="$(sha256 target/package/pubmath-1.0.0.tar.gz)"
touch include/pubmath/pubmath.hpp
"$CX" -q package --no-verify
sum2="$(sha256 target/package/pubmath-1.0.0.tar.gz)"
expect_eq "$sum2" "$sum1"
expect_contains "$(tar -tzf target/package/pubmath-1.0.0.tar.gz)" "pubmath-1.0.0/cx.toml"
expect_contains "$("$CX" package --list)" "include/pubmath/pubmath.hpp"

step "publish: into a static index, then install from it"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    "$CX" -q publish
    [[ -f "$PUBINDEX/archives/pubmath-1.0.0.tar.gz" ]] || fail "the archive was not copied"
    expect_contains "$(cat "$PUBINDEX/pu/bm/pubmath")" 'version = "1.0.0"'
    # The cx-version `cx new` wrote goes into the index entry.
    grep -q "^cx-version = \"$(sed -n 's/^cx-version = "\(.*\)"/\1/p' cx.toml)\"" "$PUBINDEX/pu/bm/pubmath" ||
        fail "the index entry has no cx-version"
    grep -q '^published = "20[0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9:]*Z"$' "$PUBINDEX/pu/bm/pubmath" ||
        fail "the index entry has no publication time"
    if out="$("$CX" publish 2>&1)"; then fail "publishing the same version twice succeeded"; fi
    expect_contains "$out" "already in the registry"
    cd "$WORK"
    "$CX" -q new pubuser --vcs none
    cd pubuser
    printf '#include <pubmath/pubmath.hpp>\n#include <print>\nint main() { std::println("{}", pubmath::version()); }\n' \
        > src/main.cpp
    "$CX" -q add pubmath
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.0.0"
)
cd "$WORK"

step "publish: yank and unyank"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    make_pubmath 1.1.0
    cd pubmath
    "$CX" -q publish --index "$PUBINDEX"
    "$CX" -q yank pubmath@1.1.0 --index "$PUBINDEX"
    expect_contains "$(cat "$PUBINDEX/pu/bm/pubmath")" $'version = "1.1.0"\nyanked = true'
    cd "$WORK/pubuser"
    "$CX" -q update
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.0.0"
    "$CX" -q yank pubmath@1.1.0 --undo
    "$CX" -q update
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.1.0"
)
cd "$WORK"

step "discover: cx search, cx info and cx outdated"
(
    # A copy of the index, so the steps below still see pubmath 1.1.0 as the newest.
    cp -r "$PUBINDEX" "$WORK/discindex"
    export CX_REGISTRY="${FILE_URL}$WORK/discindex"
    expect_contains "$(cat "$WORK/discindex/search.toml")" 'name = "pubmath"'
    expect_eq "$("$CX" search pubm 2>/dev/null)" 'pubmath = "1.1.0"  # Math for tests'
    cd "$WORK"
    "$CX" -q new discuser --vcs none
    cd discuser
    "$CX" -q add pubmath@^1
    for v in 1.2.0 2.0.0; do
        (cd "$WORK" && make_pubmath "$v" && cd pubmath && "$CX" -q publish --index "$WORK/discindex" --no-verify)
    done
    lock="$(cat cx.lock)"
    expect_contains "$("$CX" outdated 2>/dev/null)" "pubmath   1.1.0    1.2.0        2.0.0    normal"
    expect_eq "$(cat cx.lock)" "$lock" # outdated never writes cx.lock
    expect_contains "$("$CX" outdated --message-format json)" \
        '"name":"pubmath","kind":"normal","locked":"1.1.0","compatible":"1.2.0","latest":"2.0.0"'
    expect_eq "$("$CX" search pubm 2>/dev/null)" 'pubmath = "2.0.0"  # Math for tests'
    out="$("$CX" info pubmath 2>/dev/null)"
    expect_contains "$out" "pubmath 2.0.0"
    expect_contains "$out" "license:     MIT"
    expect_contains "$out" "  1.1.0"
    expect_contains "$("$CX" info pubmath@^1 2>/dev/null)" "pubmath 1.2.0"
    expect_contains "$("$CX" info pubmath --message-format json)" '"name":"pubmath","version":"2.0.0"'
    "$CX" -q update
    expect_contains "$("$CX" outdated 2>/dev/null)" "pubmath   1.2.0    1.2.0        2.0.0    normal"
    # A registry without search.toml says so; `cx index search` writes it.
    rm "$WORK/discindex/search.toml"
    out="$("$CX" search pubm 2>&1)" && fail "searching an index without search.toml succeeded"
    expect_contains "$out" "doesn't support search"
    "$CX" -q index search "$WORK/discindex"
    expect_eq "$("$CX" search pubm 2>/dev/null)" 'pubmath = "2.0.0"  # Math for tests'
)
cd "$WORK"

# --- build caches -------------------------------------------------------------------

step "caches: a compiler launcher from build.compiler-cache"
cd "$WORK"
"$CX" -q new launched --vcs none
cd launched
printf '#!/bin/sh\necho x >> "%s"\nexec "$@"\n' "$WORK/launcher.count" > "$WORK/launcher.sh"
chmod +x "$WORK/launcher.sh"
if [[ -z "$WINDOWS" ]]; then
    CX_COMPILER_CACHE="$WORK/launcher.sh" "$CX" -q build 2>/dev/null
    [[ -s "$WORK/launcher.count" ]] || fail "the compiler launcher was not used"
    if out="$(CX_COMPILER_CACHE=no-such-cache "$CX" build 2>&1)"; then fail "a missing compiler cache was accepted"; fi
    expect_contains "$out" "build.compiler-cache"
fi
cd "$WORK"

step "caches: a dependency built once is reused from the artifact cache"
(
    # CMake's artifact cache first (its message); the Ninja backend's below.
    export CX_REGISTRY="${FILE_URL}$PUBINDEX" CX_ARTIFACT_CACHE=1 CX_HOME="$WORK/artifact-home" CX_BUILD_BACKEND=cmake
    unset CC CXX
    "$CX" -q new --lib pubcalc --vcs none
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "x"\nlicense = "MIT"/' pubcalc/cx.toml
    (cd pubcalc && "$CX" -q publish --no-verify)
    for app in cache-one cache-two; do
        "$CX" -q new "$app" --vcs none
        (
            cd "$app"
            "$CX" -q add pubcalc
            # <cstdio>: with CC and CXX unset this is the system's compiler, which may
            # predate <print> (Ubuntu 24.04's g++ is GCC 13).
            printf '#include <pubcalc/pubcalc.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", pubcalc::add(2, 3)); }\n' \
                > src/main.cpp
        )
    done
    cd cache-one
    out="$("$CX" -v run 2>&1)" || fail "cache-one failed: $out"
    expect_contains "$out" "pubcalc.cpp"
    [[ -n "$(ls "$CX_HOME/artifacts")" ]] || fail "no artifact was stored"
    cd ../cache-two
    out="$("$CX" -v run 2>&1)" || fail "cache-two failed: $out"
    expect_contains "$out" "cx: pubcalc comes from the artifact cache"
    [[ "$out" != *pubcalc.cpp* ]] || fail "a cached dependency was compiled again"
    expect_contains "$out" $'\n5'
    # Another profile is another artifact.
    out="$("$CX" -v build --release 2>&1)"
    [[ "$out" != *"from the artifact cache"* ]] || fail "the release build used the debug artifact"
    # Without the setting, everything is built from source.
    "$CX" -q clean
    out="$(CX_ARTIFACT_CACHE=0 "$CX" -v build 2>&1)"
    expect_contains "$out" "pubcalc.cpp"
    # The Ninja backend keys entries itself: built once, then reused by the other project.
    if command -v ninja >/dev/null && [[ -z "$WINDOWS" ]]; then
        out="$(CX_BUILD_BACKEND=ninja "$CX" -v run 2>&1)" || fail "cache-two failed with the Ninja backend: $out"
        expect_contains "$out" "pubcalc.cpp"
        expect_contains "$out" "Storing pubcalc in the artifact cache"
        cd ../cache-one
        out="$(CX_BUILD_BACKEND=ninja "$CX" -v run 2>&1)" || fail "cache-one failed with the Ninja backend: $out"
        expect_contains "$out" "\`pubcalc\` comes from the artifact cache"
        [[ "$out" != *pubcalc.cpp* ]] || fail "the Ninja backend compiled a cached dependency again"
        expect_contains "$out" $'\n5'
    fi
)
cd "$WORK"

# --- supply-chain security -------------------------------------------------------

step "security: a signed index installs, and tampering is detected"
cp -r "$PUBINDEX" "$WORK/signedindex"
# (Keys and tokens without the CR of Windows' line ends, here and below.)
"$CX" -q index keygen --out "$WORK/index.key" | tr -d '\r' > "$WORK/index.pub"
pubkey="$(cat "$WORK/index.pub")"
expect_contains "$pubkey" "ed25519:"
"$CX" -q index sign --key "$WORK/index.key" "$WORK/signedindex"
# A key file named without a directory goes into the current one.
(cd "$WORK" && rm -f bare.key && "$CX" -q index keygen --out bare.key > /dev/null) || fail "keygen --out bare.key failed"
[[ -f "$WORK/bare.key" ]] || fail "keygen --out bare.key wrote no file" && rm -f "$WORK/bare.key"
[[ -f "$WORK/signedindex/pu/bm/pubmath.sig" && -f "$WORK/signedindex/config.toml.sig" ]] || fail "index files were not signed"
(
    unset CX_REGISTRY
    "$CX" -q new signedapp --vcs none
    cd signedapp
    mkdir -p .cx
    printf '[registries.default]\nindex = "%s%s"\nkeys = ["%s"]\n' "$FILE_URL" "$WORK/signedindex" "$pubkey" > .cx/config.toml
    printf '#include <pubmath/pubmath.hpp>\n#include <print>\nint main() { std::println("{}", pubmath::version()); }\n' \
        > src/main.cpp
    "$CX" -q add pubmath@^1
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.1.0"
    # Changing an index file without signing it again is refused.
    printf '\n# tampered\n' >> "$WORK/signedindex/pu/bm/pubmath"
    if out="$("$CX" update 2>&1)"; then fail "a tampered index file was accepted"; fi
    expect_contains "$out" "doesn't match any trusted key"
    # A missing signature too.
    mv "$WORK/signedindex/pu/bm/pubmath.sig" "$WORK/pubmath.sig"
    if out="$("$CX" update 2>&1)"; then fail "an unsigned index file was accepted"; fi
    expect_contains "$out" "has no signature"
    "$CX" -q index sign --key "$WORK/index.key" "$WORK/signedindex"
    "$CX" -q update
    # Publishing into the signed index signs what it changes.
    cd "$WORK"
    make_pubmath 1.4.0
    cd pubmath
    CX_REGISTRY="${FILE_URL}$WORK/signedindex" "$CX" -q publish --index "$WORK/signedindex" --sign-key "$WORK/index.key"
    cd "$WORK/signedapp"
    "$CX" -q update
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.4.0"
    # An untrusted key is refused.
    other="$("$CX" -q index keygen --out "$WORK/other.key" | tr -d '\r')"
    printf '[registries.default]\nindex = "%s%s"\nkeys = ["%s"]\n' "$FILE_URL" "$WORK/signedindex" "$other" > .cx/config.toml
    if out="$("$CX" update 2>&1)"; then fail "an index signed with an untrusted key was accepted"; fi
    expect_contains "$out" "doesn't match any trusted key"
)
cd "$WORK"

step "security: repaired entries, and old copies of a signed index"
REVINDEX="$WORK/revindex"
mkdir -p "$WORK/revsrc/revlib-1.0.0/include/revlib" "$REVINDEX/archives" "$REVINDEX/re/vl"
printf '[package]\nname = "revlib"\nversion = "1.0.0"\n' > "$WORK/revsrc/revlib-1.0.0/cx.toml"
printf '#pragma once\ninline int revision() { return 1; }\n' > "$WORK/revsrc/revlib-1.0.0/include/revlib/revlib.hpp"
tar -czf "$REVINDEX/archives/revlib-1.0.0.tar.gz" -C "$WORK/revsrc" revlib-1.0.0
printf 'dl = "archives/{name}-{version}.tar.gz"\n' > "$REVINDEX/config.toml"
printf '[[version]]\nversion = "1.0.0"\nbuild = "cx"\nchecksum = "sha256:%s"\npublished = "2026-01-01T00:00:00Z"\n' \
    "$(sha256 "$REVINDEX/archives/revlib-1.0.0.tar.gz")" > "$REVINDEX/re/vl/revlib"
REVKEY="$("$CX" -q index keygen --out "$WORK/rev.key" | tr -d '\r')"
"$CX" -q index sign --key "$WORK/rev.key" --valid-for 14d "$REVINDEX"
grep -q '^expires = "' "$REVINDEX/files.toml" || fail "--valid-for wrote no expiry"
grep -q '^"re/vl/revlib" = "sha256:' "$REVINDEX/files.toml" || fail "the signed list lacks a package"
cp -R "$REVINDEX" "$WORK/revindex-old"
start_server "$REVINDEX"
(
    unset CX_REGISTRY
    export CX_HOME="$WORK/rev-home"
    cd "$WORK"
    "$CX" -q new revapp --vcs none
    cd revapp
    mkdir -p .cx
    printf '[registries.default]\nindex = "http://127.0.0.1:%s"\nkeys = ["%s"]\nsigned-list = true\n' "$PORT" "$REVKEY" \
        > .cx/config.toml
    printf '#include <revlib/revlib.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", revision()); }\n' > src/main.cpp
    "$CX" -q add revlib@^1
    expect_eq "$("$CX" -q run 2>/dev/null)" "1"
    cp cx.lock "$WORK/rev-first.lock"

    # The entry is repaired: a second revision with an overlay, and the first stays as it was.
    before="$(cat "$REVINDEX/re/vl/revlib")"
    "$CX" -q index revise revlib@1.0.0 --index "$REVINDEX"
    [[ "$(cat "$REVINDEX/re/vl/revlib")" == "$before"* ]] || fail "cx index revise changed the published entry"
    overlay="$REVINDEX/overlays/revlib/1.0.0~2/include/revlib/revlib.hpp"
    mkdir -p "$(dirname "$overlay")"
    printf '#pragma once\ninline int revision() { return 2; }\n' > "$overlay"
    printf '\n[version.overlay]\n"include/revlib/revlib.hpp" = "sha256:%s"\n' "$(sha256 "$overlay")" >> "$REVINDEX/re/vl/revlib"
    "$CX" -q index sign --key "$WORK/rev.key" "$REVINDEX"
    grep -q '^expires = "' "$REVINDEX/files.toml" || fail "signing again dropped the expiry"

    # What is locked stays, also on a machine that has nothing yet; `cx update` takes the repair.
    expect_eq "$("$CX" -q run --locked 2>/dev/null)" "1"
    rm -rf "$CX_HOME/registry"
    expect_eq "$("$CX" -q run --locked 2>/dev/null)" "1"
    out="$("$CX" update 2>&1)" || fail "cx update failed: $out"
    expect_contains "$out" "Updating revlib v1.0.0 -> v1.0.0 (revision 2)"
    expect_eq "$("$CX" -q run 2>/dev/null)" "2"
    expect_contains "$(cat cx.lock)" $'version = "1.0.0"\nrevision = 2'
    expect_contains "$("$CX" info revlib 2>/dev/null)" "revision:"
    "$CX" -q verify || fail "cx verify refused a repaired entry"
    # Both sit in the cache next to each other.
    cp cx.lock "$WORK/rev-second.lock" && cp "$WORK/rev-first.lock" cx.lock
    expect_eq "$("$CX" -q run --locked --offline 2>/dev/null)" "1"
    cp "$WORK/rev-second.lock" cx.lock
    expect_eq "$("$CX" -q run --locked --offline 2>/dev/null)" "2"
    "$CX" -q vendor >/dev/null 2>&1 || fail "cx vendor failed"
    out="$(CX_VENDOR=vendor CX_HOME="$WORK/rev-empty" "$CX" -q run --locked --offline 2>/dev/null)" || fail "the vendored build failed"
    expect_eq "$out" "2"
    rm -rf vendor

    # A server that goes back to its old files, all of them signed correctly.
    cp -R "$REVINDEX" "$WORK/revindex-new"
    sleep 1.1 # the test server compares times in seconds
    rm -rf "${REVINDEX:?}"/* && cp -R "$WORK/revindex-old/." "$REVINDEX"
    out="$("$CX" update 2>&1)" || fail "cx has the current files, but refused them: $out"
    expect_contains "$out" "sent an old list of its files"
    cmp -s cx.lock "$WORK/rev-second.lock" || fail "an old copy of the index changed cx.lock"
    rm -rf "$CX_HOME"/registry/*/index # but cx still knows the newest list it saw
    if out="$("$CX" update 2>&1)"; then fail "an old copy of the index was accepted: $out"; fi
    expect_contains "$out" "isn't the one its signed list"
    # Only one file is old.
    rm -rf "${REVINDEX:?}"/* && cp -R "$WORK/revindex-new/." "$REVINDEX"
    "$CX" -q update || fail "the current index was refused"
    cp "$WORK/revindex-old/re/vl/revlib" "$WORK/revindex-old/re/vl/revlib.sig" "$REVINDEX/re/vl/"
    rm -rf "$CX_HOME/registry"
    if out="$("$CX" update 2>&1)"; then fail "an old copy of a package file was accepted"; fi
    expect_contains "$out" "isn't the one its signed list"
    # Programs are installed with the same checks.
    if out="$("$CX" install revlib 2>&1)"; then fail "cx install took an old copy"; fi
    expect_contains "$out" "isn't the one its signed list"

    # Others publish while cx reads the list: its signature is an older list's for a few requests. One that
    # never fits is refused.
    rm -rf "${REVINDEX:?}"/* && cp -R "$WORK/revindex-new/." "$REVINDEX"
    mkdir "$REVINDEX/stale-signatures"
    for n in 1 2 3; do cp "$WORK/revindex-old/files.toml.sig" "$REVINDEX/stale-signatures/$n"; done
    rm -rf "$CX_HOME/registry"
    out="$("$CX" update 2>&1)" || fail "an index that was being published was refused: $out"
    [[ -z "$(ls "$REVINDEX/stale-signatures")" ]] || fail "the outdated signatures weren't used"
    cp "$WORK/revindex-old/files.toml.sig" "$REVINDEX/files.toml.sig"
    rm -rf "$CX_HOME/registry"
    if out="$("$CX" update 2>&1)"; then fail "a list with another list's signature was accepted"; fi
    expect_contains "$out" "doesn't match any trusted key"

    # A server that stands still: refused once the list has expired, but what is locked builds anywhere.
    rm -rf "${REVINDEX:?}"/* && cp -R "$WORK/revindex-new/." "$REVINDEX"
    "$CX" -q index sign --key "$WORK/rev.key" --valid-for 1s "$REVINDEX"
    sleep 3
    rm -rf "$CX_HOME/registry"
    if out="$("$CX" update 2>&1)"; then fail "an expired list was accepted"; fi
    expect_contains "$out" "and that expired on"
    rm -rf "$CX_HOME/registry"
    expect_eq "$("$CX" -q run --locked 2>/dev/null)" "2"
    # Without the list, a registry that must have one is refused.
    rm "$REVINDEX/files.toml"
    rm -rf "$CX_HOME/registry"
    if out="$("$CX" update 2>&1)"; then fail "an index without its list was accepted"; fi
    expect_contains "$out" "has no signed list of its files"
)
stop_server
cd "$WORK"

step "security: --locked refuses a package that moved to another registry"
(
    cd "$WORK/pubuser"
    export CX_REGISTRY="${FILE_URL}$WORK/signedindex"
    if out="$("$CX" build --locked 2>&1)"; then fail "--locked accepted a registry switch"; fi
    expect_contains "$out" "is locked from \`registry+${FILE_URL}$PUBINDEX\`"
    expect_contains "$out" "won't switch a package's source"
)

step "security: cx audit reports advisories for locked versions"
mkdir -p "$WORK/advisories/pubmath"
cat > "$WORK/advisories/pubmath/CX-TEST-0001.toml" <<'EOF'
[advisory]
id = "CX-TEST-0001"
package = "pubmath"
title = "pubmath::version() lies"
url = "https://example.invalid/CX-TEST-0001"

[versions]
affected = [">=1.0.0, <1.2.0"]
patched = [">=1.2.0"]
EOF
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    cd "$WORK/pubuser"
    if out="$("$CX" audit --db "$WORK/advisories" 2>&1)"; then fail "cx audit passed with a known vulnerability"; fi
    expect_contains "$out" "vulnerability: pubmath v1.1.0: CX-TEST-0001"
    expect_contains "$out" "patched: >=1.2.0"
    # Informational advisories are warnings unless denied.
    rm "$WORK/advisories/pubmath/CX-TEST-0001.toml"
    printf '[advisory]\nid = "CX-TEST-0002"\npackage = "pubmath"\ntitle = "unmaintained"\ninformational = "unmaintained"\n[versions]\naffected = ["*"]\n' \
        > "$WORK/advisories/pubmath/CX-TEST-0002.toml"
    CX_AUDIT_DB="$WORK/advisories" "$CX" -q audit >/dev/null || fail "a warning failed cx audit"
    if CX_AUDIT_DB="$WORK/advisories" "$CX" -q audit --deny warnings >/dev/null 2>&1; then
        fail "--deny warnings passed"
    fi
)

step "security: cx verify downloads locked packages again"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    cd "$WORK/pubuser"
    out="$("$CX" verify 2>&1)" || fail "cx verify failed: $out"
    expect_contains "$out" "Verified pubmath v1.1.0"
    cp "$PUBINDEX/archives/pubmath-1.1.0.tar.gz" "$WORK/pubmath-archive"
    echo junk >> "$PUBINDEX/archives/pubmath-1.1.0.tar.gz"
    if out="$("$CX" verify 2>&1)"; then fail "cx verify accepted a changed archive"; fi
    cp "$WORK/pubmath-archive" "$PUBINDEX/archives/pubmath-1.1.0.tar.gz"
    expect_contains "$out" "pubmath 1.1.0: the archive is sha256:"
)
cd "$WORK"

step "publish: path dependencies and missing metadata are refused"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    "$CX" -q new --lib haspath --vcs none
    cd haspath
    if out="$("$CX" publish 2>&1)"; then fail "publishing without a license succeeded"; fi
    expect_contains "$out" "needs a description and a license"
    edit 's/^version = "0.1.0"/version = "0.1.0"\ndescription = "x"\nlicense = "MIT"/' cx.toml
    "$CX" -q add mathlib --path ../mathlib
    if out="$("$CX" publish 2>&1)"; then fail "publishing with a path dependency succeeded"; fi
    expect_contains "$out" 'dependency `mathlib` is a path dependency'
    [[ ! -e "$PUBINDEX/ha/sp/haspath" ]] || fail "a refused package reached the index"
)
cd "$WORK"

step "cx-registry: publish through its API, with tokens, a credential provider and a signed index"
APIINDEX="$WORK/apiindex"
"$CX" -q index keygen --out "$WORK/api.key" | tr -d '\r' > "$WORK/api.pub"
"$CX_REGISTRY_BIN" init "$APIINDEX" --signing-key "$WORK/api.key" 2>/dev/null
expect_contains "$(cat "$APIINDEX/config.toml")" 'api = "api"'
[[ -f "$APIINDEX/config.toml.sig" ]] || fail "init did not sign config.toml"
PUBLISH_TOKEN="$("$CX_REGISTRY_BIN" token add "$APIINDEX" --name ci --scope publish 2>/dev/null | tr -d '\r')"
YANK_TOKEN="$("$CX_REGISTRY_BIN" token add "$APIINDEX" --name ops --scope yank 2>/dev/null | tr -d '\r')"
[[ "$(cat "$APIINDEX/.cx-registry/tokens.toml")" != *"$PUBLISH_TOKEN"* ]] || fail "a token was stored in plain text"
expect_contains "$("$CX_REGISTRY_BIN" token list "$APIINDEX")" "ops  scopes=yank"
start_registry "$APIINDEX" --signing-key "$WORK/api.key"
(
    export CX_REGISTRY_CORP="http://127.0.0.1:$REGISTRY_PORT"
    export XDG_CONFIG_HOME="$WORK/api-config"
    mkdir -p "$XDG_CONFIG_HOME/cx"
    printf '%s\n' "$PUBLISH_TOKEN" > "$WORK/publish-token"
    # The token comes from a command (as from a secret manager), and the index must be signed.
    printf '[registries.corp]\nkeys = ["%s"]\ncredential-provider = ["cx:token-from-stdout", "cat", "%s"]\n' \
        "$(cat "$WORK/api.pub")" "$WORK/publish-token" > "$XDG_CONFIG_HOME/cx/config.toml"
    make_pubmath 2.0.0
    cd pubmath
    if out="$(CX_TOKEN_CORP=wrong "$CX" publish --registry corp --no-verify 2>&1)"; then
        fail "publishing with a wrong token succeeded"
    fi
    expect_contains "$out" "HTTP 401"
    out="$("$CX" -v publish --registry corp --no-verify 2>&1)" || fail "API publish failed: $out"
    [[ "$out" != *"$PUBLISH_TOKEN"* ]] || fail "the token appeared in verbose output"
    grep -q "published pubmath 2.0.0" "$WORK/registry.log" || fail "the server did not receive the package"
    [[ -f "$APIINDEX/pu/bm/pubmath.sig" ]] || fail "the server did not sign the index file"
    grep -q '^published = "20' "$APIINDEX/pu/bm/pubmath" || fail "the server did not record the publication time"
    if out="$("$CX" publish --registry corp --no-verify 2>&1)"; then fail "a version was published twice"; fi
    expect_contains "$out" "already in the registry"
    # The publish token can't yank; the yank token can.
    if out="$("$CX" -q yank pubmath@2.0.0 --registry corp 2>&1)"; then fail "the publish token could yank"; fi
    expect_contains "$out" "HTTP 403"
    CX_TOKEN_CORP="$YANK_TOKEN" "$CX" -q yank pubmath@2.0.0 --registry corp
    expect_contains "$(cat "$APIINDEX/pu/bm/pubmath")" "yanked = true"
    CX_TOKEN_CORP="$YANK_TOKEN" "$CX" -q yank pubmath@2.0.0 --registry corp --undo
    cd "$WORK"
    "$CX" -q new apiuser --vcs none
    cd apiuser
    printf '#include <pubmath/pubmath.hpp>\n#include <print>\nint main() { std::println("{}", pubmath::version()); }\n' \
        > src/main.cpp
    "$CX" -q add pubmath --registry corp
    expect_eq "$("$CX" -q run 2>/dev/null)" "2.0.0"
    # Search through the server's API; it keeps a signed search.toml for static mirrors too.
    expect_eq "$("$CX" search pubm --registry corp 2>/dev/null)" \
        'pubmath = { version = "2.0.0", registry = "corp" }  # Math for tests'
    [[ -f "$APIINDEX/search.toml.sig" ]] || fail "the server did not sign search.toml"
    # And the list of all files, which it renews long before it expires.
    grep -q '^expires = "' "$APIINDEX/files.toml" && [[ -f "$APIINDEX/files.toml.sig" ]] || fail "the server signed no list"
    grep -q "^\"pu/bm/pubmath\" = \"sha256:$(sha256 "$APIINDEX/pu/bm/pubmath")\"" "$APIINDEX/files.toml" ||
        fail "the server's list isn't up to date"
    # A locked build with a warm cache makes no requests, so it never runs the credential provider.
    printf '[registries.corp]\nkeys = ["%s"]\ncredential-provider = "%s/no-such-provider"\n' \
        "$(cat "$WORK/api.pub")" "$WORK" > "$XDG_CONFIG_HOME/cx/config.toml"
    "$CX" -q build --locked >/dev/null 2>&1 || fail "a locked build ran the credential provider"
    # A changed index file is refused: its signature no longer matches.
    rm -rf "$CX_HOME/registry"
    echo "# changed" >> "$APIINDEX/pu/bm/pubmath"
    if out="$(CX_TOKEN_CORP=x "$CX" build 2>&1)"; then fail "a tampered signed index was accepted"; fi
    expect_contains "$out" "signature"
)
stop_registry
cd "$WORK"

step "cx-registry: several clients at once, its web pages, download counts and limits"
SVCINDEX="$WORK/svcindex"
"$CX_REGISTRY_BIN" init "$SVCINDEX" --signing-key "$WORK/api.key" 2>/dev/null
ANN_TOKEN="$("$CX_REGISTRY_BIN" user add "$SVCINDEX" ann 2>/dev/null | tr -d '\r')"
start_registry "$SVCINDEX" --signing-key "$WORK/api.key" --quota 100
(
    export CX_REGISTRY="http://127.0.0.1:$REGISTRY_PORT" CX_TOKEN="$ANN_TOKEN"
    export XDG_CONFIG_HOME="$WORK/svc-config"
    mkdir -p "$XDG_CONFIG_HOME/cx" "$WORK/svc" && cd "$WORK/svc"
    printf '[net]\nretries = 0\n\n[registries.default]\nindex = "%s"\nkeys = ["%s"]\n' "$CX_REGISTRY" "$(cat "$WORK/api.pub")" \
        > "$XDG_CONFIG_HOME/cx/config.toml"
    for n in 1 2 3 4; do
        mkdir -p "svc$n/include/svc$n"
        printf '[package]\nname = "svc%s"\nversion = "1.0.0"\ndescription = "Service %s"\nlicense = "MIT"\n' $n $n \
            > "svc$n/cx.toml"
        echo "inline int svc$n() { return $n; }" > "svc$n/include/svc$n/svc$n.hpp"
        echo "# Read me $n" > "svc$n/README.md"
    done
    pids=()
    for n in 1 2 3 4; do
        (cd "svc$n" && CX_HOME="$WORK/svc/home$n" "$CX" publish --no-verify > "../publish$n.log" 2>&1) &
        pids+=($!)
    done
    # The administrator's commands wait for the server, and it for them.
    "$CX_REGISTRY_BIN" user add "$SVCINDEX" ben >/dev/null 2>&1 || fail "user add failed next to a running server"
    for i in "${!pids[@]}"; do
        wait "${pids[$i]}" || fail "publishing at the same time failed: $(cat "publish$((i + 1)).log")"
    done
    # Every index file and the search list are complete and signed.
    for n in 1 2 3 4; do
        expect_contains "$("$CX" info "svc$n" 2>&1)" "Service $n"
    done
    expect_eq "$(grep -c '^\[\[package\]\]' "$SVCINDEX/search.toml")" "4"
    expect_eq "$(grep -c '^action = "publish"' "$SVCINDEX/.cx-registry/log.toml")" "4"
    # A build downloads an archive; the pages show it, the README and the sources.
    "$CX" -q new svcuser --vcs none && cd svcuser
    "$CX" -q add svc1 >/dev/null 2>&1 && "$CX" -q build >/dev/null 2>&1 || fail "building with svc1 failed"
    fetch() { "$PYTHON" -c 'import sys, urllib.request as r; print(r.urlopen(sys.argv[1]).read().decode())' "$CX_REGISTRY$1"; }
    expect_contains "$(fetch /)" "svc4"
    page="$(fetch /packages/svc1)"
    expect_contains "$page" $'<h3>Downloads</h3>\n<p>1</p>'
    expect_contains "$page" "# Read me 1"
    expect_contains "$(fetch /source/svc1/1.0.0/include/svc1/svc1.hpp)" "inline int svc1() { return 1; }"
    expect_contains "$(cat "$SVCINDEX/.cx-registry/downloads.toml")" '"1.0.0" = 1'
)
stop_registry
start_registry "$SVCINDEX" --signing-key "$WORK/api.key" --max-uploads-per-hour 4
(
    cd "$WORK/svc/svc1"
    edit 's/1\.0\.0/1.1.0/' cx.toml
    edit "s|^index = .*|index = \"http://127.0.0.1:$REGISTRY_PORT\"|" "$WORK/svc-config/cx/config.toml"
    if out="$(XDG_CONFIG_HOME="$WORK/svc-config" CX_REGISTRY="http://127.0.0.1:$REGISTRY_PORT" CX_TOKEN="$ANN_TOKEN" \
        "$CX" publish --no-verify 2>&1)"; then
        fail "a fifth upload within the hour was accepted"
    fi
    expect_contains "$out" "may send 4 uploads per hour"
)
stop_registry
cd "$WORK"

step "cx-registry: its files in an object store, accounts through GitHub, and a worker that checks what is published"
: > "$WORK/server.log" # as in start_server
"$PYTHON" -u -I "$FIXTURES_DIR/registry-service/services.py" "$WORK/objects" > "$WORK/server.log" 2>&1 &
SERVER_PID=$!
for _ in $(seq 300); do
    SERVICES="$(sed -n 's/^port \([0-9]*\).*/\1/p' "$WORK/server.log" | tr -d '\r')"
    [[ -z "$SERVICES" ]] || break
    sleep 0.1
done
[[ -n "$SERVICES" ]] || fail "the fake services did not start: $(cat "$WORK/server.log")"
SERVICES="http://127.0.0.1:$SERVICES"
CLOUDINDEX="$WORK/cloudindex"
"$CX_REGISTRY_BIN" init "$CLOUDINDEX" --signing-key "$WORK/api.key" 2>/dev/null
WORKER_TOKEN="$("$CX_REGISTRY_BIN" token add "$CLOUDINDEX" --name worker --scope check 2>/dev/null | tr -d '\r')"
# GitHub sends browsers back to the registry's own address, so config.toml must have it.
cloud_port="$("$PYTHON" -I -c 'import socket
s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])' | tr -d '\r')"
printf 'client-id = "app"\nmin-account-age = "30d"\nurl = "%s"\napi = "%s"\n' "$SERVICES" "$SERVICES" \
    > "$CLOUDINDEX/.cx-registry/github.toml"
cloud_registry() { # [ARGS...]: serves the index from the bucket
    AWS_ACCESS_KEY_ID=test-key AWS_SECRET_ACCESS_KEY="${SECRET:-test-secret}" AWS_REGION=test-1 \
        CX_GITHUB_CLIENT_SECRET=app-secret "$CX_REGISTRY_BIN" serve "$CLOUDINDEX" --listen "127.0.0.1:$cloud_port" \
        --signing-key "$WORK/api.key" --storage s3://packages/index --s3-endpoint "$SERVICES" "$@"
}
if out="$(cloud_registry 2>&1)"; then fail "accounts without a public address were accepted"; fi
expect_contains "$out" "signing in with GitHub needs the registry's address"
edit "s|^api = .*|api = \"http://127.0.0.1:$cloud_port/api\"|" "$CLOUDINDEX/config.toml"
"$CX" -q index sign --key "$WORK/api.key" "$CLOUDINDEX/config.toml"
if out="$(SECRET=wrong cloud_registry 2>&1)"; then fail "the object store took a wrong signature"; fi
expect_contains "$out" "HTTP 403: bad signature"
# cloud_registry's function would be the background job, so stop_registry could not stop the server.
start_cloud() {
    : > "$WORK/registry.log" # as in start_server
    AWS_ACCESS_KEY_ID=test-key AWS_SECRET_ACCESS_KEY=test-secret AWS_REGION=test-1 CX_GITHUB_CLIENT_SECRET=app-secret \
        "$CX_REGISTRY_BIN" serve "$CLOUDINDEX" --listen "127.0.0.1:$cloud_port" --signing-key "$WORK/api.key" \
        --storage s3://packages/index --s3-endpoint "$SERVICES" > "$WORK/registry.log" 2>&1 &
    REGISTRY_PID=$!
    for _ in $(seq 300); do
        if grep -q "Listening on" "$WORK/registry.log"; then return 0; fi
        kill -0 "$REGISTRY_PID" 2>/dev/null || break
        sleep 0.1
    done
    fail "cx-registry did not start: $(cat "$WORK/registry.log")"
}
start_cloud
(
    export CX_REGISTRY="http://127.0.0.1:$cloud_port" XDG_CONFIG_HOME="$WORK/cloud-config"
    mkdir -p "$XDG_CONFIG_HOME/cx" "$WORK/cloud" && cd "$WORK/cloud"
    printf '[registries.default]\nindex = "%s"\nkeys = ["%s"]\n' "$CX_REGISTRY" "$(cat "$WORK/api.pub")" \
        > "$XDG_CONFIG_HOME/cx/config.toml"
    ann="$("$PYTHON" -I "$FIXTURES_DIR/registry-service/sign_in.py" "$CX_REGISTRY" | tr -d '\r')"
    [[ -n "$ann" ]] || fail "signing in gave no token"
    expect_contains "$(cat "$CLOUDINDEX/.cx-registry/users.toml")" "ann-b"
    # The token from the website publishes, also into the scope that was claimed there.
    for name in good acme/wrong; do
        dir="${name#*/}"
        mkdir -p "$dir/include/$dir"
        printf '[package]\nname = "%s"\nversion = "1.0.0"\ndescription = "d"\nlicense = "MIT"\n' "$name" > "$dir/cx.toml"
        echo "inline int $dir() { return 1; }" > "$dir/include/$dir/$dir.hpp"
    done
    echo '#error this package never compiled' >> wrong/include/wrong/wrong.hpp
    for dir in good wrong; do
        (cd "$dir" && CX_TOKEN="$ann" "$CX" publish --no-verify --no-semver-check > ../publish.log 2>&1) ||
            fail "publishing with the website's token failed: $(cat publish.log)"
    done
    # The files are in the bucket, and only the server's own ones in the directory.
    [[ -f "$WORK/objects/packages/index/go/od/good.sig" ]] || fail "the index is not in the object store"
    [[ -f "$WORK/objects/packages/index/config.toml.sig" ]] || fail "config.toml was not copied"
    [[ ! -e "$CLOUDINDEX/go" && ! -e "$WORK/objects/packages/index/.cx-registry" ]] || fail "files in the wrong place"
    # The worker builds both, and says so; then there is nothing left to do.
    if out="$(CX_TOKEN="$ann" "$CX" index check --pending 2>&1)"; then fail "a user's token could record checks"; fi
    expect_contains "$out" "scope \`check\`"
    out="$(CX_TOKEN="$WORKER_TOKEN" "$CX" index check --pending --profile debug 2>&1)" || fail "the worker failed: $out"
    expect_contains "$out" "good v1.0.0 builds on"
    expect_contains "$out" "acme/wrong v1.0.0 fails on"
    expect_contains "$out" "2 versions checked"
    expect_contains "$(CX_TOKEN="$WORKER_TOKEN" "$CX" index check --pending 2>&1)" "0 versions checked"
    expect_eq "$(grep -c '^ok = ' "$WORK/objects/packages/index/checks.toml")" "2"
    [[ -f "$WORK/objects/packages/index/checks.toml.sig" ]] || fail "checks.toml is not signed"
)
# After a restart, everything comes back from the bucket.
stop_registry
start_cloud
(
    export CX_REGISTRY="http://127.0.0.1:$cloud_port" XDG_CONFIG_HOME="$WORK/cloud-config" CX_HOME="$WORK/cloud/home"
    cd "$WORK/cloud"
    "$CX" -q new clouduser --vcs none && cd clouduser
    "$CX" -q add good 2>/dev/null
    printf '#include <good/good.hpp>\nint main() { return good() - 1; }\n' > src/main.cpp
    "$CX" -q run >/dev/null 2>&1 || fail "building with a package from the object store failed"
    expect_contains "$("$CX" search wrong 2>/dev/null)" "acme/wrong"
    # The registry built into cx (debug builds take it from a variable) needs no configuration, and is signed.
    unset CX_REGISTRY
    export XDG_CONFIG_HOME="$WORK/cloud/no-config" CX_TEST_DEFAULT_REGISTRY="http://127.0.0.1:$cloud_port $(cat "$WORK/api.pub")"
    if "$CX" search good 2>&1 | grep "no registry" >/dev/null; then
        echo "(skipped: a release build of cx ignores CX_TEST_DEFAULT_REGISTRY)"
        exit 0
    fi
    expect_contains "$("$CX" search good 2>/dev/null)" 'good = "1.0.0"'
    "$CX" -q index keygen --out "$WORK/cloud/other.key" > "$WORK/cloud/other.pub"
    if out="$(CX_HOME="$WORK/cloud/home2" CX_TEST_DEFAULT_REGISTRY="http://127.0.0.1:$cloud_port $(cat "$WORK/cloud/other.pub")" \
        "$CX" search good 2>&1)"; then
        fail "the built-in registry was used without its signature"
    fi
    expect_contains "$out" "signature"
    # A configured default registry wins, and has nothing to do with the built-in key.
    expect_contains "$(CX_REGISTRY="${FILE_URL}$WORK/apiindex-plain" "$CX" search good 2>&1 || true)" "apiindex-plain"
)
stop_registry
stop_server
cd "$WORK"

step "trusted publishing: a CI identity token instead of a stored token"
# The identity token is a fixture signed with a test key (tests/fixtures/trusted-publishing/), for
# octo-org/mylib's release.yml in environment `release`, audience cx-registry.test. cx-registry
# checks RS256 with mbedTLS, which cx doesn't link on Windows.
if [[ -z "$WINDOWS" ]]; then
    FIXTURES="$FIXTURES_DIR/trusted-publishing"
    TPINDEX="$WORK/tpindex"
    "$CX_REGISTRY_BIN" init "$TPINDEX" 2>/dev/null
    if out="$("$CX_REGISTRY_BIN" trust add "$TPINDEX" mylib --github octo-org/mylib --workflow release.yml 2>&1)"; then
        fail "trust add without an audience succeeded"
    fi
    expect_contains "$out" "--audience"
    "$CX_REGISTRY_BIN" trust add "$TPINDEX" mylib --github octo-org/mylib --workflow release.yml \
        --environment release --audience cx-registry.test --jwks "$FIXTURES/jwks.json" 2>/dev/null
    expect_contains "$("$CX_REGISTRY_BIN" trust list "$TPINDEX")" "mylib  octo-org/mylib release.yml environment=release"
    mkdir -p "$WORK/oidc" && cp "$FIXTURES/oidc.json" "$WORK/oidc/token"
    start_registry "$TPINDEX"
    CX_TEST_TOKEN=ci-request-token start_server "$WORK/oidc"
    (
        export CX_REGISTRY_TP="http://127.0.0.1:$REGISTRY_PORT"
        export ACTIONS_ID_TOKEN_REQUEST_URL="http://127.0.0.1:$PORT/token?api-version=2.0"
        export ACTIONS_ID_TOKEN_REQUEST_TOKEN=ci-request-token
        unset CX_TOKEN CX_TOKEN_TP
        for name in mylib other; do
            rm -rf "$WORK/$name" && "$CX" -q new --lib "$name" --vcs none
            edit "s/^version = \"0.1.0\"/version = \"1.0.0\"\ndescription = \"d\"\nlicense = \"MIT\"/" "$WORK/$name/cx.toml"
        done
        # No stored token anywhere: the CI's identity is traded for one.
        out="$(cd "$WORK/mylib" && "$CX" publish --registry tp --no-verify --no-semver-check 2>&1)" ||
            fail "trusted publishing failed: $out"
        expect_contains "$out" "Authorized by trusted publishing"
        expect_contains "$(cat "$TPINDEX/my/li/mylib")" 'version = "1.0.0"'
        expect_contains "$(cat "$TPINDEX/.cx-registry/log.toml")" "github:octo-org/mylib release.yml (environment release)"
        grep -q "AUTH /token?api-version=2.0&audience=127.0.0.1%3A$REGISTRY_PORT Bearer ci-request-token" "$WORK/server.log" ||
            fail "the identity token wasn't requested for the registry: $(cat "$WORK/server.log")"
        [[ "$(ls "$TPINDEX/.cx-registry")" != *token* ]] || fail "the exchanged token was stored"
        # The exchanged token may publish only the packages that trust the identity.
        if out="$(cd "$WORK/other" && "$CX" publish --registry tp --no-verify --no-semver-check 2>&1)"; then
            fail "a package that doesn't trust the identity was published"
        fi
        expect_contains "$out" "may not publish \`other\`"
        # Without a trust entry, cx falls back to the credential providers, which have nothing here.
        "$CX_REGISTRY_BIN" trust remove "$TPINDEX" mylib 2>/dev/null
        edit 's/^version = "1.0.0"$/version = "1.0.1"/' "$WORK/mylib/cx.toml"
        if out="$(cd "$WORK/mylib" && "$CX" publish --registry tp --no-verify --no-semver-check 2>&1)"; then
            fail "publishing without a trust entry succeeded"
        fi
        expect_contains "$out" "trusted publishing: the registry refused the identity token (HTTP 403)"
        expect_contains "$out" "needs a token"
    )
    stop_server
    stop_registry
else
    echo "(skipped: cx-registry on Windows can't check RS256 signatures yet)"
fi
cd "$WORK"

step "credential providers: cx login and cx logout through a helper"
(
    export XDG_CONFIG_HOME="$WORK/helper-config"
    mkdir -p "$XDG_CONFIG_HOME/cx"
    printf '[registry]\nglobal-credential-providers = ["cx:nope"]\n' > "$XDG_CONFIG_HOME/cx/config.toml"
    if out="$("$CX" config list 2>&1)"; then fail "an unknown built-in provider was accepted"; fi
    expect_contains "$out" "unknown built-in credential provider"
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped the helper on Windows: it is a shell script)"
        exit 0
    fi
    # A credential helper that keeps tokens in files, speaking cx's protocol on stdin.
    {
        echo '#!/bin/sh'
        echo "store='$WORK/helper-store'"
        echo 'while IFS="=" read -r key value; do'
        echo '    case "$key" in action) action="$value" ;; registry) registry="$value" ;; token) token="$value" ;; esac'
        echo 'done'
        echo 'case "$action" in'
        echo '    get) if [ -f "$store.$registry" ]; then echo "token=$(cat "$store.$registry")"; fi ;;'
        echo '    store) printf "%s" "$token" > "$store.$registry" ;;'
        echo '    erase) rm "$store.$registry" ;;'
        echo 'esac'
    } > "$WORK/helper.sh"
    chmod +x "$WORK/helper.sh"
    printf '[registry]\nglobal-credential-providers = ["%s"]\n' "$WORK/helper.sh" > "$XDG_CONFIG_HOME/cx/config.toml"
    out="$(echo helper-secret | "$CX" login --registry corp 2>&1)" || fail "login through the helper failed: $out"
    expect_contains "$out" "credential provider"
    expect_eq "$(cat "$WORK/helper-store.corp")" "helper-secret"
    [[ ! -f "$XDG_CONFIG_HOME/cx/credentials.toml" ]] || fail "login wrote credentials.toml instead"
    expect_contains "$("$CX" config list)" "registry.global-credential-providers"
    "$CX" -q logout --registry corp
    [[ ! -f "$WORK/helper-store.corp" ]] || fail "logout did not erase the token"
)
cd "$WORK"

# --- workspaces ------------------------------------------------------------------

step "workspace: members share one lockfile, target/ and registry version"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    mkdir -p "$WORK/ws/apps" && cd "$WORK/ws"
    cat > cx.toml <<'EOF'
[workspace]
members = ["core", "apps/*"]
exclude = ["apps/scratch"]

[workspace.dependencies]
pubmath = "^1.0"
EOF
    "$CX" -q new --lib core --vcs none
    "$CX" -q new apps/cli --vcs none
    "$CX" -q new apps/tool --vcs none
    "$CX" -q new apps/scratch --vcs none
    # The new packages' cx.toml ends with their (empty) [dependencies] section.
    printf 'core = { path = "../../core" }\npubmath = { workspace = true }\n' >> apps/cli/cx.toml
    printf 'pubmath = { workspace = true }\n' >> apps/tool/cx.toml
    printf 'pubmath = "1.0"\n' >> core/cx.toml
    cat > apps/cli/src/main.cpp <<'EOF'
#include <core/core.hpp>
#include <pubmath/pubmath.hpp>
#include <print>
int main() { std::println("cli {} {}", core::add(1, 2), pubmath::version()); }
EOF
    printf '#include <pubmath/pubmath.hpp>\n#include <print>\nint main() { std::println("tool {}", pubmath::version()); }\n' \
        > apps/tool/src/main.cpp
    "$CX" -q build 2>/dev/null
    [[ -f cx.lock && ! -e core/cx.lock && ! -e apps/cli/cx.lock ]] || fail "the workspace does not have one cx.lock"
    [[ "$(grep -c 'name = "pubmath"' cx.lock)" == 1 ]] || fail "pubmath is locked more than once"
    [[ -x target/debug/cli && -x target/debug/tool ]] || fail "the members' binaries are not in the workspace's target/"
    [[ ! -e apps/cli/target ]] || fail "a member got its own target/"
    expect_eq "$("$CX" -q run --bin cli 2>/dev/null)" "cli 3 1.1.0"
    if out="$("$CX" run 2>&1)"; then fail "cx run at the root with several binaries succeeded"; fi
    expect_contains "$out" "available: cli, tool"
    tree="$("$CX" tree)"
    expect_contains "$tree" "workspace"
    expect_contains "$tree" "cli v0.1.0"
    # Inside a member, commands work on that member, with the shared lockfile and target/.
    cd apps/tool
    expect_eq "$("$CX" -q run 2>/dev/null)" "tool 1.1.0"
    [[ ! -e cx.lock && ! -e target ]] || fail "a command in a member wrote its own cx.lock or target/"
    # Windows: started in `c:\...`, as VS Code does. A shell would correct the drive letter, so Python starts cx.
    if [[ -n "$WINDOWS" ]]; then
        for dir in "$WORK/ws" "$WORK/ws/apps/tool"; do
            "$PYTHON" -I -c 'import subprocess, sys
d = sys.argv[2].replace("/", "\\")
sys.exit(subprocess.run([sys.argv[1], "metadata"], cwd=d[0].lower() + d[1:], stdout=subprocess.DEVNULL).returncode)' \
                "$(cygpath -m "$CX")" "$dir" || fail "cx doesn't find the workspace from a lower-case drive letter in $dir"
        done
    fi
    # An excluded package is on its own.
    cd ../scratch
    "$CX" -q build 2>/dev/null
    [[ -f cx.lock && -d target ]] || fail "an excluded package did not get its own cx.lock and target/"
)
cd "$WORK"

step "workspace: cx test at the root runs every member's tests; -p picks one"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    cd "$WORK/ws"
    mkdir -p apps/cli/tests
    echo 'int main() { return 0; }' > apps/cli/tests/cli_ok.cpp
    out="$("$CX" test 2>&1)" || fail "workspace tests failed: $out"
    expect_contains "$out" "core/test_core"
    expect_contains "$out" "cli/cli_ok"
    out="$("$CX" test -p cli 2>&1)" || fail "member tests failed: $out"
    expect_contains "$out" "cli/cli_ok"
    [[ "$out" != *core/test_core* ]] || fail "-p cli ran the tests of core"
    out="$("$CX" version)"
    expect_contains "$out" "core "
    expect_contains "$out" "cli "
    if "$CX" version --short >/dev/null 2>&1; then fail "cx version --short accepted several members"; fi
    expect_eq "$(cd apps/cli && "$CX" version)" "$("$CX" version -p cli)"
)
cd "$WORK"

step "workspace: cx build -p builds only that member and its dependencies"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    cd "$WORK/ws"
    "$CX" -q clean
    "$CX" -q build -p tool 2>/dev/null
    [[ -x target/debug/tool ]] || fail "-p tool did not build tool"
    [[ ! -e target/debug/cli && ! -e "target/debug/$(static_lib core)" ]] || fail "-p tool built other members"
    "$CX" -q build -p cli 2>/dev/null
    [[ -x target/debug/cli && -f "target/debug/$(static_lib core)" ]] || fail "-p cli did not build cli and core"
    if out="$("$CX" build -p nope 2>&1)"; then fail "-p with an unknown member succeeded"; fi
    expect_contains "$out" "is not a member of the workspace (members: cli, core, tool)"
    if out="$("$CX" build --features x 2>&1)"; then fail "--features at the root without -p succeeded"; fi
    expect_contains "$out" "choose the member with \`-p <NAME>\`"
)
cd "$WORK"

step "workspace: a package that members doesn't list is an error"
(
    cd "$WORK/ws"
    "$CX" -q new stray --vcs none
    cd stray
    if out="$("$CX" build 2>&1)"; then fail "building a package missing from members succeeded"; fi
    expect_contains "$out" "doesn't list it"
    expect_contains "$out" '"stray"'
)
cd "$WORK"

step "workspace: publishing a member writes out inherited dependencies"
(
    export CX_REGISTRY="${FILE_URL}$PUBINDEX"
    cd "$WORK/ws/apps/tool"
    edit 's/^version = "0.1.0"/version = "0.1.0"\ndescription = "x"\nlicense = "MIT"/' cx.toml
    "$CX" -q package
    [[ -f "$WORK/ws/target/package/tool-0.1.0.tar.gz" ]] || fail "the member's package is not in the workspace's target/"
    packaged="$(tar -xzOf "$WORK/ws/target/package/tool-0.1.0.tar.gz" tool-0.1.0/cx.toml)"
    expect_contains "$packaged" 'pubmath = { version = "^1.0" }'
    [[ "$packaged" != *"workspace = true"* ]] || fail "the archive still says workspace = true"
)
cd "$WORK"

step "publish: a workspace in dependency order (--workspace and -p)"
(
    mkdir -p "$WORK/wspub/index" && cd "$WORK/wspub"
    printf 'dl = "archives/{name}-{version}.tar.gz"\n' > index/config.toml
    export CX_REGISTRY="${FILE_URL}$WORK/wspub/index"
    mkdir ws && cd ws
    printf '[workspace]\nmembers = ["*"]\nexclude = ["target"]\n' > cx.toml
    # Sorted by name, the members come in the wrong order: app needs lib_http, which needs wscore.
    member() { # NAME DEPENDENCIES
        mkdir -p "$1/include/$1" "$1/src"
        printf '[package]\nname = "%s"\nversion = "1.0.0"\ndescription = "x"\nlicense = "MIT"\ncx-version = "1.0"\n\n[dependencies]\n%b' \
            "$1" "$2" > "$1/cx.toml"
    }
    member wscore ''
    member lib_http 'wscore = "^1.0"\n'
    member app 'lib_http = "^1.0"\n'
    printf '#pragma once\nint wscore_value();\n' > wscore/include/wscore/wscore.hpp
    printf '#include <wscore/wscore.hpp>\nint wscore_value() { return 41; }\n' > wscore/src/wscore.cpp
    printf '#pragma once\nint http_value();\n' > lib_http/include/lib_http/lib_http.hpp
    printf '#include <lib_http/lib_http.hpp>\n#include <wscore/wscore.hpp>\nint http_value() { return wscore_value() + 1; }\n' \
        > lib_http/src/lib_http.cpp
    printf '#include <lib_http/lib_http.hpp>\n#include <print>\nint main() { std::println("{}", http_value()); }\n' \
        > app/src/main.cpp
    # A member that stays private.
    member internal ''
    edit 's/^license = "MIT"/license = "MIT"\npublish = false/' internal/cx.toml
    printf 'int main() {}\n' > internal/src/main.cpp

    if out="$("$CX" publish 2>&1)"; then fail "publishing a virtual workspace without choosing members succeeded"; fi
    expect_contains "$out" "\`-p <NAME>\` or \`--workspace\`"
    if out="$("$CX" publish --workspace -p app 2>&1)"; then fail "--workspace and -p were accepted together"; fi
    expect_contains "$out" "not both"
    if out="$("$CX" publish -p internal 2>&1)"; then fail "a member with publish = false was published"; fi
    expect_contains "$out" "publish = false"
    # A dependency that is in neither the registry nor the run is named before anything is built.
    if out="$("$CX" publish -p app 2>&1)"; then fail "app was published without lib_http"; fi
    expect_contains "$out" "\`app\` depends on the member \`lib_http\` ^1.0, which the registry doesn't have; publish it too"
    [[ "$out" != *Packaging* ]] || fail "app was packaged before its dependencies were checked"

    # A dry run needs no registry: every member is built against the ones before it.
    out="$(env -u CX_REGISTRY "$CX" publish --workspace --dry-run --no-semver-check 2>&1)" || fail "the dry run failed: $out"
    expect_eq "$(printf '%s\n' "$out" | sed -n 's/^ *Verifying \([a-z_]*\) .*/\1/p' | xargs)" "wscore lib_http app"
    expect_contains "$out" "skipping \`internal\`, which has \`publish = false\`"
    [[ ! -e "$WORK/wspub/index/archives" ]] || fail "a dry run published something"

    # One member that doesn't build stops the run before the first upload.
    cp app/src/main.cpp "$WORK/wspub/main.cpp"
    echo 'int broken = no_such_name;' >> app/src/main.cpp
    if out="$("$CX" publish --workspace --no-semver-check 2>&1)"; then fail "a member that doesn't build was published"; fi
    expect_contains "$out" "the package \`app\` v1.0.0 does not build on its own"
    [[ "$out" != *Uploading* && ! -e "$WORK/wspub/index/archives" ]] || fail "something was uploaded before the failure"
    cp "$WORK/wspub/main.cpp" app/src/main.cpp

    # A checkout (--index) holds members the registry itself doesn't have yet: they count too.
    mkdir "$WORK/wspub/checkout" && cp "$WORK/wspub/index/config.toml" "$WORK/wspub/checkout/"
    "$CX" -q publish -p wscore --index "$WORK/wspub/checkout"
    "$CX" -q publish -p lib_http --index "$WORK/wspub/checkout" 2>/dev/null ||
        fail "a member published into the checkout before was not found"
    [[ -f "$WORK/wspub/checkout/archives/lib_http-1.0.0.tar.gz" ]] || fail "lib_http is not in the checkout"

    # -p twice, in any order, then the rest; a version in the registry is skipped.
    out="$("$CX" publish -p lib_http -p wscore 2>&1)" || fail "publishing two members failed: $out"
    expect_eq "$(printf '%s\n' "$out" | sed -n 's/^ *Published \([a-z_]*\) .*/\1/p' | xargs)" "wscore lib_http"
    out="$("$CX" publish --workspace 2>&1)" || fail "publishing the rest failed: $out"
    expect_contains "$out" "skipping \`wscore\` v1.0.0, which is already in the registry"
    expect_eq "$(printf '%s\n' "$out" | sed -n 's/^ *Published \([a-z_]*\) .*/\1/p' | xargs)" "app"
    out="$("$CX" publish --workspace 2>&1)" || fail "repeating a finished publish failed: $out"
    expect_contains "$out" "nothing to publish"
    [[ ! -e "$WORK/wspub/index/in" ]] || fail "the private member reached the index"

    # What was checked before the upload never reached the registry's cache: a user gets the published archives.
    cd "$WORK/wspub"
    "$CX" -q install app --root "$WORK/wspub/root" 2>/dev/null
    expect_eq "$("$WORK/wspub/root/bin/app")" "42"

    # A path dependency on a member is refused, with the line to write.
    cd ws
    edit 's/^version = "1.0.0"/version = "1.1.0"/' lib_http/cx.toml
    edit 's/^wscore = .*/wscore = { path = "..\/wscore" }/' lib_http/cx.toml
    if out="$("$CX" publish --workspace 2>&1)"; then fail "a path dependency on a member was published"; fi
    expect_contains "$out" "write \`wscore = \"^1.0.0\"\` in its cx.toml instead"
    edit 's/^wscore = .*/wscore = "^1.0"/' lib_http/cx.toml

    # cx package takes the same members, in the same order.
    out="$("$CX" package --workspace --no-semver-check 2>&1)" || fail "cx package --workspace failed: $out"
    expect_eq "$(printf '%s\n' "$out" | sed -n 's/^ *Packaging \([a-z_]*\) .*/\1/p' | xargs)" "wscore lib_http app"
    expect_contains "$("$CX" package --list -p app -p wscore)" "app-1.0.0/cx.toml"
)
cd "$WORK"

step "links: two packages that provide the same native library"
(
    unset CX_REGISTRY
    mkdir -p "$WORK/linksws" && cd "$WORK/linksws"
    provider() { # DIR NAME
        mkdir -p "$1/include" "$1/src"
        printf '[package]\nname = "%s"\nversion = "1.0.0"\n\n[lib]\nlinks = "z"\n' "$2" > "$1/cx.toml"
        printf 'int %s_z() { return 1; }\n' "$2" > "$1/src/z.cpp"
    }
    provider zlib zlib
    provider zlib-ng zlib_ng
    mkdir -p app/src tool/src
    printf '[workspace]\nmembers = ["app", "tool"]\nexclude = ["zlib", "zlib-ng"]\n' > cx.toml
    printf '[package]\nname = "app"\n\n[dependencies]\nzlib = { path = "../zlib" }\n' > app/cx.toml
    printf '[package]\nname = "tool"\n\n[dependencies]\nzlib_ng = { path = "../zlib-ng" }\n' > tool/cx.toml
    printf 'int main() {}\n' | tee app/src/main.cpp > tool/src/main.cpp
    if out="$("$CX" build 2>&1)"; then fail "two packages with links = \"z\" were built together"; fi
    expect_contains "$out" "\`z\` may be linked twice: \`zlib\` 1.0.0 from the path"
    expect_contains "$out" "(app -> zlib), and \`zlib_ng\` 1.0.0 from the path"
    expect_contains "$out" "(tool -> zlib_ng)"
    [[ ! -e target/debug/app ]] || fail "something was built before the check"
    # One provider is fine, and a system package can claim a name on its declaration.
    edit 's/^zlib_ng = .*/zlib = { path = "..\/zlib" }/' tool/cx.toml
    "$CX" -q build 2>/dev/null || fail "one package with links = \"z\" did not build"
    printf 'threads = { system = "Threads", links = "z" }\n' >> tool/cx.toml
    if out="$("$CX" build 2>&1)"; then fail "a system package with the same links was accepted"; fi
    expect_contains "$out" "the system package \`Threads\` (tool -> threads)"
    # cx add notices it before anything is built, and leaves the manifest as it was.
    cd app
    before="$(cat cx.toml)"
    edit 's/^threads.*\n//' ../tool/cx.toml
    if out="$("$CX" add zlib_ng --path ../zlib-ng 2>&1)"; then fail "cx add accepted a second provider"; fi
    expect_contains "$out" "\`z\` may be linked twice"
    expect_eq "$(cat cx.toml)" "$before"
)
cd "$WORK"

step "limits: a package past archive.max-* is refused, with the setting to raise"
(
    unset CX_REGISTRY
    mkdir -p "$WORK/limits/index" "$WORK/limits/lib/src" "$WORK/limits/app/src" "$WORK/limits/app/.cx"
    cd "$WORK/limits"
    printf 'dl = "archives/{name}-{version}.tar.gz"\n' > index/config.toml
    printf '[package]\nname = "limited"\nversion = "1.0.0"\ndescription = "d"\nlicense = "MIT"\n' > lib/cx.toml
    printf 'int limited() { return 1; }\n' > lib/src/limited.cpp
    (cd lib && "$CX" -q publish --index ../index --no-verify --no-semver-check 2>/dev/null) || fail "publishing failed"
    printf '[package]\nname = "app"\n\n[dependencies]\nlimited = "^1"\n' > app/cx.toml
    printf 'int limited();\nint main() { return limited() - 1; }\n' > app/src/main.cpp
    printf '[registries]\ndefault = "../index"\n' > app/.cx/config.toml
    cd app
    "$CX" config set archive.max-entries 1 --project 2>/dev/null
    expect_contains "$("$CX" config list 2>/dev/null)" "archive.max-entries = 1"
    if out="$("$CX" build 2>&1)"; then fail "an archive past archive.max-entries was unpacked"; fi
    expect_contains "$out" "more entries than the limit of 1; if you trust it, raise \`archive.max-entries\` in config.toml"
    "$CX" config set archive.max-entries 100 --project 2>/dev/null
    "$CX" -q run 2>/dev/null || fail "the package did not build with a higher limit"
)
cd "$WORK"

step "tools: cx tools list, configured programs, and pinned downloads (offline, local and HTTP mirrors)"
(
    export CX_HOME="$WORK/tools-home"
    cd "$WORK/app"
    out="$("$CX" tools list)"
    cmake_path="$(command -v cmake)"
    [[ -n "$WINDOWS" ]] && cmake_path="$(cygpath -m "$cmake_path")" # C:/..., without .exe
    expect_contains "$(slashes "$out")" "$cmake_path"
    expect_contains "$out" '`tools.cmake` is "system" (set by environment variable `CX_CMAKE`)'
    out="$(CX_CMAKE="$(command -v cmake)" "$CX" tools list)"
    expect_contains "$out" 'set by environment variable `CX_CMAKE`'
    # A configured program must exist, and CMake must be new enough.
    if out="$(CX_CMAKE="$WORK/nonexistent/cmake" "$CX" build 2>&1)"; then fail "a missing configured cmake built"; fi
    expect_contains "$(slashes "$out")" "\`tools.cmake\` is set to \`$WORK/nonexistent/cmake\`"
    if [[ -z "$WINDOWS" ]]; then
        mkdir -p "$WORK/oldcmake"
        printf '#!/bin/sh\necho "cmake version 3.10.2"\n' > "$WORK/oldcmake/cmake"
        chmod +x "$WORK/oldcmake/cmake"
        if out="$(CX_CMAKE="$WORK/oldcmake/cmake" "$CX" build 2>&1)"; then fail "CMake 3.10 was accepted"; fi
        expect_contains "$out" "is CMake 3.10.2, but cx needs 3.25 or newer"
        if out="$(PATH="$WORK/oldcmake:$PATH" "$CX" build 2>&1)"; then fail "CMake 3.10 in PATH was accepted"; fi
        expect_contains "$out" 'set `tools.cmake = "managed"`'
    fi
    # Managed tools are never downloaded offline.
    if out="$(CX_CLANG_FORMAT=managed "$CX" --offline fmt 2>&1)"; then fail "an offline download succeeded"; fi
    expect_contains "$out" "is not downloaded yet and cx is offline"
    expect_contains "$out" "cx tools install clang-format"
    # A mirror directory: the error names the file cx looks for; a wrong file is refused.
    mkdir -p "$WORK/tool-mirror"
    if out="$(CX_TOOLS_MIRROR="$WORK/tool-mirror" "$CX" tools install clang-format 2>&1)"; then
        fail "installing from an empty mirror succeeded"
    fi
    wanted="$(slashes "$out" | sed -n 's/.*could not read `\([^`]*\)`.*/\1/p' | head -1)"
    [[ "$wanted" == "$WORK/tool-mirror/clang-format/"* ]] || fail "unexpected mirror path in: $out"
    mkdir -p "$(dirname "$wanted")"
    echo "not clang-format" > "$wanted"
    if out="$(CX_TOOLS_MIRROR="$WORK/tool-mirror" "$CX" --offline tools install clang-format 2>&1)"; then
        fail "a file with the wrong checksum was installed"
    fi
    expect_contains "$out" "but cx expects sha256:"
    [[ -z "$(ls "$CX_HOME/tools" 2>/dev/null)" ]] || fail "a refused download left files in $CX_HOME/tools"
    # The same over HTTP.
    start_server "$WORK/tool-mirror"
    if out="$(CX_TOOLS_MIRROR="http://127.0.0.1:$PORT" CX_CLANG_FORMAT=managed "$CX" fmt --check 2>&1)"; then
        stop_server
        fail "a file with the wrong checksum was used"
    fi
    stop_server
    expect_contains "$out" "from \`http://127.0.0.1:$PORT/clang-format/"
    expect_contains "$out" "but cx expects sha256:"
    if out="$("$CX" tools install bazel 2>&1)"; then fail "an unknown tool was accepted"; fi
    expect_contains "$out" "unknown tool \`bazel\`"
    # make, autoreconf and vcpkg are only ever found, never downloaded.
    if out="$("$CX" tools install make 2>&1)"; then fail "make was downloaded"; fi
    expect_contains "$out" "cx never downloads make"
)
cd "$WORK"

step "dependencies: private by default; public with \`public = true\` or when public headers include them"
(
    cd "$WORK"
    rm -rf vis && mkdir vis && cd vis
    "$CX" -q new --lib inner --vcs none
    printf '#pragma once\nnamespace inner { inline int value() { return 7; } }\n' > inner/include/inner/inner.hpp
    rm -f inner/src/*.cpp inner/tests/*.cpp
    "$CX" -q new --lib outer --vcs none
    (cd outer && "$CX" -q add inner --path ../inner)
    rm -f outer/src/*.cpp outer/tests/*.cpp
    printf '#include <inner/inner.hpp>\nint outer_value() { return inner::value(); }\n' > outer/src/outer.cpp
    printf '#pragma once\nint outer_value();\n' > outer/include/outer/outer.hpp
    "$CX" -q new app --vcs none
    cd app
    "$CX" -q add outer --path ../outer
    printf '#include <outer/outer.hpp>\n#include <print>\nint main() { std::println("{}", outer_value()); }\n' \
        > src/main.cpp
    expect_eq "$("$CX" -q run 2>/dev/null)" "7"
    # outer uses inner only in its sources, so app doesn't get inner's headers.
    printf '#include <outer/outer.hpp>\n#include <inner/inner.hpp>\nint main() { return inner::value() - 7; }\n' \
        > src/main.cpp
    if "$CX" -q build >/dev/null 2>&1; then fail "a private dependency's headers were visible downstream"; fi
    # Marked public, it gets them.
    (cd ../outer && "$CX" -q add inner --path ../inner --public)
    expect_contains "$(cat ../outer/cx.toml)" "public = true"
    "$CX" -q build >/dev/null 2>&1 || fail "a public dependency's headers were not visible downstream"
    # Unmarked but included by a public header: public, and the package is told to say so.
    (cd ../outer && "$CX" -q add inner --path ../inner)
    printf '#pragma once\n#include <inner/inner.hpp>\nint outer_value();\n' > ../outer/include/outer/outer.hpp
    out="$("$CX" build 2>&1)" || fail "a dependency included by public headers was not public: $out"
    out="$(cd ../outer && "$CX" build 2>&1)" || fail "outer failed to build: $out"
    expect_contains "$out" 'includes `<inner/inner.hpp>` from `inner`'
)
cd "$WORK"

step "dependencies: [target.'cfg(...)'.dependencies] are used only on matching platforms"
(
    cd "$WORK"
    rm -rf plat && mkdir plat && cd plat
    for name in unixonly winonly; do
        "$CX" -q new --lib "$name" --vcs none
        rm -f "$name"/src/*.cpp "$name"/tests/*.cpp
    done
    "$CX" -q new app --vcs none
    cd app
    if [[ -n "$WINDOWS" ]]; then here=winonly; there=unixonly; else here=unixonly; there=winonly; fi
    "$CX" -q add unixonly --path ../unixonly --platform 'cfg(unix)'
    "$CX" -q add winonly --path ../winonly --platform 'cfg(windows)'
    expect_contains "$(cat cx.toml)" '[target."cfg(unix)".dependencies]'
    tree_out="$("$CX" tree)"
    expect_contains "$tree_out" "$here"
    [[ "$tree_out" != *"$there"* ]] || fail "a dependency for another platform is in the tree: $tree_out"
    # The lockfile covers both, whatever the platform.
    expect_contains "$(cat cx.lock)" 'name = "unixonly"'
    expect_contains "$(cat cx.lock)" 'name = "winonly"'
    lock_before="$(cat cx.lock)"
    win_tree="$("$CX" tree --target x86_64-pc-windows-msvc)"
    expect_contains "$win_tree" winonly
    [[ "$win_tree" != *unixonly* ]] || fail "--target did not choose the Windows dependencies"
    expect_eq "$(cat cx.lock)" "$lock_before"
    printf '#include <%s/%s.hpp>\nint main() {}\n' "$here" "$here" > src/main.cpp
    "$CX" -q build >/dev/null 2>&1 || fail "the platform's dependency was not built"
    "$CX" -q remove winonly
    [[ "$(cat cx.toml)" != *winonly* ]] || fail "cx remove left the platform dependency"
    if out="$("$CX" add winonly --path ../winonly --platform 'cfg(nope)' 2>&1)"; then
        fail "an invalid condition was accepted"
    fi
    expect_contains "$out" "unknown condition"
)
cd "$WORK"

step "cache: cx cache info, gc and clean; cx clean --gc; cache.auto-gc"
(
    export CX_HOME="$WORK/gc-home"
    cd "$WORK"
    rm -rf gcapp
    "$CX" -q new gcapp --vcs none
    cd gcapp
    "$CX" -q add greeter --git "${FILE_URL}$WORK/gitdep" --tag v1
    "$CX" -q build >/dev/null 2>&1 || fail "the git dependency did not build"
    expect_contains "$("$CX" cache info)" "git"
    expect_contains "$(cat "$CX_HOME/last-use.toml")" '"git/checkouts/'
    # Entries the project's cx.lock needs survive even a zero age.
    "$CX" -q cache gc --max-age 0s
    [[ -n "$(find "$CX_HOME/git/checkouts" -mindepth 2 -maxdepth 2)" ]] || fail "gc removed a locked checkout"
    # Outside the project, nothing protects them.
    out="$(cd "$WORK" && "$CX" cache gc --max-age 0s --dry-run 2>&1)"
    expect_contains "$out" "Would remove git/checkouts/"
    [[ -n "$(find "$CX_HOME/git/checkouts" -mindepth 2 -maxdepth 2)" ]] || fail "--dry-run removed something"
    (cd "$WORK" && "$CX" -q cache gc --max-age 0s)
    [[ -z "$(find "$CX_HOME/git/checkouts" -mindepth 2 -maxdepth 2)" ]] || fail "gc kept an unlocked checkout"
    "$CX" -q build >/dev/null 2>&1 || fail "the build did not fill the cache again"
    # cx clean --gc removes the directories of profiles that no longer exist.
    printf '\n[profile.tmp]\ninherits = "debug"\n' >> cx.toml
    "$CX" -q build --profile tmp >/dev/null 2>&1
    [[ -d target/tmp ]] || fail "the tmp profile was not built"
    edit 's/^\[profile.tmp\]$//; s/^inherits = "debug"$//' cx.toml
    "$CX" -q clean --gc
    [[ ! -d target/tmp && -d target/debug ]] || fail "cx clean --gc removed the wrong directories"
    # cache.auto-gc: after a successful command, at most once a day.
    mkdir -p "$CX_HOME/artifacts/stale-key"
    touch -t 202001010000 "$CX_HOME/artifacts/stale-key" "$CX_HOME/artifacts"
    CX_CACHE_AUTO_GC=30d "$CX" -q tree >/dev/null
    [[ ! -d "$CX_HOME/artifacts/stale-key" ]] || fail "cache.auto-gc did not remove a stale entry"
    [[ -f "$CX_HOME/.last-gc" ]] || fail "cache.auto-gc left no stamp"
    "$CX" -q cache clean
    # (The empty lock files in git/locks/ stay: another cx may be waiting for one.)
    [[ -z "$(find "$CX_HOME/git/db" "$CX_HOME/git/checkouts" -mindepth 1 -maxdepth 1 2>/dev/null)" ]] ||
        fail "cx cache clean kept git entries"
)
cd "$WORK"

step "builds of one project wait for each other, but not for themselves or for cx run's program"
(
    cd "$WORK"
    rm -rf locked
    "$CX" -q new locked --vcs none
    cd locked
    mkdir -p tests
    for i in 1 2 3; do
        printf 'int f%s() { return 0; }\n' "$i" > "src/f$i.cpp"
        printf 'int main() { return 0; }\n' > "tests/t$i.cpp"
    done
    "$CX" -q lock
    for round in 1 2 3; do
        rm -rf target
        pids=()
        "$CX" -q build 2> build.log & pids+=($!)
        "$CX" -q build --tests 2> tests.log & pids+=($!)
        "$CX" -q check --all-targets 2> check.log & pids+=($!)
        for pid in "${pids[@]}"; do
            wait "$pid" || fail "round $round: one of three builds at once failed: $(cat build.log tests.log check.log)"
        done
    done
    if command -v flock >/dev/null; then
        for command in build check; do
            flock target/cx/build.lock sleep 2 &
            sleep 0.5
            out="$("$CX" $command 2>&1)" || fail "cx $command failed after waiting: $out"
            expect_contains "$out" "Blocking waiting for another build in"
            wait
        done
        # A program that cx run started doesn't hold the lock, and its own cx takes it.
        printf '#include <cstdlib>\nint main() { return std::system("flock -n target/cx/build.lock true") != 0 || (std::getenv("CX_BUILD_LOCK") && *std::getenv("CX_BUILD_LOCK")); }\n' > src/main.cpp
        "$CX" -q run || fail "cx run's program runs with the build lock"
    fi
    # cx started by a build of the same project, which would wait for itself.
    if command -v flock >/dev/null && command -v timeout >/dev/null; then
        lock="$PWD/target/cx/build.lock"
        flock "$lock" timeout 60 env CX_BUILD_LOCK="$lock" "$CX" -q build || fail "cx inside a build waits for that build"
    fi
)
cd "$WORK"

step "cx check: syntax-only, incremental, with the same diagnostics as a build"
(
    cd "$WORK"
    rm -rf checkme
    "$CX" -q new checkme --vcs none
    cd checkme
    printf 'int helper();\nint main() { return helper(); }\n' > src/main.cpp # declared, never defined
    out="$("$CX" check 2>&1)" || fail "cx check failed on code that only fails to link: $out"
    expect_contains "$out" "checked 1 file (0 up to date)"
    [[ ! -e target/debug/checkme ]] || fail "cx check linked a binary"
    # MSVC has no depfiles, so cx checks its files every time.
    [[ -n "$WINDOWS" ]] || expect_contains "$("$CX" check 2>&1)" "(1 up to date)"
    printf 'int main() { int unused = 1; return undefined_thing; }\n' > src/main.cpp
    if out="$("$CX" check 2>&1)"; then fail "cx check passed broken code"; fi
    expect_contains "$out" "undefined_thing"
    expect_contains "$out" "1 of 1 file failed to compile"
    json_out="$("$CX" check --message-format json 2>/dev/null)" || true
    expect_contains "$json_out" '"reason":"compiler-message"'
    expect_contains "$json_out" '"success":false'
    printf 'int main() {}\n' > src/main.cpp
    mkdir -p tests
    printf 'int broken( {\n' > tests/broken.cpp
    "$CX" -q check 2>/dev/null || fail "cx check looked at tests without --all-targets"
    if "$CX" -q check --all-targets >/dev/null 2>&1; then fail "--all-targets did not check the tests"; fi
)
cd "$WORK"

step "cx check, cx expand and cx asm: modules and import std in a cold build tree, both backends"
(
    cd "$WORK"
    if ! command -v ninja >/dev/null || [[ -n "$WINDOWS" ]]; then
        echo "(skipped: needs Ninja, on Linux or macOS)"
        exit 0
    fi
    for example in 11-modules 28-import-std; do
        for compiler in g++ clang++; do
            command -v "$compiler" >/dev/null || continue
            export CXX="$compiler"
            [[ "$compiler" == g++ ]] && export CC=gcc || export CC=clang
            rm -rf coldmods && cp -R "$EXAMPLES/$example" coldmods
            for backend in cmake ninja; do
                # Whether this compiler can build the example with this backend at all: CMake needs
                # `clang-scan-deps` for Clang, which the Ninja backend doesn't.
                rm -rf coldmods/target
                if ! (cd coldmods && CX_BUILD_BACKEND=$backend "$CX" -q build >/dev/null 2>&1); then
                    echo "(skipped $example with $compiler and the $backend backend: it can't build it)"
                    continue
                fi
                rm -rf coldmods/target
                out="$(cd coldmods && CX_BUILD_BACKEND=$backend "$CX" check --all-targets 2>&1)" ||
                    fail "$backend, $compiler: cx check of $example failed: $out"
                [[ "$out" != *"warning"* ]] || fail "$backend, $compiler: cx check of $example warned: $out"
                [[ ! -e coldmods/target/debug/modules && ! -e coldmods/target/debug/triangles ]] ||
                    fail "$backend, $compiler: cx check linked a binary"
                (cd coldmods && CX_BUILD_BACKEND=$backend "$CX" expand src/main.cpp >/dev/null 2>&1) ||
                    fail "$backend, $compiler: cx expand of $example failed"
                (cd coldmods && CX_BUILD_BACKEND=$backend "$CX" asm src/main.cpp >/dev/null 2>&1) ||
                    fail "$backend, $compiler: cx asm of $example failed"
            done
        done
    done
    # GCC under the CMake backend reads the cached std module through cx's module mapper...
    if [[ -f "$(find "$CX_HOME/std-modules" -name std.gcm 2>/dev/null | head -1)" ]]; then
        export CXX=g++ CC=gcc
        rm -rf coldmods && cp -R "$EXAMPLES/28-import-std" coldmods && rm -rf coldmods/target
        out="$(cd coldmods && CX_BUILD_BACKEND=cmake "$CX" run -- 3 4 5 2>&1)" || fail "the mapped std module failed: $out"
        grep -q "__gcc-mapper" coldmods/target/debug/build/compile_commands.json || fail "GCC doesn't use cx's module mapper"
        [[ "$out" != *"cx_std.dir"* ]] || fail "GCC compiled the std module in the build tree: $out"
        # ...except in a directory with a space, which GCC can't pass to a mapper: CMake builds the module there.
        rm -rf "cold mods" && mv coldmods "cold mods" && rm -rf "cold mods/target"
        out="$(cd "cold mods" && CX_BUILD_BACKEND=cmake "$CX" run -- 3 4 5 2>&1)" || fail "import std in a path with a space failed: $out"
        expect_contains "$out" "cx_std.dir"
    fi
)
cd "$WORK"

step "resolution: versions that need a newer language standard are avoided"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    for spec in 1.0.0:17 2.0.0:23; do
        version="${spec%%:*}"
        standard="${spec##*:}"
        dir="$WORK/src/stdpick-$version"
        mkdir -p "$dir/include/stdpick"
        printf '[package]\nname = "stdpick"\nversion = "%s"\nstandard = %s\n' "$version" "$standard" > "$dir/cx.toml"
        printf 'inline const char* stdpick() { return "%s"; }\n' "$version" > "$dir/include/stdpick/stdpick.hpp"
        publish stdpick "$version" cx "$dir"
        edit "s/^(version = \"$version\")\$/\$1\nlanguage = \"c++\"\nstandard = $standard/" "$INDEX/$(index_file stdpick)"
    done
    cd "$WORK"
    rm -rf oldstd
    "$CX" -q new oldstd --vcs none
    cd oldstd
    edit 's/^standard = 23$/standard = 17/' cx.toml
    printf '#include <stdpick/stdpick.hpp>\n#include <cstdio>\nint main() { std::puts(stdpick()); }\n' > src/main.cpp
    "$CX" -q add stdpick@'>=1'
    expect_contains "$(cat cx.lock)" 'version = "1.0.0"'
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.0.0"
    # Only a version that's too new: fallback takes it, and says so.
    out="$("$CX" add stdpick@^2 2>&1)" || fail "fallback refused the only version: $out"
    expect_contains "$out" '`stdpick` 2.0.0 needs C++23, but this package uses C++17'
    # deny never picks it, and the failure report says why.
    printf '\n[resolver]\nincompatible-standards = "deny"\n' >> cx.toml
    rm cx.lock
    if out="$("$CX" build 2>&1)"; then fail "deny picked a version that needs C++23"; fi
    expect_contains "$out" "need a newer standard than C++17"
    # allow ignores standards.
    edit 's/"deny"/"allow"/' cx.toml
    out="$("$CX" build 2>&1)" || fail "allow refused: $out"
    [[ "$out" != *"needs C++23"* ]] || fail "allow still warned"
    # What counts is what the public headers need: with an interface-standard, deny takes 2.0.0.
    edit 's/"allow"/"deny"/' cx.toml
    edit 's/^standard = 23$/standard = 23\ninterface-standard = 17/' "$INDEX/$(index_file stdpick)"
    rm cx.lock
    out="$("$CX" lock 2>&1)" || fail "deny refused a version whose headers need C++17: $out"
    expect_contains "$(cat cx.lock)" 'version = "2.0.0"'
)
cd "$WORK"

step "minimum cx version: newer manifests stop, newer index versions are avoided"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    cd "$WORK"
    rm -rf future cxuser
    "$CX" -q new future --vcs none
    grep -q '^cx-version = "' future/cx.toml || fail "cx new didn't write cx-version"
    edit 's/^cx-version = .*/cx-version = "99.0"\nfuture-key = 1/' future/cx.toml
    if out="$(cd future && "$CX" build 2>&1)"; then fail "a manifest for cx 99 built"; fi
    expect_contains "$out" '`future` needs cx 99.0 or newer (this is cx '
    [[ "$out" != *"unused manifest key"* ]] || fail "unknown keys were reported for a newer cx's manifest"
    rm -rf future
    for spec in 1.0.0:1.0 2.0.0:99.0; do
        version="${spec%%:*}"
        dir="$WORK/src/cxpick-$version"
        mkdir -p "$dir/include/cxpick"
        printf '[package]\nname = "cxpick"\nversion = "%s"\n' "$version" > "$dir/cx.toml"
        printf 'inline const char* cxpick() { return "%s"; }\n' "$version" > "$dir/include/cxpick/cxpick.hpp"
        publish cxpick "$version" cx "$dir"
        edit "s/^(version = \"$version\")\$/\$1\ncx-version = \"${spec##*:}\"/" "$INDEX/$(index_file cxpick)"
    done
    "$CX" -q new cxuser --vcs none
    cd cxuser
    printf '#include <cxpick/cxpick.hpp>\n#include <cstdio>\nint main() { std::puts(cxpick()); }\n' > src/main.cpp
    "$CX" -q add cxpick@'>=1'
    expect_contains "$(cat cx.lock)" 'version = "1.0.0"'
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.0.0"
    # deny never picks it, and the failure report says why.
    edit 's/^cxpick = .*/cxpick = ">=2"/' cx.toml
    printf '\n[resolver]\nincompatible-cx-versions = "deny"\n' >> cx.toml
    rm cx.lock
    if out="$("$CX" build 2>&1)"; then fail "deny picked a version that needs cx 99"; fi
    expect_contains "$out" "versions of \`cxpick\` that need a newer cx than"
)
cd "$WORK"

step "artifact store: compiled dependencies shared through a directory or HTTP"
(
    export CX_ARTIFACT_CACHE=1
    cd "$WORK"
    rm -rf storelib storeapp astore
    mkdir astore
    "$CX" -q new --lib storelib --vcs none
    printf '#pragma once\nint storelib_value();\n' > storelib/include/storelib/storelib.hpp
    printf '#include <storelib/storelib.hpp>\nint storelib_value() { return 41; }\n' > storelib/src/storelib.cpp
    printf 'int main() {}\n' > storelib/tests/storelib.cpp
    git -C storelib init -q -b main
    git -C storelib add -A
    git -C storelib commit -qm v1
    git -C storelib tag v1
    "$CX" -q new storeapp --vcs none
    cd storeapp
    "$CX" -q add storelib --git "${FILE_URL}$WORK/storelib" --tag v1
    printf '#include <storelib/storelib.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", storelib_value() + 1); }\n' \
        > src/main.cpp
    # A writer (CI) uploads what it compiles.
    out="$(CX_HOME="$WORK/store-home1" CX_ARTIFACT_STORE="$WORK/astore" CX_ARTIFACT_STORE_WRITE=1 "$CX" build 2>&1)" ||
        fail "the writer's build failed: $out"
    expect_contains "$out" "Uploaded storelib-"
    ls "$WORK"/astore/storelib-*.tar.gz >/dev/null || fail "nothing was stored"
    # A reader downloads it over HTTP instead of compiling it.
    start_server "$WORK/astore"
    "$CX" -q clean
    out="$(CX_HOME="$WORK/store-home2" CX_ARTIFACT_STORE="http://127.0.0.1:$PORT" "$CX" -v build 2>&1)" ||
        fail "the reader's build failed: $out"
    stop_server
    expect_contains "$out" "Downloaded storelib-"
    # (Looks for the source: MSVC's linker may name the object, whose program database isn't in the entry.)
    if printf '%s\n' "$out" | grep -qE 'src/storelib\.cpp("|[[:space:]]|$)'; then
        fail "the reader compiled the dependency anyway: $out"
    fi
    expect_eq "$(./target/debug/storeapp)" "42"
    # A store that can't be reached is a warning, then a local build.
    "$CX" -q clean
    out="$(CX_HOME="$WORK/store-home3" CX_ARTIFACT_STORE="http://127.0.0.1:$PORT" "$CX" build 2>&1)" ||
        fail "an unreachable store failed the build: $out"
    expect_contains "$out" "can't be reached"
    # A changed entry is refused and the dependency is built locally.
    for f in "$WORK"/astore/storelib-*.tar.gz; do printf 'junk' >> "$f"; done
    "$CX" -q clean
    out="$(CX_HOME="$WORK/store-home4" CX_ARTIFACT_STORE="$WORK/astore" "$CX" build 2>&1)" ||
        fail "a bad entry failed the build: $out"
    expect_contains "$out" "was refused"
    expect_eq "$(./target/debug/storeapp)" "42"
)
cd "$WORK"

step "managed compilers: download, --offline and --locked, checksums, cx toolchain"
# A fake LLVM release: a .tar.xz whose clang and clang++ run the system compilers,
# served over HTTP, with cx's pinned table replaced through CX_TEST_COMPILERS (which
# only debug builds of cx read).
(
    cd "$WORK"
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped: the fake release's compilers are shell scripts)"
        exit 0
    fi
    real_cc="$(command -v "${CC:-cc}")"
    real_cxx="$(command -v "${CXX:-c++}")"
    unset CC CXX
    rm -rf fake-llvm compilers-served && mkdir -p fake-llvm/LLVM-99.1.0/bin compilers-served
    printf '#!/bin/sh\nexec "%s" "$@"\n' "$real_cc" > fake-llvm/LLVM-99.1.0/bin/clang
    printf '#!/bin/sh\nexec "%s" "$@"\n' "$real_cxx" > fake-llvm/LLVM-99.1.0/bin/clang++
    printf '#!/bin/sh\necho unused\n' > fake-llvm/LLVM-99.1.0/bin/opt
    chmod +x fake-llvm/LLVM-99.1.0/bin/*
    "$PYTHON" -I -c 'import sys, tarfile
with tarfile.open(sys.argv[2], "w:xz") as t: t.add(sys.argv[1], arcname="LLVM-99.1.0")' \
        fake-llvm/LLVM-99.1.0 compilers-served/LLVM-99.1.0.tar.xz
    start_server "$WORK/compilers-served"
    sum="$(sha256 compilers-served/LLVM-99.1.0.tar.xz)"
    printf '[[release]]\nfamily = "clang"\nversion = "99.1.0"\nurl = "http://127.0.0.1:%s/LLVM-99.1.0.tar.xz"\nsha256 = "%s"\n' \
        "$PORT" "$sum" > compilers.toml
    export CX_TEST_COMPILERS="$WORK/compilers.toml"
    export CX_HOME="$WORK/compilers-home"
    if ! "$CX" toolchain list 2>/dev/null | grep "99.1.0" >/dev/null; then
        stop_server
        echo "(skipped: a release build of cx ignores CX_TEST_COMPILERS)"
        exit 0
    fi
    rm -rf mcapp && "$CX" -q new mcapp --vcs none && cd mcapp
    printf '#include <cstdio>\nint main() { std::puts("managed"); }\n' > src/main.cpp
    printf '\n[toolchain]\ncompiler = "clang@99"\n' >> cx.toml
    # --offline and --locked never download a compiler.
    if out="$("$CX" build --offline 2>&1)"; then fail "--offline downloaded a compiler"; fi
    expect_contains "$out" "cx is offline"
    expect_contains "$out" "cx toolchain install clang@99.1.0"
    if out="$("$CX" build --locked 2>&1)"; then fail "--locked downloaded a compiler"; fi
    expect_contains "$out" "never downloads a compiler"
    # A checksum that doesn't match: nothing is installed.
    printf '[[release]]\nfamily = "clang"\nversion = "99.1.0"\nurl = "http://127.0.0.1:%s/LLVM-99.1.0.tar.xz"\nsha256 = "%s"\n' \
        "$PORT" "$(printf '0%.0s' $(seq 64))" > "$WORK/bad-compilers.toml"
    if out="$(CX_TEST_COMPILERS="$WORK/bad-compilers.toml" "$CX" build 2>&1)"; then fail "a bad checksum was accepted"; fi
    expect_contains "$out" "but cx expects sha256:000"
    [[ ! -e "$CX_HOME/toolchains/clang-99.1.0-"* ]] || fail "a release with a bad checksum was installed"
    # The first build downloads, unpacks and uses it.
    out="$("$CX" build 2>&1)" || fail "the build with a managed compiler failed: $out"
    expect_contains "$out" "Downloading clang v99.1.0"
    expect_contains "$out" "Installed clang v99.1.0"
    expect_eq "$(./target/debug/mcapp)" "managed"
    grep -q "toolchains/clang-99.1.0-.*/bin/clang++" "$(build_tree target/debug)/compile_commands.json" ||
        fail "the build does not use the managed clang++"
    # Only what a compiler needs is unpacked.
    [[ ! -e "$CX_HOME"/toolchains/clang-99.1.0-*/bin/opt ]] || fail "bin/opt was unpacked"
    # Installed: offline and locked builds work, and no download happens again.
    stop_server
    "$CX" -q clean
    out="$("$CX" build --offline --locked 2>&1)" || fail "an offline build with the compiler installed failed: $out"
    [[ "$out" != *"Downloading"* ]] || fail "the compiler was downloaded again"
    out="$("$CX" tools list 2>/dev/null | sed -n 1p)"
    expect_contains "$out" "99.1.0"
    expect_contains "$out" "managed by cx"
    expect_contains "$("$CX" toolchain list 2>/dev/null)" "(used by this project)"
    expect_contains "$("$CX" cache info 2>&1)" "toolchains"
    # The configuration wins over cx.toml, and CXX over both.
    mkdir -p .cx && printf '[toolchain]\ncompiler = "system"\n' > .cx/config.toml
    out="$("$CX" tools list 2>/dev/null | sed -n 1p)"
    expect_contains "$out" "CMake's default"
    rm .cx/config.toml
    out="$(CXX="$real_cxx" "$CX" tools list 2>/dev/null | sed -n 1p)"
    expect_contains "$out" 'from `CXX`'
    # Unknown families and versions say what there is.
    printf '[package]\nname = "mcapp"\nversion = "0.1.0"\n[toolchain]\ncompiler = "clang@98"\n' > cx.toml
    if out="$("$CX" build 2>&1)"; then fail "clang@98 was accepted"; fi
    expect_contains "$out" "cx can download Clang 99.1.0"
    "$CX" toolchain remove clang@99 2>&1 | grep "Removed clang v99.1.0" >/dev/null || fail "cx toolchain remove failed"
    expect_contains "$("$CX" toolchain list 2>/dev/null)" "cx toolchain install clang@99.1.0"
)
cd "$WORK"

step "managed GCC: signed releases, a musl cross compiler, and static programs"
# Fake releases built by "the cx project": a GCC and an x86_64-linux-musl cross GCC whose programs
# run the system's GCC, signed with a test key that CX_TEST_COMPILERS trusts.
(
    cd "$WORK"
    if [[ -n "$WINDOWS" ]] || [[ "$(uname -s)-$(uname -m)" != "Linux-x86_64" ]] || ! command -v gcc >/dev/null; then
        echo "(skipped: the fake releases wrap the system GCC on Linux x86-64)"
        exit 0
    fi
    unset CC CXX
    rm -rf fake-gcc gcc-served && mkdir gcc-served
    # fake_gcc [TARGET]: an archive as toolchains/build.sh names it, whose programs run the system's GCC.
    fake_gcc() {
        local name="gcc-99.2.0-${1:+$1-}linux-x86_64" program
        mkdir -p "fake-gcc/$name/bin"
        for program in gcc g++; do
            printf '#!/bin/sh\nexec "%s" "$@"\n' "$(command -v "$program")" > "fake-gcc/$name/bin/${1:+$1-}$program"
        done
        chmod +x "fake-gcc/$name/bin"/*
        "$PYTHON" -I -c 'import sys, tarfile
with tarfile.open(f"gcc-served/{sys.argv[1]}.tar.xz", "w:xz") as t: t.add(f"fake-gcc/{sys.argv[1]}", arcname=sys.argv[1])' \
            "$name"
    }
    real_gcc="$(command -v gcc)"
    fake_gcc && fake_gcc x86_64-linux-musl && fake_gcc arm-none-eabi
    "$CX" -q index keygen --out "$WORK/toolchain.key" > "$WORK/toolchain.pub"
    # The project's own release tool describes and signs them.
    "$PYTHON" "$EXAMPLES/../toolchains/release.py" table gcc-served --url "$WORK/gcc-served" \
        --sign "$WORK/toolchain.key" --cx "$CX" > /dev/null
    { printf 'keys = ["%s"]\n' "$(cat "$WORK/toolchain.pub")"; cat gcc-served/toolchains.toml; } > gcc-compilers.toml
    # What it pins is the table it wrote.
    cp "$EXAMPLES/../src/cx/buildsys/toolchain_pins.hpp" pins.hpp
    "$PYTHON" "$EXAMPLES/../toolchains/release.py" pin gcc-served/toolchains.toml pins.hpp > /dev/null
    expect_contains "$(cat pins.hpp)" "std::array<ProjectPin, 3> kProjectPins{{"
    expect_contains "$(cat pins.hpp)" "$(sha256 gcc-served/gcc-99.2.0-linux-x86_64.tar.xz)"
    has_interpreter() { # <ELF program>: whether it has a PT_INTERP header, i.e. is linked dynamically
        "$PYTHON" -I -c 'import struct, sys
d = open(sys.argv[1], "rb").read()
phoff, = struct.unpack_from("<Q", d, 0x20)
phentsize, phnum = struct.unpack_from("<HH", d, 0x36)
sys.exit(0 if any(struct.unpack_from("<I", d, phoff + i * phentsize)[0] == 3 for i in range(phnum)) else 1)' "$1"
    }
    export CX_TEST_COMPILERS="$WORK/gcc-compilers.toml"
    export CX_HOME="$WORK/gcc-home"
    if ! "$CX" toolchain list 2>/dev/null | grep "99.2.0" >/dev/null; then
        echo "(skipped: a release build of cx ignores CX_TEST_COMPILERS)"
        exit 0
    fi
    rm -rf gccapp && "$CX" -q new gccapp --vcs none && cd gccapp
    # <cstdio>, not the template's <print>: the fake release runs the system's GCC, which may
    # predate <print> (Ubuntu 24.04's is GCC 13).
    printf '#include <cstdio>\nint main() { std::puts("Hello, world!"); }\n' > src/main.cpp
    printf '\n[toolchain]\ncompiler = "gcc@99"\n' >> cx.toml
    # A signature that doesn't match: nothing is installed.
    "$PYTHON" -I -c 'import re, sys
text = open(sys.argv[1]).read()
other = re.findall("signature = .*", text)[0]
print(re.sub("signature = .*", lambda _: other, text))' "$WORK/gcc-compilers.toml" > "$WORK/bad-gcc.toml"
    if out="$(CX_TEST_COMPILERS="$WORK/bad-gcc.toml" "$CX" build 2>&1)"; then fail "a bad signature was accepted"; fi
    expect_contains "$out" "doesn't match cx's toolchain keys"
    [[ ! -e "$CX_HOME/toolchains/gcc-99.2.0-linux-x86_64" ]] || fail "a release with a bad signature was installed"
    out="$("$CX" run 2>&1)" || fail "the build with a managed GCC failed: $out"
    expect_contains "$out" "Installed gcc v99.2.0"
    expect_contains "$out" "Hello, world!"
    # The musl target downloads its cross compiler and links statically by default.
    out="$("$CX" build --target x86_64-linux-musl 2>&1)" || fail "the musl build failed: $out"
    expect_contains "$out" "Installed gcc v99.2.0 (x86_64-linux-musl)"
    if "$real_gcc" -static -x c - -o "$WORK/static-probe" <<<'int main(void) { return 0; }' 2>/dev/null; then
        if has_interpreter target/x86_64-linux-musl/debug/gccapp; then
            fail "the musl program isn't static"
        fi
        expect_eq "$(./target/x86_64-linux-musl/debug/gccapp)" "Hello, world!"
    fi
    # `static = false` links dynamically.
    printf '\n[target.x86_64-linux-musl]\nstatic = false\n' >> cx.toml
    "$CX" -q build --target x86_64-linux-musl >/dev/null 2>&1 || fail "the dynamic musl build failed"
    has_interpreter target/x86_64-linux-musl/debug/gccapp || fail "static = false still linked statically"
    expect_contains "$("$CX" toolchain list 2>/dev/null)" "(x86_64-linux-musl)"
    # A bare-metal preset takes the managed cross compiler when there is none in PATH.
    if ! command -v arm-none-eabi-gcc >/dev/null; then
        expect_contains "$("$CX" target list 2>/dev/null)" "thumbv7m-none-eabi"
        [[ ! -e "$CX_HOME/toolchains/gcc-99.2.0-arm-none-eabi-linux-x86_64" ]] || fail "listing targets downloaded one"
        "$CX" -q target add thumbv7m-none-eabi 2>/dev/null
        expect_contains "$(cat .cx/config.toml)" "/toolchains/gcc-99.2.0-arm-none-eabi-linux-x86_64/bin/arm-none-eabi-gcc\""
        rm -r .cx
    fi
    # Without a managed compiler, a managed target says what to set.
    printf '[package]\nname = "gccapp"\nversion = "0.1.0"\n' > cx.toml
    if out="$("$CX" build --target aarch64-linux-musl 2>&1)"; then fail "an unmanaged musl target was accepted"; fi
    expect_contains "$out" 'compiler = "gcc@15"'
)
cd "$WORK"

step "build-dependencies: a generator runs a binary built from a package, for the host when cross-compiling"
(
    cd "$WORK"
    rm -rf gentool genapp
    "$CX" -q new gentool --vcs none
    cat > gentool/src/main.cpp <<'EOF'
#include <cstdio>
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::FILE* f = std::fopen(argv[1], "w");
    if (f == nullptr) return 1;
    std::fputs("#pragma once\nconstexpr int generated_value = 42;\n", f);
    std::fclose(f);
}
EOF
    "$CX" -q new genapp --vcs none
    cd genapp
    "$CX" -q add gentool --path ../gentool --build
    expect_contains "$(cat cx.toml)" "[build-dependencies]"
    printf '\n[[generate]]\ncommand = ["{bin:gentool/gentool}", "{out}/value.hpp"]\noutputs = ["value.hpp"]\n' >> cx.toml
    printf '#include <value.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", generated_value); }\n' \
        > src/main.cpp
    expect_eq "$("$CX" -q run 2>/dev/null)" "42"
    expect_contains "$("$CX" tree)" "[build-dependencies]"
    expect_contains "$(cat cx.lock)" 'name = "gentool"'
    # It's run, never linked (by whichever backend built it).
    if [[ -f target/cx/CMakeLists.txt ]]; then
        if grep -q 'target_link_libraries(cx_genapp_bin.*gentool' target/cx/CMakeLists.txt; then
            fail "a build-dependency was linked"
        fi
    elif [[ -f target/debug/cx-ninja/build.ninja ]]; then
        # Only the inputs count: the tool may be an order-only dependency (after `||`).
        if grep -E '/genapp(\.exe)?: link ' target/debug/cx-ninja/build.ninja | sed 's/||.*//' | grep -q gentool; then
            fail "a build-dependency was linked"
        fi
    else
        fail "no build files were written"
    fi
    # Cross-compiling (here to a "target" that is the host again): the tool is built for the host first.
    printf '\n[target.fake-linux-gnu]\ncc = "cc"\ncxx = "c++"\n' >> cx.toml
    if [[ -z "$WINDOWS" ]]; then
        out="$("$CX" build --target fake-linux-gnu 2>&1)" || fail "the cross build failed: $out"
        expect_contains "$out" "build-dependencies for the host"
        [[ -x target/host/debug/build/cx_tools/gentool/gentool || -x target/host/debug/cx-ninja/cx_tools/gentool/gentool ]] ||
            fail "the host tool was not built"
        expect_eq "$(./target/fake-linux-gnu/debug/genapp)" "42"
    fi
    # Naming a binary the package doesn't have is a clear error.
    edit 's/\{bin:gentool\/gentool\}/{bin:gentool\/nope}/' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "an unknown tool binary was accepted"; fi
    expect_contains "$out" 'has no binary `nope`'
)
cd "$WORK"

step "dependencies built with configure and SCons, and vcpkg ports"
(
    # A hand-written configure script (no Autotools needed) that writes a Makefile.
    mkdir -p "$WORK/foreign/greet"
    cd "$WORK/foreign/greet"
    cat > configure <<'EOF'
#!/bin/sh
prefix=/usr/local
greeting="from configure"
for arg in "$@"; do
    case "$arg" in
        --prefix=*) prefix="${arg#--prefix=}" ;;
        --libdir=*) libdir="${arg#--libdir=}" ;;
        --includedir=*) includedir="${arg#--includedir=}" ;;
        GREETING=*) greeting="${arg#GREETING=}" ;;
    esac
done
libdir="${libdir:-$prefix/lib}"
includedir="${includedir:-$prefix/include}"
{
    printf 'all: libgreet.a\n'
    printf 'libgreet.a: greet.c\n\t$(CC) -c -DGREETING="\\"%s\\"" greet.c -o greet.o\n' "$greeting"
    printf '\t$(AR) rcs libgreet.a greet.o\n'
    printf 'install: all\n\tmkdir -p %s %s\n\tcp libgreet.a %s/\n\tcp greet.h %s/\n' "$libdir" "$includedir" \
        "$libdir" "$includedir"
} > Makefile
EOF
    chmod +x configure
    printf '#pragma once\n#ifdef __cplusplus\nextern "C"\n#endif\nconst char* greet(void);\n' > greet.h
    printf '#include "greet.h"\nconst char* greet(void) { return GREETING; }\n' > greet.c

    # A fake vcpkg: "installs" every port of the manifest as a CMake package with a header.
    mkdir -p "$WORK/foreign/vcpkg-root"
    {
        printf '#!%s\n' "$PYTHON"
        cat <<'EOF'
import json, os, sys
args = dict(a.split("=", 1) for a in sys.argv[2:] if "=" in a)
with open(os.path.join(args["--x-manifest-root"], "vcpkg.json")) as f:
    manifest = json.load(f)
root, triplet = args["--x-install-root"], args["--triplet"]
with open(os.path.join(root, "runs.log"), "a") as f:
    f.write(json.dumps(manifest) + "\n")
include = os.path.join(root, triplet, "include")
for dep in manifest["dependencies"]:
    port = dep if isinstance(dep, str) else dep["name"]
    features = ",".join([] if isinstance(dep, str) else dep.get("features", []))
    os.makedirs(include, exist_ok=True)
    with open(os.path.join(include, port + ".h"), "w") as f:
        f.write('#define VCPKG_TRIPLET "%s"\n#define VCPKG_FEATURES "%s"\n' % (triplet, features))
    share = os.path.join(root, triplet, "share", port)
    os.makedirs(share, exist_ok=True)
    with open(os.path.join(share, port + "-config.cmake"), "w") as f:
        f.write('add_library(%s::%s INTERFACE IMPORTED)\n' % (port, port))
        f.write('set_target_properties(%s::%s PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "%s")\n'
                % (port, port, include.replace("\\", "/")))
EOF
    } > "$WORK/foreign/vcpkg-root/vcpkg"
    chmod +x "$WORK/foreign/vcpkg-root/vcpkg"

    cd "$WORK/foreign"
    "$CX" -q new fapp --vcs none
    cd fapp
    # configure scripts and the fake vcpkg need a POSIX shell and an executable script.
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped the configure and vcpkg dependencies on Windows)"
        exit 0
    fi
    "$CX" -q add greet --path ../greet
    expect_contains "$(cat cx.toml)" 'greet = { path = "../greet" }'
    printf '#include <greet.h>\n#include <print>\nint main() { std::println("{}", greet()); }\n' > src/main.cpp
    expect_eq "$("$CX" -q run 2>/dev/null)" "from configure"
    expect_contains "$("$CX" tree)" "[configure]"
    # `cx check` builds the dependency first: its headers are installed by `make install`.
    "$CX" -q clean
    "$CX" -q check >/dev/null 2>&1 || fail "cx check failed with a configure dependency"
    # A path dependency's changed sources are built again. Wait for the next second first:
    # macOS's make (GNU Make 3.81) compares whole-second timestamps, so a greet.c edited
    # in the second libgreet.a was built in doesn't look newer, and nothing is rebuilt.
    sleep 1
    printf '#include "greet.h"\nconst char* greet(void) { return "edited"; }\n' > ../greet/greet.c
    expect_eq "$("$CX" -q run 2>/dev/null)" "edited"
    # Options go to configure; other options build in a fresh tree.
    printf '#include "greet.h"\nconst char* greet(void) { return GREETING; }\n' > ../greet/greet.c
    edit 's/greet = \{ path = "..\/greet" \}/greet = { path = "..\/greet", options = ["GREETING=configured"] }/' cx.toml
    expect_eq "$("$CX" -q run 2>/dev/null)" "configured"
    # The build system can be named; a missing one is a clear error, and the manifest stays.
    before="$(cat cx.toml)"
    if out="$("$CX" -q add other --path ../greet --build-system scons 2>&1)"; then
        fail "a missing SConstruct was accepted"
    fi
    expect_contains "$out" 'sets `build-system = "scons"`, but'
    expect_eq "$(cat cx.toml)" "$before"

    # vcpkg: the ports are installed once, before configuring, and found with find_package().
    export VCPKG_ROOT="$WORK/foreign/vcpkg-root"
    "$CX" -q add tinyport --vcpkg -F beta,alpha
    expect_contains "$(cat cx.toml)" 'tinyport = { vcpkg = true, features = ["beta", "alpha"] }'
    printf '#include <greet.h>\n#include <tinyport.h>\n#include <print>\n' > src/main.cpp
    printf 'int main() { std::println("{} {} {}", greet(), VCPKG_TRIPLET, VCPKG_FEATURES); }\n' >> src/main.cpp
    out="$("$CX" -q run 2>/dev/null)"
    expect_contains "$out" "configured "
    expect_contains "$out" " alpha,beta"
    expect_contains "$(cat target/cx/vcpkg/*/vcpkg.json)" '{"name":"tinyport","features":["alpha","beta"]}'
    "$CX" -q build --offline >/dev/null 2>&1 || fail "a build with installed vcpkg ports needed the network"
    [[ "$(wc -l < target/vcpkg/*/runs.log)" -eq 1 ]] || fail "vcpkg ran again for the same ports"
    expect_contains "$("$CX" tree)" "tinyport (vcpkg: tinyport)"
    expect_contains "$("$CX" metadata)" '"source":"vcpkg+tinyport"'
    # Another triplet is another install, and a fresh CMake cache.
    expect_eq "$(VCPKG_DEFAULT_TRIPLET=my-triplet "$CX" -q run 2>/dev/null)" "configured my-triplet alpha,beta"
    expect_eq "$("$CX" -q run 2>/dev/null | cut -d' ' -f3)" "alpha,beta"
    # vcpkg ports never enter cx.lock.
    if grep -q tinyport cx.lock; then fail "a vcpkg port is in cx.lock"; fi
    if out="$(VCPKG_ROOT="$WORK/nowhere" CX_VCPKG=system PATH="$(dirname "$(command -v cmake)"):/usr/bin:/bin" \
        "$CX" build 2>&1)"; then
        fail "a missing vcpkg was accepted"
    fi
    expect_contains "$out" "VCPKG_ROOT"
    unset VCPKG_ROOT

    # SCons only where it is installed (the e2e test never downloads it).
    if command -v scons >/dev/null; then
        mkdir -p ../shout/src ../shout/include
        printf 'import os\nenv = Environment(CC=os.environ.get("CC", "cc"))\n' > ../shout/SConstruct
        printf 'env.StaticLibrary("build/shout", ["src/shout.c"], CPPPATH=["include"])\n' >> ../shout/SConstruct
        printf '#pragma once\n#ifdef __cplusplus\nextern "C"\n#endif\nconst char* shout(void);\n' \
            > ../shout/include/shout.h
        printf '#include "shout.h"\nconst char* shout(void) { return "SCONS"; }\n' > ../shout/src/shout.c
        "$CX" -q remove tinyport
        "$CX" -q add shout --path ../shout --lib build/shout
        printf '#include <shout.h>\n#include <print>\nint main() { std::println("{}", shout()); }\n' > src/main.cpp
        expect_eq "$("$CX" -q run 2>/dev/null)" "SCONS"
        expect_contains "$("$CX" tree)" "[scons]"
    else
        echo "(skipped the SCons dependency: scons is not installed)"
    fi
)
cd "$WORK"

step "cx test: filters, fail-fast, timeouts, JUnit, JSON events and --list"
(
    "$CX" -q new testrunner --lib --vcs none
    cd testrunner
    rm tests/*
    echo 'int main() { return 0; }' > tests/pass_one.cpp
    printf '#include <cstdio>\nint main() { std::puts("failing output"); return 1; }\n' > tests/fail_one.cpp
    printf '#include <chrono>\n#include <thread>\nint main() { std::this_thread::sleep_for(std::chrono::seconds(3)); }\n' \
        > tests/sleep_one.cpp
    expect_eq "$("$CX" test --list 2>/dev/null)" "fail_one
pass_one
sleep_one"
    expect_eq "$("$CX" test --list one --test pass_one 2>/dev/null)" "pass_one"
    out="$("$CX" test pass 2>&1)" || fail "cx test pass failed: $out"
    expect_contains "$out" "Finished 1 passed"
    [[ "$out" != *"Start "*": fail_one"* ]] || fail "the filter ran other tests: $out"
    if out="$("$CX" test --exact pass 2>&1)"; then fail "--exact matched a substring"; fi
    expect_contains "$out" "no test matches \`pass\` (tests: fail_one, pass_one, sleep_one)"
    # Fail fast (the default): fail_one runs first and stops the run.
    if out="$("$CX" test 2>&1)"; then fail "cx test succeeded with a failing test"; fi
    expect_contains "$out" "failing output"
    expect_contains "$out" "Finished 0 passed, 1 failed (fail_one), 2 not run"
    # [test] timeout, then --timeout wins over it.
    printf '\n[test]\ntimeout = 1\n' >> cx.toml
    if out="$("$CX" test --no-fail-fast --junit reports/junit.xml 2>&1)"; then fail "cx test succeeded"; fi
    expect_contains "$out" "Finished 1 passed, 1 failed (fail_one), 1 timed out (sleep_one)"
    expect_contains "$(cat reports/junit.xml)" "<testsuite"
    "$CX" test --timeout 20 sleep >/dev/null 2>&1 || fail "--timeout 20 did not override test.timeout = 1"
    json="$("$CX" test --message-format json --test pass_one 2>/dev/null)" || fail "cx test --test pass_one failed"
    expect_contains "$json" '{"reason":"test-started","format_version":1,"name":"pass_one"}'
    expect_contains "$json" '"reason":"test-finished","format_version":1,"name":"pass_one","outcome":"passed"'
    [[ "$json" != *"failing output"* ]] || fail "ctest's output went to stdout with --message-format json"
)
cd "$WORK"

step "cx test: test cases with [test] framework (the cx protocol and a gtest stub)"
(
    "$CX" -q new cases --lib --vcs none
    cd cases
    rm tests/*
    # A home-grown harness that speaks cx's protocol: --cx-list, then one case by name.
    cat > tests/unit.cpp <<'EOF'
#include <cstdio>
#include <cstring>
int main(int argc, char** argv) {
    const char* names[] = {"math: adds", "math: fails [x]", "text; splits"};
    if (argc > 1 && std::strcmp(argv[1], "--cx-list") == 0) {
        for (const char* n : names) {
            std::puts(n);
        }
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "math: fails [x]") == 0) {
        std::puts("case output");
        return 1;
    }
    return argc > 1 ? 0 : 2;
}
EOF
    # Mimics GoogleTest's --gtest_list_tests and --gtest_filter, so no download is needed.
    cat > tests/gt.cpp <<'EOF'
#include <cstdio>
#include <cstring>
int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--gtest_list_tests") == 0) {
        std::puts("Parser.\n  Small\n  DISABLED_Big\nValues/P.\n  Works/0  # GetParam() = 1");
        return 0;
    }
    return argc > 1 && std::strncmp(argv[1], "--gtest_filter=", 15) == 0 ? 0 : 3;
}
EOF
    echo 'int main() { return 0; }' > tests/plain.cpp
    printf '\n[test]\nframework = "cx"\n\n[test.programs.gt]\nframework = "gtest"\n\n[test.programs.plain]\nframework = "none"\n' >> cx.toml
    expect_eq "$("$CX" test --list 2>/dev/null)" "gt/Parser.Small
gt/Values/P.Works/0
unit/math: adds
unit/math: fails [x]
unit/text; splits
plain"
    out="$("$CX" test adds 2>&1)" || fail "cx test adds failed: $out"
    expect_contains "$out" "Finished 1 passed"
    out="$("$CX" test --test gt 2>&1)" || fail "cx test --test gt failed: $out"
    expect_contains "$out" "Finished 2 passed"
    if out="$("$CX" test --no-fail-fast --test unit 2>&1)"; then fail "a failing case passed"; fi
    expect_contains "$out" "case output"
    expect_contains "$out" "Finished 2 passed, 1 failed (unit/math: fails [x])"
    json="$("$CX" test --message-format json --no-fail-fast 2>/dev/null)" && fail "a failing case passed"
    expect_contains "$json" '"name":"unit/math: fails [x]","outcome":"failed"'
    expect_contains "$json" '"name":"unit/text; splits","outcome":"passed"'
    # Plain ctest sees the same cases: they are listed when ctest runs.
    expect_contains "$(ctest --test-dir "$(build_tree target/debug)" -N)" "unit/text; splits"
)
cd "$WORK"

step "cx bench: baselines, comparison, --threshold and bench-result messages"
(
    "$CX" -q new benched --lib --vcs none
    cd benched
    mkdir -p benches
    # Writes a fixed Google Benchmark JSON file: no real framework, so it runs offline.
    cat > benches/parse.cpp <<'EOF'
#include <cstring>
#include <fstream>
#ifndef LARGE
#define LARGE 84000
#endif
int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--benchmark_out=", 16) == 0) {
            std::ofstream(argv[i] + 16)
                << "{\"benchmarks\": ["
                   "{\"name\": \"parse/small\", \"run_type\": \"iteration\", \"real_time\": 1.21, \"time_unit\": \"us\"},"
                   "{\"name\": \"parse/large\", \"run_type\": \"iteration\", \"real_time\": "
                << LARGE << ", \"time_unit\": \"ns\"}]}";
            return 0;
        }
    }
    return 2;
}
EOF
    printf '\n[[bench]]\nname = "parse"\nharness = "google-benchmark"\n' >> cx.toml
    if out="$("$CX" bench --baseline main 2>&1)"; then fail "a missing baseline was accepted"; fi
    expect_contains "$out" "cx bench --save-baseline main"
    out="$("$CX" bench --save-baseline main 2>&1)" || fail "cx bench --save-baseline failed: $out"
    expect_contains "$out" "Saved baseline \`main\`"
    [[ -f target/bench/main/parse.json ]] || fail "the baseline was not stored in target/bench/main/"
    sed -i.bak 's/#define LARGE 84000/#define LARGE 97300/' benches/parse.cpp
    out="$("$CX" bench --baseline main 2>/dev/null)" || fail "cx bench --baseline failed"
    expect_contains "$out" "parse/large  84.0 µs     97.3 µs       +15.8%   slower"
    if out="$("$CX" bench --baseline main --threshold 3% 2>&1)"; then fail "--threshold 3% passed a 15.8% slowdown"; fi
    expect_contains "$out" "1 benchmark got slower than the 3% threshold: parse/large (+15.8%)"
    "$CX" -q bench --baseline main --threshold 20 >/dev/null 2>&1 || fail "--threshold 20 failed a 15.8% slowdown"
    json="$("$CX" bench --baseline main --message-format json 2>/dev/null)" || fail "cx bench json failed"
    expect_contains "$json" '"reason":"bench-result","format_version":1,"bench":"parse","name":"parse/large","nanoseconds":97300'
    expect_contains "$json" '"verdict":"slower"'
)
cd "$WORK"

step "cx test --coverage: GCC and Clang, summary and reports"
(
    cd "$WORK"
    rm -rf covlib
    "$CX" -q new --lib covlib --vcs none
    cd covlib
    printf '#pragma once\nint covered(int x);\nint uncovered();\n' > include/covlib/covlib.hpp
    printf '#include <covlib/covlib.hpp>\nint covered(int x) { return x > 0 ? 1 : 2; }\nint uncovered() { return 3; }\n' \
        > src/covlib.cpp
    rm -f tests/*.cpp
    printf '#include <covlib/covlib.hpp>\nint main() { return covered(1) == 1 ? 0 : 1; }\n' > tests/covlib.cpp
    ran=""
    for compiler in gcc clang; do
        if [[ "$compiler" == gcc ]]; then
            # On macOS, g++ and gcov are Apple Clang and LLVM in disguise: that's the Clang pass's job.
            if ! command -v g++ >/dev/null || ! command -v gcov >/dev/null ||
                g++ --version 2>/dev/null | grep -qi clang; then
                continue
            fi
            export CC=gcc CXX=g++
        else
            if ! command -v clang++ >/dev/null; then continue; fi
            # cx finds Apple Clang's LLVM tools through xcrun, outside PATH.
            if ! { command -v llvm-profdata >/dev/null && command -v llvm-cov >/dev/null; } &&
                ! { [[ "$(uname -s)" == Darwin ]] && xcrun --find llvm-profdata >/dev/null 2>&1 &&
                    xcrun --find llvm-cov >/dev/null 2>&1; }; then
                continue
            fi
            export CC=clang CXX=clang++
        fi
        ran=1
        out="$("$CX" test --coverage 2>&1)" || fail "cx test --coverage ($compiler) failed: $out"
        summary="$(printf '%s\n' "$out" | sed -n '/ Coverage /,$p')"
        expect_contains "$summary" "functions 50.0% (1/2)"
        expect_contains "$summary" "src/covlib.cpp"
        [[ "$summary" != *"tests/"* ]] || fail "the tests were measured ($compiler): $summary"
        "$CX" -q test --coverage --report lcov --output "$WORK/cov.info" >/dev/null 2>&1 ||
            fail "--report lcov ($compiler)"
        expect_contains "$(cat "$WORK/cov.info")" "FNF:2"$'\n'"FNH:1"
        "$CX" -q test --coverage --report cobertura >/dev/null 2>&1 || fail "--report cobertura ($compiler)"
        expect_contains "$(cat target/coverage/cobertura.xml)" 'filename="src/covlib.cpp"'
        "$CX" -q test --coverage --report html >/dev/null 2>&1 || fail "--report html ($compiler)"
        [[ -f target/coverage/report/index.html ]] || fail "no HTML report ($compiler)"
    done
    unset CC CXX
    [[ -n "$ran" ]] || echo "(skipped: neither GCC with gcov nor Clang with llvm-cov is installed)"
    if out="$("$CX" test --report html 2>&1)"; then fail "--report without --coverage was accepted"; fi
    expect_contains "$out" "only apply with \`--coverage\`"
)
cd "$WORK"

step "cx fuzz: libFuzzer finds a crash, and reproduce fails the same way"
(
    cd "$WORK"
    rm -rf fuzzlib
    "$CX" -q new --lib fuzzlib --vcs none
    cd fuzzlib
    mkdir -p fuzz/corpus/crash
    printf 'c' > fuzz/corpus/crash/seed
    printf '%s\n' '#include <cstddef>' '#include <cstdint>' '#include <cstdlib>' \
        'extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {' \
        '    if (size >= 2 && data[0] == '"'c'"' && data[1] == '"'x'"') {' '        std::abort();' '    }' \
        '    return 0;' '}' > fuzz/crash.cpp
    expect_eq "$("$CX" fuzz list 2>/dev/null)" "crash"
    "$CX" -q build >/dev/null 2>&1 || fail "fuzz targets broke a normal build"
    # Linked, not only compiled: Apple Clang accepts -fsanitize=fuzzer-no-link but has no libFuzzer runtime.
    if ! command -v clang++ >/dev/null ||
        ! clang++ -fsanitize=fuzzer,address,undefined fuzz/crash.cpp -o "$WORK/fuzzprobe" >/dev/null 2>&1; then
        echo "(skipped: Clang with libFuzzer is not installed)"
        exit 0
    fi
    export CC=clang CXX=clang++
    if out="$("$CX" fuzz run crash --time 30 2>&1)"; then fail "the fuzzer found nothing: $out"; fi
    expect_contains "$out" "cx fuzz reproduce crash "
    artifact="$(ls target/fuzz/artifacts/crash/crash-* | head -1)"
    [[ -f "$artifact" ]] || fail "no crash was written to target/fuzz/artifacts/crash/"
    [[ ! -e "fuzz/corpus/crash/$(basename "$artifact")" ]] || fail "the crash went into the checked-in corpus"
    if out="$("$CX" fuzz reproduce crash "$artifact" 2>&1)"; then fail "reproduce passed: $out"; fi
    expect_contains "$out" "deadly signal"
    if out="$("$CX" fuzz run --all 2>&1)"; then fail "--all without --time was accepted"; fi
    expect_contains "$out" "needs \`--time SECS\`"
    unset CC CXX
    if command -v g++ >/dev/null; then
        if out="$(CC=gcc CXX=g++ "$CX" fuzz run crash --time 1 2>&1)"; then fail "GCC built a fuzz target"; fi
        expect_contains "$out" "fuzz targets need Clang's libFuzzer"
    fi
)
cd "$WORK"

step "cx sbom: registry, git, path and system dependencies in CycloneDX and SPDX"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    cd "$WORK"
    rm -rf sbomapp sbomgit sbompath
    "$CX" -q new --lib sbomgit --vcs none
    edit 's/^(name = .*)$/$1\nlicense = "Zlib"/' sbomgit/cx.toml
    git -C sbomgit init -q -b main
    git -C sbomgit add -A
    git -C sbomgit commit -qm v1
    git -C sbomgit tag v1
    "$CX" -q new --lib sbompath --vcs none
    "$CX" -q new sbomapp --vcs none
    cd sbomapp
    edit 's/^(name = .*)$/$1\nlicense = "MIT"/' cx.toml
    "$CX" -q add mathx@^1
    "$CX" -q add sbomgit --git "${FILE_URL}$WORK/sbomgit" --tag v1
    "$CX" -q add sbompath --path ../sbompath
    printf 'zlib = { system = "ZLIB" }\n' >> cx.toml
    out="$("$CX" sbom 2>"$WORK/sbom.err")" || fail "cx sbom failed: $(cat "$WORK/sbom.err")"
    printf '%s' "$out" | "$PYTHON" -m json.tool >/dev/null || fail "cx sbom wrote invalid JSON"
    for name in mathx sbomgit sbompath zlib; do expect_contains "$out" "\"name\": \"$name\""; done
    expect_contains "$out" '"bomFormat": "CycloneDX"'
    expect_contains "$out" '"value": "environment"'
    expect_contains "$out" '"expression": "Zlib"'
    expect_contains "$out" "pkg:generic/sbomgit@0.1.0?vcs_url="
    # Deterministic: no timestamp unless SOURCE_DATE_EPOCH gives one.
    [[ "$out" != *'"timestamp"'* ]] || fail "an SBOM without SOURCE_DATE_EPOCH has a timestamp"
    expect_eq "$("$CX" sbom 2>/dev/null)" "$out"
    expect_contains "$(SOURCE_DATE_EPOCH=0 "$CX" sbom 2>/dev/null)" '"timestamp": "1970-01-01T00:00:00Z"'
    # mathx's index entry has no license: NOASSERTION, and a warning with the fix.
    expect_contains "$(cat "$WORK/sbom.err")" '`mathx` has no license in its index entry'
    "$CX" -q sbom --format spdx --output app.spdx.json
    "$PYTHON" -m json.tool app.spdx.json >/dev/null || fail "the SPDX document is invalid JSON"
    expect_contains "$(cat app.spdx.json)" '"spdxVersion": "SPDX-2.3"'
    expect_contains "$(cat app.spdx.json)" '"relationshipType": "DEPENDS_ON"'
)
cd "$WORK"

step "cx semver-check: a removed function needs a major version"
(
    if ! command -v clang++ >/dev/null; then
        echo "(skipped: Clang is not installed)"
        exit 0
    fi
    SVINDEX="$WORK/svindex"
    rm -rf "$SVINDEX" "$WORK/svlib"
    mkdir -p "$SVINDEX"
    echo 'dl = "archives/{name}-{version}.tar.gz"' > "$SVINDEX/config.toml"
    export CX_REGISTRY="${FILE_URL}$SVINDEX"
    cd "$WORK"
    "$CX" -q new --lib svlib --vcs none
    cd svlib
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "API check"\nlicense = "MIT"/' cx.toml
    printf '#pragma once\nnamespace svlib {\nint parse(const char* text);\nint keep(int x);\n}\n' \
        > include/svlib/svlib.hpp
    printf '#include <svlib/svlib.hpp>\nnamespace svlib {\nint parse(const char*) { return 1; }\nint keep(int x) { return x; }\n}\n' \
        > src/svlib.cpp
    rm -f tests/*.cpp
    "$CX" -q publish >/dev/null 2>&1 || fail "publishing svlib 1.0.0 failed"
    edit 's/^version = "1.0.0"/version = "1.0.1"/' cx.toml
    expect_contains "$("$CX" semver-check 2>&1)" "0 API changes since v1.0.0"
    printf '#pragma once\nnamespace svlib {\nint keep(int x);\n}\n' > include/svlib/svlib.hpp
    printf '#include <svlib/svlib.hpp>\nnamespace svlib {\nint keep(int x) { return x; }\n}\n' > src/svlib.cpp
    if out="$("$CX" semver-check 2>&1)"; then fail "semver-check accepted a removed function in a patch release"; fi
    expect_contains "$out" "removed:  \`svlib::parse(const char *)\` (include/svlib/svlib.hpp)"
    expect_contains "$out" "\`svlib\` 1.0.1 has breaking changes for a patch release"
    if out="$("$CX" publish 2>&1)"; then fail "cx publish published a breaking patch release"; fi
    expect_contains "$out" "help: publish it as 2.0.0, or restore the declarations"
    [[ ! -f "$SVINDEX/archives/svlib-1.0.1.tar.gz" ]] || fail "the refused version was uploaded"
    "$CX" -q publish --no-semver-check --dry-run >/dev/null 2>&1 || fail "--no-semver-check did not skip the check"
    edit 's/^version = "1.0.1"/version = "2.0.0"/' cx.toml
    out="$("$CX" -q publish 2>&1)" || fail "publishing svlib 2.0.0 failed: $out"
    [[ -f "$SVINDEX/archives/svlib-2.0.0.tar.gz" ]] || fail "svlib 2.0.0 was not published"
)
cd "$WORK"

step "cx semver-check: what a module exports is the API, with import std"
(
    cd "$WORK"
    if ! command -v clang++ >/dev/null; then
        echo "(skipped: Clang is not installed)"
        exit 0
    fi
    # Whether this clang++ can build the std module, as in the "import std" step.
    export CXX=clang++ CC=clang
    rm -rf svprobe && "$CX" -q new svprobe --modules --vcs none 2>/dev/null
    if ! (cd svprobe && "$CX" -q build >/dev/null 2>&1); then
        echo "(skipped: this clang++ can't build the std module)"
        exit 0
    fi
    SVINDEX="$WORK/svmodindex"
    rm -rf "$SVINDEX" svmod && mkdir -p "$SVINDEX" svmod/src
    echo 'dl = "archives/{name}-{version}.tar.gz"' > "$SVINDEX/config.toml"
    export CX_REGISTRY="${FILE_URL}$SVINDEX"
    cd svmod
    printf '[package]\nname = "svmod"\nversion = "1.0.0"\nstandard = 23\nimport-std = true\ndescription = "Modules"\nlicense = "MIT"\n' \
        > cx.toml
    printf 'export module svmod:text;\nimport std;\nexport namespace svmod { std::string shout(const std::string& s) { return s + "!"; } }\n' \
        > src/text.cppm
    cat > src/svmod.cppm <<'CPP'
export module svmod;
export import :text;
import std;
namespace svmod {
int internal(int x) { return x; }
export int twice(int x) { return internal(x) * 2; }
export struct Point { int x = 0; int y = 0; };
}
CPP
    "$CX" -q publish >/dev/null 2>&1 || fail "publishing svmod 1.0.0 failed"
    edit 's/^version = "1.0.0"/version = "1.0.1"/' cx.toml
    expect_contains "$("$CX" semver-check 2>&1)" "0 API changes since v1.0.0"
    # What isn't exported may change; a partition's exports are the module's.
    edit 's/internal/helper/g' src/svmod.cppm
    edit 's/std::string shout\(const std::string& s\)/std::string shout(std::string_view s)/; s/return s/return std::string{s}/' src/text.cppm
    if out="$("$CX" semver-check 2>&1)"; then fail "semver-check accepted a changed export: $out"; fi
    expect_contains "$out" "shout"
    expect_contains "$out" "(src/text.cppm)"
    [[ "$out" != *"helper"* && "$out" != *"internal"* ]] || fail "semver-check compared what isn't exported: $out"
    edit 's/export int twice/int twice/' src/svmod.cppm
    if out="$("$CX" semver-check 2>&1)"; then fail "semver-check accepted a removed export"; fi
    expect_contains "$out" 'removed:  `svmod::twice(int)` (src/svmod.cppm)'
    printf 'export module svmod;\nexport int broken(\n' > src/svmod.cppm
    if out="$("$CX" semver-check 2>&1)"; then fail "semver-check accepted a module that doesn't compile"; fi
    expect_contains "$out" "the module \`svmod\`"
)
cd "$WORK"

step "cx semver-check: lambdas, class templates and headers that don't compile"
(
    if ! command -v clang++ >/dev/null; then
        echo "(skipped: Clang is not installed)"
        exit 0
    fi
    if ! clang_has_std; then
        echo "(skipped: this clang++ can't compile the standard library's headers)"
        exit 0
    fi
    # A CMake dependency that keeps its headers where cx can't guess, as googletest does.
    mkdir -p "$WORK/svtool/mock/headers/svtool"
    printf '#pragma once\n#ifndef SVTOOL_READY\n#error "SVTOOL_READY is missing"\n#endif\nnamespace svtool { struct Case {}; }\n' \
        > "$WORK/svtool/mock/headers/svtool/svtool.hpp"
    printf 'cmake_minimum_required(VERSION 3.20)\nproject(svtool CXX)\nadd_library(svtool INTERFACE)\ntarget_include_directories(svtool INTERFACE mock/headers)\ntarget_compile_definitions(svtool INTERFACE SVTOOL_READY=1)\n' \
        > "$WORK/svtool/CMakeLists.txt"
    TPLINDEX="$WORK/tplindex"
    rm -rf "$TPLINDEX" "$WORK/tpl"
    mkdir -p "$TPLINDEX"
    echo 'dl = "archives/{name}-{version}.tar.gz"' > "$TPLINDEX/config.toml"
    export CX_REGISTRY="${FILE_URL}$TPLINDEX"
    cd "$WORK"
    "$CX" -q new --lib tpl --vcs none
    cd tpl
    rm -rf src tests
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "Templates"\nlicense = "MIT"/' cx.toml
    printf '\n[dev-dependencies]\nsvtool = { path = "../svtool" }\n' >> cx.toml
    cat > include/tpl/tpl.hpp <<'HPP'
#pragma once
#include <string>
#include <utility>
namespace tpl {
inline auto context(std::string text) {
    return [text = std::move(text)](int n) { return text.size() + static_cast<unsigned>(n); };
}
template <typename T>
class Box {
public:
    explicit Box(T value) : value_(std::move(value)) {}
    const T& get() const { return value_; }
    template <typename F>
    bool matches(F&& f) const& { return std::forward<F>(f)(value_); }

private:
    T value_;
};
inline Box<int> one() { return Box<int>{1}; }
}
HPP
    # A header for the users' tests: it needs a dev-dependency.
    printf '#pragma once\n#include <svtool/svtool.hpp>\nnamespace tpl { inline svtool::Case test_case() { return {}; } }\n' \
        > include/tpl/testing.hpp
    out="$("$CX" publish 2>&1)" || fail "publishing tpl 1.0.0 failed: $out"
    # A minor release: the lambda moved, a template parameter has another name, and there's a new member.
    edit 's/^version = "1.0.0"/version = "1.1.0"/' cx.toml
    edit 's/^#pragma once$/#pragma once\n\/\/ A line more.\n/; s/typename T>/typename Value>/; s/\bT\b/Value/g; s/^(    const Value& get.*)$/$1\n    Value take() \&\& { return std::move(value_); }/' \
        include/tpl/tpl.hpp
    out="$("$CX" semver-check 2>&1)" || fail "a compatible minor release of templates was refused: $out"
    expect_contains "$out" "added:    \`tpl::Box<>::take() &&\` (include/tpl/tpl.hpp)"
    [[ "$out" != *"changed:"* && "$out" != *"removed:"* ]] || fail "unexpected changes: $out"
    # testing.hpp was really compared.
    edit 's/test_case/other_case/' include/tpl/testing.hpp
    if out="$("$CX" semver-check 2>&1)"; then fail "a removed function next to a dev-dependency's header passed"; fi
    expect_contains "$out" "removed:  \`tpl::test_case()\` (include/tpl/testing.hpp)"
    edit 's/other_case/test_case/' include/tpl/testing.hpp
    edit 's/bool matches/bool fits/' include/tpl/tpl.hpp
    if out="$("$CX" publish --dry-run 2>&1)"; then fail "a removed member of a class template passed"; fi
    expect_contains "$out" "removed:  \`template tpl::Box<>::matches(F &&) const &\` (include/tpl/tpl.hpp)"
    edit 's/bool fits/bool matches/' include/tpl/tpl.hpp

    # A header that doesn't compile stops the release, until it's left out.
    printf '#pragma once\n#include <no/such/header.hpp>\n' > include/tpl/platform.hpp
    if out="$("$CX" publish --dry-run --no-verify 2>&1)"; then fail "cx publish went on with a broken header: $out"; fi
    expect_contains "$out" "no/such/header.hpp"
    expect_contains "$out" 'semver-check-exclude = ["include/<header>"]'
    expect_contains "$out" "--no-semver-check"
    if out="$("$CX" package --no-verify 2>&1)"; then fail "cx package went on with a broken header: $out"; fi
    out="$("$CX" publish --dry-run --no-verify --no-semver-check 2>&1)" || fail "--no-semver-check did not help: $out"
    # Without Clang, the check can't run, which is not the package's fault. (On macOS the compiler is Clang.)
    if [[ "$(uname -s)" == Linux ]] && command -v g++ >/dev/null; then
        mkdir -p "$WORK/no-clang"
        IFS=: read -ra dirs <<< "$PATH"
        for dir in "${dirs[@]}"; do
            ln -s "$dir"/* "$WORK/no-clang/" 2>/dev/null || true # the first of a name wins
        done
        rm -f "$WORK/no-clang"/*clang*
        out="$(PATH="$WORK/no-clang" CC=gcc CXX=g++ "$CX" publish --dry-run --no-verify 2>&1)" ||
            fail "cx publish failed without Clang: $out"
        expect_contains "$out" "Clang"
    fi
    printf '\n[package.metadata.cx]\nsemver-check-exclude = ["include/tpl/platform.hpp", "include/tpl/gone.hpp"]\n' >> cx.toml
    out="$("$CX" publish --dry-run --no-verify 2>&1)" || fail "the excluded header was still compiled: $out"
    expect_contains "$out" "\`semver-check-exclude\` lists \`include/tpl/gone.hpp\`, but no header matches it"
    [[ "$out" != *"lists \`include/tpl/platform.hpp\`"* ]] || fail "a used pattern was reported: $out"
)
cd "$WORK"

step "cx publish --dry-run without a registry"
(
    unset CX_REGISTRY
    cd "$WORK"
    rm -rf dryrun
    "$CX" -q new --lib dryrun --vcs none
    cd dryrun
    if out="$("$CX" publish --dry-run 2>&1)"; then fail "a dry run without metadata succeeded"; fi
    expect_contains "$out" "description"
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "Dry"\nlicense = "MIT"/' cx.toml
    out="$("$CX" publish --dry-run 2>&1)" || fail "a dry run without a registry failed: $out"
    expect_contains "$out" "no registry is configured: the version, the dependencies' registry and the API were not checked"
    expect_contains "$out" "Verifying"
    [[ -f target/package/dryrun-1.0.0.tar.gz ]] || fail "the dry run packaged nothing"
    if out="$("$CX" publish 2>&1)"; then fail "cx publish without a registry succeeded"; fi
    expect_contains "$out" "no package registry is configured"
    # The public index is only the default: a dry run goes on when it can't be used, publishing doesn't.
    export CX_TEST_DEFAULT_REGISTRY="${FILE_URL}$WORK/no-such-index"
    out="$("$CX" publish --dry-run 2>&1)" || fail "a dry run without the public index failed: $out"
    expect_contains "$out" "the public index can't be used"
    expect_contains "$out" "the version, the dependencies' registry and the API were not checked"
    if out="$("$CX" publish 2>&1)"; then fail "cx publish without the public index succeeded"; fi
    expect_contains "$out" "no-such-index"
    export CX_TEST_DEFAULT_REGISTRY=none
    if out="$("$CX" publish --dry-run --registry nowhere 2>&1)"; then fail "a dry run for an unknown registry succeeded"; fi
    expect_contains "$out" "nowhere"
    # What needs no registry is still checked.
    edit 's/^\[dependencies\]$/[dependencies]\ndryrun_dep = { path = "..\/dryrun_dep" }/' cx.toml
    if out="$("$CX" publish --dry-run 2>&1)"; then fail "a dry run with a path dependency succeeded"; fi
    expect_contains "$out" "dryrun_dep"
)
cd "$WORK"

step "several cx processes share one git cache"
(
    cd "$WORK"
    "$CX" -q new --lib shared --vcs none
    git -C shared init -q -b main
    git -C shared add -A
    git -C shared commit -qm v1
    git -C shared tag v1
    for i in 1 2 3 4 5 6; do
        "$CX" -q new "sharer$i" --vcs none
        edit "s|^\\[dependencies\\]\$|[dependencies]\\nshared = { git = \"${FILE_URL}$WORK/shared\", tag = \"v1\" }|" "sharer$i/cx.toml"
    done
    export CX_HOME="$WORK/shared-home"
    all() { # all CMD...: runs cx CMD in every project at the same time
        local pids=() i failed=""
        for i in 1 2 3 4 5 6; do
            (cd "sharer$i" && exec "$CX" "$@") > "sharer$i.log" 2>&1 &
            pids+=($!)
        done
        for i in 1 2 3 4 5 6; do
            wait "${pids[$((i - 1))]}" || failed="$failed $i"
        done
        [[ -z "$failed" ]] || fail "\`cx $*\` failed in$failed: $(cat sharer*.log)"
    }
    # First with an empty cache, then with a filled one, then with a new commit to fetch.
    for _ in 1 2 3; do
        rm -rf "$CX_HOME"
        all lock
    done
    all tree
    all update
    git -C shared commit -q --allow-empty -m v2
    git -C shared tag -f v1 >/dev/null
    all update
    commit="$(git -C shared rev-parse HEAD)"
    for i in 1 2 3 4 5 6; do expect_contains "$(cat "sharer$i/cx.lock")" "$commit"; done
    # A process that waits says for what; gc takes the same lock.
    if command -v flock >/dev/null; then
        lock="$(echo "$CX_HOME"/git/locks/*.lock)"
        flock "$lock" sleep 2 &
        sleep 0.5
        rm -rf "$CX_HOME/git/checkouts"
        out="$(cd sharer1 && "$CX" tree 2>&1)" || fail "cx tree failed after waiting: $out"
        expect_contains "$out" "Blocking waiting for the git cache of \`shared\`"
        wait
    fi
)
cd "$WORK"

step "cx semver-check: abidiff compares shared libraries"
(
    if ! command -v clang++ >/dev/null || ! command -v abidiff >/dev/null; then
        echo "(skipped: Clang or abidiff is not installed)"
        exit 0
    fi
    ABINDEX="$WORK/abindex"
    rm -rf "$ABINDEX" "$WORK/ablib"
    mkdir -p "$ABINDEX"
    echo 'dl = "archives/{name}-{version}.tar.gz"' > "$ABINDEX/config.toml"
    export CX_REGISTRY="${FILE_URL}$ABINDEX"
    cd "$WORK"
    "$CX" -q new --lib ablib --vcs none
    cd ablib
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "ABI check"\nlicense = "MIT"/' cx.toml
    printf '\n[lib]\nkind = "shared"\n' >> cx.toml
    printf '#pragma once\n#include <ablib/export.hpp>\nnamespace ablib {\nstruct Options { int a = 1; long timeout = 0; };\nABLIB_EXPORT int use(const Options& o);\n}\n' \
        > include/ablib/ablib.hpp
    printf '#include <ablib/ablib.hpp>\nnamespace ablib {\nint use(const Options& o) { return o.a + static_cast<int>(o.timeout); }\n}\n' \
        > src/ablib.cpp
    rm -f tests/*.cpp
    "$CX" -q publish >/dev/null 2>&1 || fail "publishing ablib 1.0.0 failed"
    # A layout change of a type an exported function takes: abidiff sees a changed function.
    edit 's/^version = "1.0.0"/version = "1.0.1"/' cx.toml
    edit 's/int a = 1; long timeout/int a = 1; int b = 0; long timeout/' include/ablib/ablib.hpp
    if out="$("$CX" semver-check 2>&1)"; then fail "a layout change of a shared library passed: $out"; fi
    expect_contains "$out" "the shared library (abidiff: Functions changes summary: 0 Removed, 1 Changed"
    # An added function is compatible: a minor release.
    edit 's/int a = 1; int b = 0; long timeout/int a = 1; long timeout/' include/ablib/ablib.hpp
    printf 'namespace ablib { ABLIB_EXPORT int extra(); }\n' >> include/ablib/ablib.hpp
    printf 'namespace ablib { int extra() { return 2; } }\n' >> src/ablib.cpp
    edit 's/^version = "1.0.1"/version = "1.1.0"/' cx.toml
    out="$("$CX" semver-check 2>&1)" || fail "an added function needed more than a minor release: $out"
    expect_contains "$out" "1 Added function"
    expect_contains "$out" "a minor release needed, and v1.1.0 is fine"
)
cd "$WORK"

step "precompiled headers and unity builds"
(
    cd "$WORK"
    rm -rf pchlib
    "$CX" -q new --lib pchlib --vcs none
    cd pchlib
    printf '#pragma once\n#include <string>\n' > src/pch.hpp
    edit 's/^\[dependencies\]/[build]\nprecompiled-headers = ["<vector>", "src\/pch.hpp"]\n\n[profile.ci]\ninherits = "release"\nunity = true\n\n[dependencies]/' cx.toml
    printf '#include <vector>\nint one() { std::vector<int> v{1}; return v[0]; }\n' > src/one.cpp
    printf '#include <vector>\nint two() { std::vector<int> v{2}; return v[0]; }\n' > src/two.cpp
    printf 'int one();\nint two();\nint main() { return one() + two() == 3 ? 0 : 1; }\n' > tests/sum.cpp
    rm -f tests/pchlib.cpp
    out="$("$CX" test 2>&1)" || fail "a package with precompiled headers didn't build: $out"
    # The PCH is in whichever backend's build files were written.
    if [[ -f target/cx/CMakeLists.txt ]]; then
        grep -q 'target_precompile_headers(cx_pchlib PRIVATE' target/cx/CMakeLists.txt || fail "no PCH in the CMake"
    else
        grep -q 'CMakeFiles/cx_pchlib.dir/cmake_pch.hxx' target/debug/cx-ninja/build.ninja ||
            fail "no PCH in the Ninja build"
    fi
    out="$("$CX" test --profile ci 2>&1)" || fail "the unity build failed: $out"
    expect_contains "$out" "[optimized + unity]"
    out="$("$CX" check --all-targets 2>&1)" || fail "cx check failed with precompiled headers: $out"
    # Unity builds put sources together: two `static` helpers with one name clash.
    printf 'static int helper() { return 1; }\nint one() { return helper(); }\n' > src/one.cpp
    printf 'static int helper() { return 2; }\nint two() { return helper(); }\n' > src/two.cpp
    "$CX" -q build >/dev/null 2>&1 || fail "the clashing helpers failed without unity"
    if out="$("$CX" build --profile ci 2>&1)"; then fail "the unity build with clashing helpers succeeded"; fi
    expect_contains "$out" "helper"
    edit 's/^precompiled-headers = .*/precompiled-headers = ["src\/missing.hpp"]/' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "a missing precompiled header was accepted"; fi
    expect_contains "$out" '`build.precompiled-headers`: `src/missing.hpp` is not a file of the package'
)
cd "$WORK"

step "single-file programs: cx run hello.cpp, a shebang, cx add --script, a lockfile"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    cd "$WORK"
    rm -rf scripts
    mkdir scripts
    cd scripts
    {
        echo '#!/usr/bin/env -S cx -q run --script'
        echo '// /// cx'
        echo '// [dependencies]'
        echo '// mathx = "=1.1.0"'
        echo '// ///'
        echo '#include <mathx/mathx.hpp>'
        echo '#include <cstdio>'
        echo 'int main(int argc, char** argv) { std::printf("%s %s\n", mathx::version(), argc > 1 ? argv[1] : "-"); }'
    } > hello.cpp
    expect_eq "$("$CX" run hello.cpp -- arg 2>/dev/null)" "1.1.0 arg"
    [[ "$(ls)" == "hello.cpp" ]] || fail "a script run left files next to it: $(ls)"
    # What a new configure (or a rewritten Ninja build) would touch. Only one of them exists, so `ls`
    # fails for the other: `|| true` keeps pipefail from stopping the script.
    stamp="$(ls "$CX_HOME"/scripts/hello-*/target/debug/build/cx-configure.stamp \
        "$CX_HOME"/scripts/hello-*/target/debug/cx-ninja/build.ninja 2>/dev/null | head -n 1 || true)"
    [[ -n "$stamp" ]] || fail "the script's build left neither a configure stamp nor a Ninja build"
    touch -t 200001010000 "$stamp"
    expect_eq "$("$CX" run hello.cpp 2>/dev/null)" "1.1.0 -"
    [[ "$(find "$stamp" -newer hello.cpp)" == "" ]] || fail "the second run configured again"
    if [[ -z "$WINDOWS" ]]; then
        mkdir -p "$WORK/script-bin"
        ln -sf "$CX" "$WORK/script-bin/cx"
        chmod +x hello.cpp
        expect_eq "$(PATH="$WORK/script-bin:$PATH" ./hello.cpp -v 2>/dev/null)" "1.1.0 -v"
    fi
    # cx add --script edits the embedded manifest; cx update --script writes hello.cpp.lock.
    "$CX" -q add mathx@=1.0.0 --script hello.cpp
    expect_contains "$(cat hello.cpp)" '// mathx = "=1.0.0"'
    expect_eq "$("$CX" run hello.cpp 2>/dev/null)" "1.0.0 -"
    [[ -z "$WINDOWS" ]] && { [[ -x hello.cpp ]] || fail "cx add lost the script's executable bit"; }
    "$CX" -q update --script hello.cpp
    expect_contains "$(cat hello.cpp.lock)" 'name = "mathx"'
    # A compile error points at the script's own line.
    printf '#!/usr/bin/env cx\nint main() {\n    return undefined_name;\n}\n' > bad.cpp
    if out="$("$CX" run bad.cpp 2>&1)"; then fail "a broken script ran"; fi
    if [[ -n "$WINDOWS" ]]; then expect_contains "$out" "bad.cpp(3)"; else expect_contains "$out" "bad.cpp:3:"; fi
    printf '// /// cx\n// [lib]\n// kind = "shared"\n// ///\nint main() {}\n' > lib.cpp
    if out="$("$CX" run lib.cpp 2>&1)"; then fail "a script with [lib] ran"; fi
    expect_contains "$out" "\`[lib]\` can't be in a script's manifest"
    expect_contains "$("$CX" cache info 2>&1)" "scripts"
)
cd "$WORK"

step "cx watch: a change runs the command again"
(
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped on Windows: background jobs and signals)"
        exit 0
    fi
    cd "$WORK"
    rm -rf watched
    "$CX" -q new watched --vcs none
    cd watched
    "$CX" watch --no-clear build > "$WORK/watch.log" 2>&1 &
    watcher=$!
    for _ in $(seq 1 300); do grep -q "Watching" "$WORK/watch.log" && break; sleep 0.1; done
    expect_contains "$(cat "$WORK/watch.log")" "Watching"
    echo '// changed' >> src/main.cpp
    for _ in $(seq 1 300); do [[ "$(grep -c 'Finished' "$WORK/watch.log")" -ge 2 ]] && break; sleep 0.1; done
    [[ "$(grep -c 'Finished' "$WORK/watch.log")" -ge 2 ]] || fail "no second build after a change: $(cat "$WORK/watch.log")"
    kill -INT "$watcher"
    for _ in $(seq 1 50); do kill -0 "$watcher" 2>/dev/null || break; sleep 0.1; done
    if kill -0 "$watcher" 2>/dev/null; then kill -9 "$watcher"; fail "cx watch didn't stop on Ctrl-C"; fi
    wait "$watcher" || fail "cx watch exited with an error after Ctrl-C"
    if out="$("$CX" watch build -x 'cx test' 2>&1)"; then fail "a command and -x were both accepted"; fi
    expect_contains "$out" "not both"
)
cd "$WORK"

step "package owners on cx-registry: users, teams, cx owner and the audit log"
(
    OWNROOT="$WORK/ownindex"
    rm -rf "$OWNROOT"
    "$CX_REGISTRY_BIN" init "$OWNROOT" 2>/dev/null
    ALICE="$("$CX_REGISTRY_BIN" user add "$OWNROOT" alice 2>/dev/null | tr -d '\r')"
    BOB="$("$CX_REGISTRY_BIN" user add "$OWNROOT" bob 2>/dev/null | tr -d '\r')"
    CAROL="$("$CX_REGISTRY_BIN" user add "$OWNROOT" carol 2>/dev/null | tr -d '\r')"
    "$CX_REGISTRY_BIN" team add "$OWNROOT" infra --member carol 2>/dev/null
    LEGACY="$("$CX_REGISTRY_BIN" token add "$OWNROOT" --name ci 2>/dev/null | tr -d '\r')"
    expect_contains "$("$CX_REGISTRY_BIN" token list "$OWNROOT")" "alice  scopes=publish,yank,owners  packages=*  user=alice"
    expect_contains "$("$CX_REGISTRY_BIN" team list "$OWNROOT")" "infra  members=carol"
    "$CX_REGISTRY_BIN" serve "$OWNROOT" --listen 127.0.0.1:0 > "$WORK/own-registry.log" 2>&1 &
    OWN_PID=$!
    trap 'kill "$OWN_PID" 2>/dev/null || true' EXIT
    OWN_PORT=""
    for _ in $(seq 300); do
        OWN_PORT="$(sed -n 's/.*Listening on http:\/\/127.0.0.1:\([0-9]*\).*/\1/p' "$WORK/own-registry.log" | head -1)"
        [[ -n "$OWN_PORT" ]] && break
        sleep 0.1
    done
    [[ -n "$OWN_PORT" ]] || fail "cx-registry did not start: $(cat "$WORK/own-registry.log")"
    export CX_REGISTRY="http://127.0.0.1:$OWN_PORT"
    export XDG_CONFIG_HOME="$WORK/own-config"
    owned_version() { # owned_version VERSION: a publishable package `owned`
        rm -rf "$WORK/owned"
        mkdir -p "$WORK/owned/include/owned"
        printf '[package]\nname = "owned"\nversion = "%s"\ndescription = "Owned"\nlicense = "MIT"\n' "$1" \
            > "$WORK/owned/cx.toml"
        printf '#pragma once\ninline int owned() { return 1; }\n' > "$WORK/owned/include/owned/owned.hpp"
    }
    publish_as() { # publish_as TOKEN VERSION
        owned_version "$2"
        (cd "$WORK/owned" && CX_TOKEN="$1" "$CX" publish --no-verify --no-semver-check 2>&1)
    }
    # The first publish makes alice the only owner.
    publish_as "$ALICE" 1.0.0 >/dev/null || fail "alice's first publish failed"
    expect_eq "$("$CX" owner list owned)" "alice"
    # bob isn't an owner.
    if out="$(publish_as "$BOB" 1.1.0)"; then fail "bob published a package he doesn't own"; fi
    expect_contains "$out" "\`bob\` is not an owner of \`owned\`"
    CX_TOKEN="$ALICE" "$CX" -q owner add owned bob
    publish_as "$BOB" 1.1.0 >/dev/null || fail "bob couldn't publish after being added"
    # A team: carol owns it through infra.
    if CX_TOKEN="$CAROL" "$CX" -q yank owned@1.0.0 2>/dev/null; then fail "carol yanked before her team owned it"; fi
    CX_TOKEN="$ALICE" "$CX" -q owner add owned team:infra
    CX_TOKEN="$CAROL" "$CX" -q yank owned@1.0.0 || fail "carol couldn't yank through her team"
    expect_eq "$("$CX" owner list owned | tr '\n' ' ')" "alice bob team:infra "
    if out="$(CX_TOKEN="$ALICE" "$CX" owner add owned dave 2>&1)"; then fail "an unknown user became an owner"; fi
    expect_contains "$out" "no user \`dave\`"
    # Owners can't remove the last owner.
    CX_TOKEN="$ALICE" "$CX" -q owner remove owned bob
    CX_TOKEN="$ALICE" "$CX" -q owner remove owned team:infra
    if out="$(CX_TOKEN="$ALICE" "$CX" owner remove owned alice 2>&1)"; then fail "the last owner was removed"; fi
    expect_contains "$out" "HTTP 409"
    # Tokens without a user work as before, but can't change owners.
    publish_as "$LEGACY" 1.2.0 >/dev/null || fail "a token without a user could no longer publish"
    if out="$(CX_TOKEN="$LEGACY" "$CX" owner add owned bob 2>&1)"; then fail "a token without a user changed owners"; fi
    expect_contains "$out" "belongs to no user"
    # The administrator can change anything; everything is in the audit log.
    "$CX_REGISTRY_BIN" owner add "$OWNROOT" owned carol 2>/dev/null
    expect_eq "$("$CX_REGISTRY_BIN" owner list "$OWNROOT" owned | tr '\n' ' ')" "alice carol "
    log="$(cat "$OWNROOT/.cx-registry/log.toml")"
    expect_contains "$log" $'action = "publish"\npackage = "owned"\ndetail = "1.0.0"\nuser = "alice"\ntoken = "alice"'
    expect_contains "$log" $'action = "owner-add"\npackage = "owned"\ndetail = "bob"'
    expect_contains "$log" $'detail = "1.2.0"\ntoken = "ci"'
    expect_contains "$log" 'token = "cx-registry"'
    out="$("$CX" owner list nothere 2>&1)" && fail "owners of an unknown package were listed"
    expect_contains "$out" "is not in the registry"
    # A static registry has no owners.
    mkdir -p "$OWNROOT-static"
    echo 'dl = "archives/{name}-{version}.tar.gz"' > "$OWNROOT-static/config.toml"
    out="$(CX_REGISTRY="${FILE_URL}$OWNROOT-static" "$CX" owner list owned 2>&1)" && fail "a static registry listed owners"
    expect_contains "$out" "owners need a \`cx-registry\` server"
)
cd "$WORK"

step "scoped packages: <scope>/<name> on cx-registry, cx add, build and install"
(
    SCOPEROOT="$WORK/scopeindex"
    rm -rf "$SCOPEROOT"
    "$CX_REGISTRY_BIN" init "$SCOPEROOT" 2>/dev/null
    ALICE="$("$CX_REGISTRY_BIN" user add "$SCOPEROOT" alice 2>/dev/null | tr -d '\r')"
    BOB="$("$CX_REGISTRY_BIN" user add "$SCOPEROOT" bob 2>/dev/null | tr -d '\r')"
    NARROW="$("$CX_REGISTRY_BIN" token add "$SCOPEROOT" --name narrow --package acme 2>/dev/null | tr -d '\r')"
    if out="$("$CX_REGISTRY_BIN" scope add "$SCOPEROOT" std --owner alice 2>&1)"; then fail "a reserved scope was created"; fi
    expect_contains "$out" "the scope \`std\` is reserved"
    "$CX_REGISTRY_BIN" serve "$SCOPEROOT" --listen 127.0.0.1:0 > "$WORK/scope-registry.log" 2>&1 &
    SCOPE_PID=$!
    trap 'kill "$SCOPE_PID" 2>/dev/null || true' EXIT
    SCOPE_PORT=""
    for _ in $(seq 300); do
        SCOPE_PORT="$(sed -n 's/.*Listening on http:\/\/127.0.0.1:\([0-9]*\).*/\1/p' "$WORK/scope-registry.log" | head -1)"
        [[ -n "$SCOPE_PORT" ]] && break
        sleep 0.1
    done
    [[ -n "$SCOPE_PORT" ]] || fail "cx-registry did not start: $(cat "$WORK/scope-registry.log")"
    export CX_REGISTRY="http://127.0.0.1:$SCOPE_PORT"
    export XDG_CONFIG_HOME="$WORK/scope-config"
    cd "$WORK"
    # A library with a program and tests, as `cx new` writes it.
    "$CX" -q new scoped-hello --lib --name acme/hello --vcs none
    cd scoped-hello
    [[ -f include/acme/hello/hello.hpp ]] || fail "no include/acme/hello/hello.hpp: $(find . -type f)"
    printf '#include <acme/hello/hello.hpp>\n#include <print>\nint main() { std::println("{}", acme::hello::add(1, 2)); }\n' \
        > src/main.cpp
    edit 's/^version = "0.1.0"/version = "1.0.0"\ndescription = "Hello"\nlicense = "MIT"/' cx.toml
    printf '\n[features]\nloud = []\n' >> cx.toml
    "$CX" -q test >/dev/null 2>&1 || fail "the scoped package's tests failed"
    expect_eq "$("$CX" -q run 2>/dev/null)" "3"
    # Nobody owns the scope yet, then only alice does.
    if out="$(CX_TOKEN="$ALICE" "$CX" publish --no-verify --no-semver-check 2>&1)"; then fail "published into no scope"; fi
    expect_contains "$out" "the scope \`acme\` doesn't exist on this registry"
    "$CX_REGISTRY_BIN" scope add "$SCOPEROOT" acme --owner alice 2>/dev/null
    if out="$("$CX_REGISTRY_BIN" scope add "$SCOPEROOT" Acme --owner bob 2>&1)"; then fail "Acme next to acme"; fi
    expect_contains "$out" "can't differ only in case"
    expect_eq "$("$CX_REGISTRY_BIN" scope list "$SCOPEROOT")" "acme  owners=alice"
    if out="$(CX_TOKEN="$BOB" "$CX" publish --no-verify --no-semver-check 2>&1)"; then fail "bob published into alice's scope"; fi
    expect_contains "$out" "\`bob\` is not an owner of the scope \`acme\`"
    # A token for the package `acme` doesn't reach the scope.
    if CX_TOKEN="$NARROW" "$CX" publish --no-verify --no-semver-check >/dev/null 2>&1; then
        fail "a token for the package acme published acme/hello"
    fi
    CX_TOKEN="$ALICE" "$CX" -q publish --no-semver-check >/dev/null 2>&1 || fail "alice couldn't publish acme/hello"
    [[ -f "$SCOPEROOT/scopes/acme/hello" ]] || fail "no index file for acme/hello"
    [[ -f "$SCOPEROOT/archives/acme.hello-1.0.0.tar.gz" ]] || fail "no archive for acme/hello"
    expect_eq "$("$CX" owner list acme/hello)" "alice"
    # An owner of one package in the scope publishes only that one.
    CX_TOKEN="$ALICE" "$CX" -q owner add acme/hello bob
    edit 's/^version = "1.0.0"/version = "1.1.0"/' cx.toml
    CX_TOKEN="$BOB" "$CX" -q publish --no-verify --no-semver-check >/dev/null 2>&1 || fail "bob couldn't publish acme/hello"
    CX_TOKEN="$ALICE" "$CX" -q yank acme/hello@1.0.0 || fail "alice couldn't yank acme/hello"
    expect_contains "$(cat "$SCOPEROOT/.cx-registry/log.toml")" $'action = "scope-add"\npackage = "acme"\ndetail = "alice"'
    expect_contains "$("$CX" search hello)" "acme/hello"
    expect_contains "$("$CX" info acme/hello)" '"acme/hello" = "^1.1.0"'

    # Using it: both backends, a feature, cx.lock, offline.
    cd "$WORK"
    "$CX" -q new scopeapp --vcs none
    cd scopeapp
    "$CX" -q add acme/hello --features loud
    expect_contains "$(cat cx.toml)" '"acme/hello" = '
    expect_contains "$(cat cx.lock)" 'name = "acme/hello"'
    cat > src/main.cpp <<'EOF'
#include <acme/hello/hello.hpp>
#include <print>
int main() { std::println("{} {}", acme::hello::add(2, 2), CX_FEATURE_ACME_HELLO_LOUD); }
EOF
    expect_eq "$("$CX" -q run 2>/dev/null)" "4 1"
    expect_eq "$(CX_BUILD_BACKEND=cmake "$CX" -q --offline run --locked 2>/dev/null)" "4 1"
    grep -q 'acme::hello' target/cx/CMakeLists.txt || fail "no target acme::hello"
    expect_contains "$("$CX" tree)" "acme/hello v1.1.0"
    expect_contains "$("$CX" sbom 2>/dev/null)" "pkg:generic/acme/hello@1.1.0"
    "$CX" -q vendor >/dev/null 2>&1 || fail "cx vendor failed with a scoped package"
    [[ -d vendor/acme.hello-1.1.0 ]] || fail "vendor/ has no acme.hello-1.1.0: $(ls vendor)"
    "$CX" -q remove acme/hello
    if grep -q acme cx.toml; then fail "cx remove left acme/hello"; fi
    # Unquoted keys aren't TOML; the message says what to write.
    printf 'acme/hello = "^1"\n' >> cx.toml
    if out="$("$CX" build 2>&1)"; then fail "an unquoted scoped key was accepted"; fi
    expect_contains "$out" 'write "acme/hello" in quotes'
    # The program of a scoped package has the plain name.
    "$CX" -q install acme/hello --root "$WORK/scope-root" >/dev/null 2>&1 || fail "cx install acme/hello failed"
    expect_eq "$("$WORK/scope-root/bin/hello")" "3"
)
cd "$WORK"

step "patching dependencies: [patch] files fix a registry package, path replaces one"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    # A registry package that doesn't compile.
    mkdir -p "$WORK/src/broken-1.0.0/include/broken"
    printf '[package]\nname = "broken"\nversion = "1.0.0"\n' > "$WORK/src/broken-1.0.0/cx.toml"
    printf '#pragma once\nnamespace broken {\ninline int answer() { return 41 }\n}\n' \
        > "$WORK/src/broken-1.0.0/include/broken/broken.hpp"
    publish broken 1.0.0 cx "$WORK/src/broken-1.0.0"
    cd "$WORK"
    rm -rf patched && "$CX" -q new patched --vcs none
    cd patched
    "$CX" -q add broken@=1.0.0
    printf '#include <broken/broken.hpp>\n#include <print>\nint main() { std::println("{}", broken::answer()); }\n' \
        > src/main.cpp
    if "$CX" -q build >/dev/null 2>&1; then fail "the broken package compiled"; fi
    mkdir -p patches
    cat > patches/broken.patch <<'EOF2'
Fix the missing semicolon.

diff --git a/include/broken/broken.hpp b/include/broken/broken.hpp
index 1111111..2222222 100644
--- a/include/broken/broken.hpp
+++ b/include/broken/broken.hpp
@@ -1,4 +1,4 @@
 #pragma once
 namespace broken {
-inline int answer() { return 41 }
+inline int answer() { return 42; }
 }
EOF2
    printf '\n[patch.broken]\nfiles = ["patches/broken.patch"]\n' >> cx.toml
    out="$("$CX" run 2>&1)" || fail "the patched build failed: $out"
    expect_contains "$out" "Patching broken v1.0.0"
    expect_eq "$("$CX" -q run 2>/dev/null)" "42"
    expect_contains "$(cat cx.lock)" "patches = [\"sha256:$(sha256 patches/broken.patch)\"]"
    # The pristine sources stay as they were.
    grep -rq 'return 41 }' "$CX_HOME/registry" || fail "the cached sources of broken were changed"
    # An edited patch is a lockfile change.
    edit 's/return 42;/return 43;/' patches/broken.patch
    if out="$("$CX" build --locked 2>&1)"; then fail "--locked accepted an edited patch"; fi
    expect_contains "$out" "cx.lock"
    expect_eq "$("$CX" -q run 2>/dev/null)" "43"
    # A patch whose context doesn't match says where, and what to check.
    edit 's/^ namespace broken \{$/ namespace broken_old {/' patches/broken.patch
    if out="$("$CX" build 2>&1)"; then fail "a patch that doesn't apply was accepted"; fi
    expect_contains "$out" "hunk #1 of \`include/broken/broken.hpp\`"
    expect_contains "$out" "cx tree -i broken"
    # A patch can't change cx.toml.
    printf -- '--- a/cx.toml\n+++ b/cx.toml\n@@ -1 +1 @@\n-[package]\n+[package] \n' > patches/broken.patch
    if out="$("$CX" build 2>&1)"; then fail "a patch of cx.toml was accepted"; fi
    expect_contains "$out" "changes \`cx.toml\`"
    # `path` replaces the source; the registry requirement must still allow its version.
    mkdir -p "$WORK/broken-fork/include/broken"
    printf '[package]\nname = "broken"\nversion = "1.0.0"\n' > "$WORK/broken-fork/cx.toml"
    printf '#pragma once\nnamespace broken {\ninline int answer() { return 7; }\n}\n' \
        > "$WORK/broken-fork/include/broken/broken.hpp"
    edit 's/^files = \["patches\/broken.patch"\]$/path = "..\/broken-fork"/' cx.toml
    expect_eq "$("$CX" -q run 2>/dev/null)" "7"
    expect_contains "$(cat cx.lock)" 'source = "path+../broken-fork"'
    printf '\n[patch.nothere]\npath = "../broken-fork"\n' >> cx.toml
    expect_contains "$("$CX" build 2>&1)" "\`[patch.nothere]\` was not used"
    # Packaging leaves [patch] out and says so.
    out="$("$CX" package --no-verify 2>&1)" || fail "cx package failed: $out"
    expect_contains "$out" "only applies when it is the root"
    packaged="$(tar -xzOf target/package/patched-0.1.0.tar.gz patched-0.1.0/cx.toml)"
    [[ "$packaged" != *"[patch"* ]] || fail "the packaged cx.toml kept [patch]: $packaged"
    expect_contains "$packaged" "[dependencies]"
)
cd "$WORK"

step "pkg-config: a library found through its .pc file, and cx install --lib writes one"
(
    if ! command -v pkg-config >/dev/null && ! command -v pkgconf >/dev/null; then
        echo "(skipped: no pkg-config)"
        exit 0
    fi
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped on Windows: the test library is built with cc and ar)"
        exit 0
    fi
    PKG="$(command -v pkg-config || command -v pkgconf)"
    # A static C library with a hand-written .pc file, as a distribution would install it.
    PC="$WORK/pc-prefix"
    rm -rf "$PC" && mkdir -p "$PC/include" "$PC/lib/pkgconfig" "$WORK/pc-build"
    printf 'int pcdemo_answer(void);\n' > "$PC/include/pcdemo.h"
    printf 'int pcdemo_answer(void) { return 42; }\n' > "$WORK/pc-build/pcdemo.c"
    cc -c -o "$WORK/pc-build/pcdemo.o" "$WORK/pc-build/pcdemo.c"
    ar rcs "$PC/lib/libpcdemo.a" "$WORK/pc-build/pcdemo.o"
    cat > "$PC/lib/pkgconfig/pcdemo.pc" <<EOF2
prefix=$PC
Name: pcdemo
Description: a test library
Version: 1.4.2
Libs: -L\${prefix}/lib -lpcdemo
Cflags: -I\${prefix}/include -DPCDEMO_FROM_PC=1
EOF2
    export PKG_CONFIG_PATH="$PC/lib/pkgconfig"
    cd "$WORK"
    rm -rf pcapp && "$CX" -q new --lib pcapp --vcs none
    cd pcapp
    cat >> cx.toml <<'EOF2'
pcdemo = { system = true, pkg-config = "pcdemo", version = "1.4", public = true }
EOF2
    mkdir -p src/bin
    cat > include/pcapp/pcapp.hpp <<'EOF2'
#pragma once
extern "C" {
#include <pcdemo.h>
}
namespace pcapp {
inline int answer() { return pcdemo_answer(); }
}
EOF2
    printf '#include <pcapp/pcapp.hpp>\n#include <print>\nint main() { std::println("{} {}", pcapp::answer(), PCDEMO_FROM_PC); }\n' \
        > src/bin/pcmain.cpp
    expect_eq "$("$CX" -q run --bin pcmain 2>/dev/null)" "42 1"
    # Found by the generated CMake: the CMake backend's, or the Ninja backend's project for what CMake finds.
    expect_contains "$(cat target/cx/CMakeLists.txt target/debug/cx-ninja/cmake-deps/src/CMakeLists.txt 2>/dev/null)" \
        'pkg_check_modules(CX_PC_PCDEMO REQUIRED IMPORTED_TARGET "pcdemo>=1.4.0")'
    grep -q pcdemo cx.lock 2>/dev/null && fail "a pkg-config dependency was locked"
    # Found packages need no build step: a warm Ninja-backend build doesn't run CMake's build.
    if [[ -f target/debug/cx-ninja/build.ninja ]] && grep -q cx_cmake_dependencies target/debug/cx-ninja/build.ninja; then
        fail "a pkg-config dependency got a CMake build step"
    fi
    # The upper bound is checked against the version found.
    edit 's/version = "1.4",/version = "<1.4",/' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "pcdemo 1.4.2 was accepted for <1.4"; fi
    expect_contains "$out" "needs the pkg-config module 'pcdemo' <1.4"
    expect_contains "$out" "found version 1.4.2"
    edit 's/version = "<1.4",/version = ">=1.4, <2",/' cx.toml
    # Installed with a .pc file that pkg-config reads back, Requires included.
    "$CX" -q install --lib --root "$WORK/pc-installed" 2>/dev/null
    pcfile="$(find "$WORK/pc-installed" -name pcapp.pc | head -1)"
    [[ -n "$pcfile" ]] || fail "cx install --lib wrote no pcapp.pc"
    expect_contains "$(cat "$pcfile")" "Requires: pcdemo >= 1.4.0"
    export PKG_CONFIG_PATH="$(dirname "$pcfile"):$PC/lib/pkgconfig"
    expect_eq "$("$PKG" --modversion pcapp)" "0.1.0"
    flags="$("$PKG" --cflags --libs pcapp)"
    # The first -I is pcapp's own, relative to the .pc file.
    include="$(printf '%s\n' $flags | sed -n 's/^-I//p' | head -1)"
    [[ -f "$include/pcapp/pcapp.hpp" ]] || fail "pcapp.pc's include directory is wrong: $flags"
    expect_contains "$flags" "-lpcapp"
    expect_contains "$flags" "-lpcdemo"
    expect_contains "$flags" "-DPCAPP_STATIC_DEFINE"
    # Plain CMake finds it too: its package config finds pcdemo through pkg-config again.
    mkdir -p "$WORK/pc-consumer"
    cat > "$WORK/pc-consumer/CMakeLists.txt" <<'EOF2'
cmake_minimum_required(VERSION 3.20)
project(consumer CXX)
set(CMAKE_CXX_STANDARD 23)
find_package(pcapp CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE pcapp::pcapp)
EOF2
    printf '#include <pcapp/pcapp.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", pcapp::answer()); }\n' \
        > "$WORK/pc-consumer/main.cpp"
    cmake -S "$WORK/pc-consumer" -B "$WORK/pc-consumer/build" -DCMAKE_PREFIX_PATH="$WORK/pc-installed" >/dev/null
    cmake --build "$WORK/pc-consumer/build" >/dev/null
    expect_eq "$("$WORK/pc-consumer/build/consumer")" "42"
    # The tree can be moved: paths are relative to the .pc file.
    mv "$WORK/pc-installed" "$WORK/pc-moved"
    export PKG_CONFIG_PATH="${pcfile/pc-installed/pc-moved}"
    export PKG_CONFIG_PATH="$(dirname "$PKG_CONFIG_PATH"):$PC/lib/pkgconfig"
    include="$(printf '%s\n' $("$PKG" --cflags pcapp) | sed -n 's/^-I//p' | head -1)"
    expect_contains "$include" "$WORK/pc-moved/"
    [[ -f "$include/pcapp/pcapp.hpp" ]] || fail "the moved pcapp.pc points at the wrong directory: $include"
)
cd "$WORK"

step "registry mirrors: the index and archives come from the mirror, cx.lock names the registry"
(
    # Two servers: the registry (which must see no request) and a copy of it, the mirror.
    serve() { # serve DIR LOG: starts a server, prints "PID PORT"
        "$PYTHON" -u -I "$WORK/server.py" "$1" > "$2" 2>&1 &
        local pid=$! port=""
        for _ in $(seq 300); do
            port="$(sed -n 's/.*port \([0-9]*\).*/\1/p' "$2" | head -1)"
            [[ -n "$port" ]] && break
            sleep 0.1
        done
        [[ -n "$port" ]] || fail "the HTTP server did not start: $(cat "$2")"
        echo "$pid $port"
    }
    rm -rf "$WORK/mirror-index" "$WORK/mirror-home" "$WORK/mirrored"
    cp -r "$INDEX" "$WORK/mirror-index"
    read -r UP_PID UP_PORT < <(serve "$INDEX" "$WORK/upstream.log")
    read -r MIRROR_PID MIRROR_PORT < <(serve "$WORK/mirror-index" "$WORK/mirror.log")
    trap 'kill "$UP_PID" "$MIRROR_PID" 2>/dev/null || true' EXIT
    export CX_HOME="$WORK/mirror-home"
    export CX_REGISTRY="http://127.0.0.1:$UP_PORT"
    "$CX" -q new mirrored --vcs none
    cd mirrored
    mkdir -p .cx
    printf '[registries.default]\nmirror = "http://127.0.0.1:%s"\n' "$MIRROR_PORT" > .cx/config.toml
    expect_eq "$("$CX" config get registries.default 2>/dev/null)" "http://127.0.0.1:$UP_PORT"
    expect_contains "$("$CX" config get registries.default 2>&1 >/dev/null)" "mirror \`http://127.0.0.1:$MIRROR_PORT\`"
    "$CX" -q add mathx@=1.1.0
    printf '#include <mathx/mathx.hpp>\n#include <print>\nint main() { std::println("{}", mathx::version()); }\n' \
        > src/main.cpp
    expect_eq "$("$CX" -q run 2>/dev/null)" "1.1.0"
    expect_contains "$(cat cx.lock)" "source = \"registry+http://127.0.0.1:$UP_PORT\""
    grep -q 'GET /ma/th/mathx' "$WORK/mirror.log" || fail "the mirror served no index file: $(cat "$WORK/mirror.log")"
    grep -q 'GET /archives/mathx-1.1.0.tar.gz' "$WORK/mirror.log" || fail "the mirror served no archive"
    if grep -q 'GET' "$WORK/upstream.log"; then fail "the registry itself was asked: $(cat "$WORK/upstream.log")"; fi
    # The mirror is down: cx falls back to its cache with a warning, never to the registry.
    kill "$MIRROR_PID"
    wait "$MIRROR_PID" 2>/dev/null || true
    "$CX" -q clean
    expect_eq "$("$CX" -q run --locked 2>/dev/null)" "1.1.0"
    out="$("$CX" update 2>&1)" || fail "update with the mirror down failed: $out"
    expect_contains "$out" "using the cached copy"
    if grep -q 'GET' "$WORK/upstream.log"; then fail "cx went to the registry when the mirror was down"; fi
    # Without the mirror, the same cache and cx.lock are used for the registry itself.
    rm .cx/config.toml
    expect_eq "$("$CX" -q run --locked 2>/dev/null)" "1.1.0"
)
cd "$WORK"

step "external subcommands and aliases: cx-<name> programs, [alias], cx --list"
(
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped on Windows: the plugin is a shell script)"
        exit 0
    fi
    mkdir -p "$WORK/plugins" "$WORK/cwd-only"
    cat > "$WORK/plugins/cx-hello" <<'EOF2'
#!/bin/sh
echo "args: $*"
echo "CX=$CX"
echo "color=$CX_TERM_COLOR offline=${CX_OFFLINE:-0}"
exit 7
EOF2
    chmod +x "$WORK/plugins/cx-hello"
    # A program in the current directory is never a subcommand.
    cp "$WORK/plugins/cx-hello" "$WORK/cwd-only/cx-local"
    export PATH="$WORK/plugins:$PATH"
    set +e
    out="$("$CX" hello a "b c" --flag)"
    code=$?
    set -e
    expect_eq "$code" "7"
    expect_contains "$out" "args: a b c --flag"
    expect_contains "$out" "CX=$CX"
    out="$("$CX" --offline --color never hello || true)"
    expect_contains "$out" "color=never offline=1"
    # A plugin's failure is its own: cx prints no error on top.
    err="$("$CX" hello 2>&1 >/dev/null || true)"
    [[ "$err" != *"error:"* ]] || fail "cx reported the plugin's exit code as an error: $err"
    expect_contains "$("$CX" help hello || true)" "args: --help"
    expect_contains "$("$CX" --list)" "hello"
    if out="$(cd "$WORK/cwd-only" && PATH="$WORK/plugins:$PATH:" "$CX" local 2>&1)"; then
        fail "a cx-* program in the current directory ran"
    fi
    expect_contains "$out" "no such command \`local\`"
    # Aliases from config.toml, as a string and as a list.
    mkdir -p "$WORK/aliased/.cx"
    cd "$WORK/aliased"
    printf '[alias]\nhi = "hello from-alias"\nv = ["version", "--short"]\nloop = "hi"\nbuild = "run"\n' > .cx/config.toml
    printf '[package]\nname = "aliased"\nversion = "1.2.3"\n' > cx.toml
    expect_contains "$("$CX" hi more || true)" "args: from-alias more"
    expect_eq "$("$CX" v)" "1.2.3"
    expect_contains "$("$CX" help hi)" "\`hi\` is an alias for \`cx hello from-alias\`"
    if out="$("$CX" loop 2>&1)"; then fail "an alias of an alias ran"; fi
    expect_contains "$out" "refers to the alias \`hi\`"
    expect_contains "$("$CX" build 2>&1 || true)" "the alias \`build\`"
    list="$("$CX" --list)"
    expect_contains "$list" "Aliases:"
    expect_contains "$list" "cx hello from-alias"
    # Typos get a suggestion.
    if out="$("$CX" buidl 2>&1)"; then fail "cx buidl succeeded"; fi
    expect_contains "$out" "did you mean \`build\`?"
)
cd "$WORK"

step "completions: scripts for bash, zsh, fish and PowerShell, and cx __complete"
(
    mkdir -p "$WORK/completions"
    cd "$WORK/completions"
    for shell in bash zsh fish powershell; do
        "$CX" completions "$shell" > "cx.$shell"
        # Every built-in command is in every script.
        for command in $("$CX" --help | sed -n '/^Commands:/,/^$/p' | awk 'NR > 1 && NF { print $1 }'); do
            grep -q -- "$command" "cx.$shell" || fail "\`cx completions $shell\` has no \`$command\`"
        done
    done
    if out="$("$CX" completions tcsh 2>&1)"; then fail "cx completions tcsh succeeded"; fi
    expect_contains "$out" "use \`bash\`, \`zsh\`, \`fish\` or \`powershell\`"
    bash -n cx.bash
    if command -v zsh >/dev/null; then zsh -n cx.zsh; else echo "(zsh not installed)"; fi
    if command -v fish >/dev/null; then fish -n cx.fish; else echo "(fish not installed)"; fi

    # A project for the values that depend on it.
    "$CX" -q new tabapp --vcs none
    cd tabapp
    mkdir -p src/bin examples
    echo 'int main() { return 0; }' > src/bin/tool.cpp
    echo 'int main() { return 0; }' > examples/demo.cpp
    printf '\n[features]\nfast = []\n\n[profile.asan]\ninherits = "debug"\n' >> cx.toml
    expect_eq "$("$CX" __complete bin | tr -d '\r' | tr '\n' ' ')" "tabapp tool "
    expect_eq "$("$CX" __complete feature)" "fast"
    expect_contains "$("$CX" __complete profile | tr -d '\r' | tr '\n' ' ')" "asan coverage debug"
    expect_eq "$("$CX" __complete example)" "demo"
    expect_eq "$("$CX" __complete no-such-kind)" ""
    # Outside a project: nothing, and no error.
    expect_eq "$(cd "$WORK" && "$CX" __complete bin 2>&1)" ""

    # What Tab offers in bash, through the script itself (cx must be in PATH for it).
    PATH="$(dirname "$CX"):$PATH"
    source ../cx.bash
    tab() {
        COMP_WORDS=(cx "$@")
        COMP_CWORD=$((${#COMP_WORDS[@]} - 1))
        COMPREPLY=()
        _cx
        echo "${COMPREPLY[*]}"
    }
    expect_eq "$(tab bui)" "build"
    expect_eq "$(tab build --tim)" "--timings"
    expect_eq "$(tab build --timings "")" "html json trace"
    expect_eq "$(tab build --color = al)" "always"
    expect_eq "$(tab run --bin t)" "tabapp tool"
    expect_eq "$(tab -v build -F "")" "fast"
    expect_eq "$(tab cache "")" "info gc clean"
    expect_eq "$(tab cache gc --kind too)" "tools toolchains"
    expect_eq "$(tab help comp)" "completions"
    expect_eq "$(tab completions "")" "bash zsh fish powershell man"
)
cd "$WORK"

step "man pages: cx completions man writes a page per command and subcommand"
(
    cd "$WORK"
    "$CX" -q completions man man1 || fail "cx completions man failed"
    [[ -f man1/cx.1 ]] || fail "no cx.1"
    for command in $("$CX" --help | sed -n '/^Commands:/,/^$/p' | awk 'NR > 1 && NF && $1 != "help" { print $1 }'); do
        [[ -f "man1/cx-$command.1" ]] || fail "no man page for \`cx $command\`"
    done
    [[ -f man1/cx-cache-gc.1 ]] || fail "no man page for the subcommand \`cx cache gc\`"
    expect_contains "$(cat man1/cx-build.1)" '\fB\-\-release\fR'
    # Writing them again changes nothing.
    before="$(ls -l --time-style=full-iso man1/cx-build.1 2>/dev/null || ls -lT man1/cx-build.1)"
    "$CX" -q completions man man1
    expect_eq "$(ls -l --time-style=full-iso man1/cx-build.1 2>/dev/null || ls -lT man1/cx-build.1)" "$before"
    if out="$("$CX" completions man 2>&1)"; then fail "cx completions man without a directory succeeded"; fi
    expect_contains "$out" "needs a directory"
    if out="$("$CX" completions bash man1 2>&1)"; then fail "a completion script took a directory"; fi
    if command -v man >/dev/null && [[ -z "$WINDOWS" ]] && man --warnings -l man1/cx.1 >/dev/null 2>&1; then
        for page in man1/*.1; do
            warnings="$(MANWIDTH=80 man --warnings -l "$page" 2>&1 >/dev/null)" || fail "man can't render $page"
            [[ -z "$warnings" ]] || fail "man warns about $page: $warnings"
        done
        expect_contains "$(MANWIDTH=80 man -l man1/cx-build.1 2>/dev/null)" "--release"
    else
        echo "(rendering skipped: no man with -l)"
    fi
)
cd "$WORK"

step "timings: cx build --timings writes a report and timing-info messages"
(
    cd "$WORK"
    "$CX" -q new timedlib --lib --vcs none
    "$CX" -q new timed --vcs none
    cd timed
    "$CX" -q add timedlib --path ../timedlib
    out="$("$CX" build --timings=json --message-format json 2>err.txt)"
    expect_contains "$(cat err.txt)" "Timing report saved to"
    [[ -f target/cx-timings/cx-timing.html ]] || fail "no target/cx-timings/cx-timing.html"
    ls target/cx-timings/cx-timing-*Z.html >/dev/null || fail "no time-stamped report"
    report="$(cat target/cx-timings/cx-timing.html)"
    expect_contains "$report" "resolve and fetch"
    expect_contains "$report" "generate and prepare"
    [[ "$report" != *"<script"* ]] || fail "the report has a script"
    if [[ -f "$(build_tree target/debug)/build.ninja" ]]; then
        # One message per package that compiled something, the root and its dependency.
        expect_contains "$out" '"reason":"timing-info","format_version":1,"package":"timed"'
        expect_contains "$out" '"package":"timedlib"'
        expect_contains "$report" "<svg"
        # A rebuild with nothing to do has phases, but no steps.
        "$CX" -q build --timings
        [[ "$(cat target/cx-timings/cx-timing.html)" != *"Slowest steps"* ]] || fail "an up-to-date build had steps"
    else
        expect_contains "$(cat err.txt)" "doesn't use Ninja"
    fi
    if out="$("$CX" build --timings=csv 2>&1)"; then fail "--timings=csv was accepted"; fi
    expect_contains "$out" "expected \`html\`, \`json\` or \`trace\`"
    # Without --timings, nothing is written.
    rm -rf target/cx-timings
    "$CX" -q build
    [[ ! -d target/cx-timings ]] || fail "a build without --timings wrote a report"
)
cd "$WORK"

step "cx lock: --check, a conflicted cx.lock, and the git merge driver"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    # A header-only package per version.
    lockpkg() {
        local dir="$WORK/src/$1-$2"
        mkdir -p "$dir/include/$1"
        printf '[package]\nname = "%s"\nversion = "%s"\n' "$1" "$2" > "$dir/cx.toml"
        printf 'inline int %s_version() { return 1; }\n' "$1" > "$dir/include/$1/$1.hpp"
        publish "$1" "$2" cx "$dir"
    }
    lockpkg lockalpha 1.0.0
    lockpkg lockbeta 1.0.0
    cd "$WORK"
    "$CX" -q new locker --vcs git
    cd locker
    "$CX" -q add lockalpha@^1
    "$CX" -q lock --check
    git add -A && git commit -qm base && git branch -m main
    # --check fails on an out-of-date cx.lock and leaves it alone.
    cp cx.lock cx.lock.before
    printf 'lockbeta = "^1"\n' >> cx.toml
    if out="$("$CX" lock --check 2>&1)"; then fail "cx lock --check passed with a stale cx.lock"; fi
    expect_contains "$out" "--locked"
    cmp -s cx.lock cx.lock.before || fail "cx lock --check changed cx.lock"
    git checkout -q -- cx.toml && rm cx.lock.before
    # A CRLF checkout (git's autocrlf on Windows) is the same cx.lock: --check passes, and nothing rewrites it.
    sed 's/$/\r/' cx.lock > cx.lock.crlf && cp cx.lock.crlf cx.lock
    "$CX" -q lock --check
    "$CX" -q lock
    cmp -s cx.lock cx.lock.crlf || fail "cx lock rewrote a CRLF cx.lock whose entries are current"
    git checkout -q -- cx.lock && rm cx.lock.crlf
    # Branch a updates lockalpha to 1.1.0 and adds lockbeta; branch b updates lockalpha to 1.2.0.
    git checkout -qb a
    lockpkg lockalpha 1.1.0
    "$CX" -q update lockalpha
    "$CX" -q add lockbeta
    git commit -qam a
    git checkout -q main && git checkout -qb b
    lockpkg lockalpha 1.2.0
    "$CX" -q update lockalpha
    git commit -qam b
    git checkout -q a
    # Without the driver, git leaves a conflict; commands name `cx lock`, which resolves it.
    if git merge -q b >/dev/null 2>&1; then fail "the lockfiles merged without a conflict"; fi
    grep -q '^<<<<<<<' cx.lock || fail "cx.lock has no conflict markers"
    if out="$("$CX" build 2>&1)"; then fail "cx build accepted a conflicted cx.lock"; fi
    expect_contains "$out" "has merge conflicts; run \`cx lock\` to resolve them"
    if out="$("$CX" lock --check 2>&1)"; then fail "cx lock --check accepted a conflicted cx.lock"; fi
    out="$("$CX" lock 2>&1)"
    expect_contains "$out" "Merged lockalpha v1.2.0 from theirs (ours had v1.1.0)"
    expect_contains "$(cat cx.lock)" 'version = "1.2.0"'
    expect_contains "$(cat cx.lock)" 'name = "lockbeta"'
    "$CX" -q lock --check
    git merge --abort
    # With the driver, git merges cx.lock itself.
    git config merge.cx-lock.driver "\"$CX\" lock --merge %O %A %B"
    echo "cx.lock merge=cx-lock" > .gitattributes
    git merge -q b -m merged >/dev/null 2>&1 || fail "the merge driver left a conflict"
    expect_contains "$(cat cx.lock)" 'version = "1.2.0"'
    expect_contains "$(cat cx.lock)" 'name = "lockbeta"'
    "$CX" -q lock --check
    # The driver needs its three files.
    if out="$("$CX" lock --merge 2>&1)"; then fail "cx lock --merge without files succeeded"; fi
    expect_contains "$out" "merge.cx-lock.driver"
)
cd "$WORK"

step "cx new --template: a git template with placeholders, --define, [templates] and --offline"
(
    cd "$WORK"
    mkdir -p tplrepo/service/src
    printf '[template]\ndescription = "Acme service"\nexclude = ["AUTHORS-OF-TEMPLATE.md"]\n\n[placeholders.port]\nprompt = "Port to listen on"\ndefault = "8080"\n' \
        > tplrepo/service/cx-template.toml
    printf '[package]\nname = "{{name}}"\nversion = "0.1.0"\nauthors = {{authors}}\n' > tplrepo/service/cx.toml
    printf '#include <print>\nint main() { std::println("{{name}}/{{id}} listens on {{port}}"); }\n' \
        > tplrepo/service/src/main.cpp
    echo "only for template authors" > tplrepo/service/AUTHORS-OF-TEMPLATE.md
    (cd tplrepo && git init -q && git add -A && git commit -qm template && git tag v1)
    # A git template in a subdirectory, at a tag, with a placeholder from --define.
    "$CX" -q new my-svc --template "${FILE_URL}$WORK/tplrepo?dir=service" --tag v1 --define port=9000 --vcs none \
        </dev/null
    expect_eq "$(cd my-svc && "$CX" -q run 2>/dev/null)" "my-svc/my_svc listens on 9000"
    expect_contains "$(cat my-svc/cx.toml)" 'authors = [{ name = "cx", email = "cx@example.invalid" }]'
    [[ ! -e my-svc/AUTHORS-OF-TEMPLATE.md ]] || fail "an excluded file was copied"
    [[ ! -e my-svc/cx-template.toml ]] || fail "cx-template.toml was copied"
    grep -qx '/target' my-svc/.gitignore || fail ".gitignore doesn't ignore /target"
    # A named template from config.toml, the default value, and --offline from the cache (the ref fetched before).
    export XDG_CONFIG_HOME="$WORK/template-config"
    mkdir -p "$XDG_CONFIG_HOME/cx"
    printf '[templates]\nacme-service = "%s"\n' "${FILE_URL}$WORK/tplrepo?dir=service" > "$XDG_CONFIG_HOME/cx/config.toml"
    "$CX" -q --offline new other-svc --template acme-service --tag v1 --vcs none </dev/null
    expect_eq "$(cd other-svc && "$CX" -q run 2>/dev/null)" "other-svc/other_svc listens on 8080"
    # Placeholders without a value fail without a terminal, and leave nothing behind.
    printf '\n[placeholders.owner]\n' >> tplrepo/service/cx-template.toml
    if out="$("$CX" new third --template tplrepo/service --vcs none </dev/null 2>&1)"; then
        fail "a placeholder without a value was accepted"
    fi
    expect_contains "$out" "--define owner=<VALUE>"
    [[ ! -e third ]] || fail "a failed template left a directory behind"
    # A template whose cx.toml doesn't parse leaves nothing behind either.
    printf 'not toml [' >> tplrepo/service/cx.toml
    if "$CX" -q new fourth --template tplrepo/service --define owner=x --vcs none </dev/null 2>/dev/null; then
        fail "an invalid cx.toml from a template was accepted"
    fi
    [[ ! -e fourth ]] || fail "an invalid template left a directory behind"
    if out="$("$CX" new fifth --template no-such-template 2>&1)"; then fail "an unknown template was accepted"; fi
    expect_contains "$out" "unknown template \`no-such-template\`"
)
cd "$WORK"

step "policy: cx audit checks licenses, sources and denied packages against [policy]"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    # A header-only package with a license (or none).
    licensed() {
        local dir="$WORK/src/$1-1.0.0"
        mkdir -p "$dir/include/$1"
        printf '[package]\nname = "%s"\nversion = "1.0.0"\n' "$1" > "$dir/cx.toml"
        if [[ -n "$2" ]]; then printf 'license = "%s"\n' "$2" >> "$dir/cx.toml"; fi
        printf 'inline int %s_value() { return 1; }\n' "$1" > "$dir/include/$1/$1.hpp"
        publish "$1" 1.0.0 cx "$dir"
    }
    licensed polmit MIT
    licensed polgpl GPL-3.0-only
    licensed polnone ""
    cd "$WORK"
    "$CX" -q new policed --vcs none
    cd policed
    "$CX" -q add polmit
    "$CX" -q add polgpl
    "$CX" -q add polnone --dev
    cat >> cx.toml <<EOF

[policy]
licenses = ["MIT", "Apache-2.0"]
unlicensed = "deny"
sources = ["registry+${FILE_URL}$INDEX"]
EOF
    # Without an advisory database, only the policy is checked.
    if out="$("$CX" audit 2>&1)"; then fail "cx audit passed with a GPL and an unlicensed dependency"; fi
    expect_contains "$out" "only [policy] is checked"
    expect_contains "$out" "denied: polgpl v1.0.0: is licensed \`GPL-3.0-only\`, and \`policy.licenses\` doesn't allow \`GPL-3.0-only\`"
    expect_contains "$out" "denied: polnone v1.0.0 (dev-dependency): has no license"
    expect_contains "$out" "└── polgpl v1.0.0"
    expect_contains "$out" 'license = "GPL-3.0-only"'
    expect_contains "$out" "cx.lock has 2 policy violations"
    [[ "$out" != *"polmit"*"denied"* ]] || fail "the MIT package was denied"
    # Exceptions, and dev = false, make it pass; an exception that allows nothing is reported.
    cat >> cx.toml <<'EOF'
dev = false

[[policy.exception]]
package = "polgpl"
license = "GPL-3.0-only"
reason = "only linked into an internal tool"

[[policy.exception]]
package = "polmit"
license = "MIT"
reason = "not needed"
EOF
    out="$("$CX" audit --policy-only 2>&1)" || fail "cx audit failed after the exceptions: $out"
    expect_contains "$out" "the \`[[policy.exception]]\` for \`polmit\` allows nothing"
    expect_contains "$out" "Checked 2 packages against [policy]"
    # A denied package fails whatever its license, and a source outside the list too.
    perl -0pi -e 's/dev = false/dev = false\ndeny = ["polmit@<2"]/' cx.toml
    if out="$("$CX" audit --policy-only 2>&1)"; then fail "a denied package passed"; fi
    expect_contains "$out" "denied: polmit v1.0.0: is denied by \`policy.deny\` entry \`polmit@<2\`"
    perl -0pi -e 's/deny = \["polmit\@<2"\]\n//; s/sources = \[[^\n]*\]/sources = ["git+https:\/\/example.com\/*"]/' cx.toml
    if out="$("$CX" audit --policy-only 2>&1)"; then fail "a registry outside policy.sources passed"; fi
    expect_contains "$out" "which \`policy.sources\` doesn't allow"
    # The policy never changes cx.lock.
    cp cx.lock cx.lock.before
    "$CX" audit --policy-only >/dev/null 2>&1 || true
    cmp -s cx.lock cx.lock.before || fail "cx audit changed cx.lock"
)
cd "$WORK"

step "reproducible builds: reproducible = true, cx-outputs.sha256 and cx verify --rebuild"
(
    export CX_REGISTRY="${FILE_URL}$INDEX"
    # A compiled registry package whose code embeds its own path.
    dir="$WORK/src/repro_where-1.0.0"
    mkdir -p "$dir/include/repro_where" "$dir/src"
    printf '[package]\nname = "repro_where"\nversion = "1.0.0"\n' > "$dir/cx.toml"
    printf '#pragma once\nconst char* repro_where();\n' > "$dir/include/repro_where/repro_where.hpp"
    printf '#include <repro_where/repro_where.hpp>\nconst char* repro_where() { return __FILE__; }\n' > "$dir/src/where.cpp"
    publish repro_where 1.0.0 cx "$dir"
    cd "$WORK"
    "$CX" -q new reproapp --vcs none
    cd reproapp
    "$CX" -q add repro_where
    printf '#include <repro_where/repro_where.hpp>\n#include <cstdio>\nint main() { std::printf("%%s %%s\\n", repro_where(), __FILE__); }\n' \
        > src/main.cpp
    printf '\n[profile.release]\nreproducible = true\n' >> cx.toml
    out="$("$CX" verify --rebuild --release 2>&1)" ||
        fail "cx verify --rebuild failed (the program prints: $(./target/release/reproapp 2>&1 || true)): $out"
    expect_contains "$out" "[optimized + reproducible]"
    expect_contains "$out" "Verified 1 outputs are the same when built at another path"
    [[ ! -e "../.reproapp-cx-rebuild" ]] || fail "the rebuild's copy was left behind"
    # The binary names neither the project's nor the cache's absolute path, and the hashes are listed.
    out="$(slashes "$(./target/release/reproapp | tr -d '\r')")"
    # GCC keeps the "./" the project maps to; Clang drops it ("src/main.cpp").
    [[ "$out" =~ ^/cx/registry/[^/]+/src/repro_where-1\.0\.0/src/where\.cpp\ (\./)?src/main\.cpp$ ]] ||
        fail "unmapped paths: $out"
    expect_contains "$(cat target/release/cx-outputs.sha256)" "  reproapp"
    # The same with Clang, where it's installed.
    if command -v clang++ >/dev/null && command -v clang >/dev/null && clang_has_std; then
        out="$(CC=clang CXX=clang++ "$CX" verify --rebuild --release 2>&1)" || fail "Clang's builds differ: $out"
    fi
    # A profile without it embeds the absolute paths, so the builds differ.
    if out="$("$CX" verify --rebuild 2>&1)"; then fail "a debug build with __FILE__ was reproducible"; fi
    expect_contains "$out" "profile \`debug\` doesn't set \`reproducible = true\`"
    expect_contains "$out" "differs: reproapp"
    expect_contains "$out" "1 of 1 outputs differ between the two builds"
    # __DATE__ in the package gets -Wdate-time's warning (GCC and Clang).
    if [[ -z "$WINDOWS" ]]; then
        printf '#include <cstdio>\nint main() { std::puts(__DATE__); }\n' > src/main.cpp
        expect_contains "$("$CX" build --release 2>&1)" "Wdate-time"
    fi
)
cd "$WORK"

step "target presets: cx target list/add, cmake-defines, and the Android runner through adb"
if [[ -z "$WINDOWS" ]]; then
(
    cd "$WORK"
    # A fake NDK whose toolchain file only reports what it was given, and a fake adb whose
    # "device" is a directory.
    mkdir -p fakendk/build/cmake fakeadb fakedevice
    printf 'message(STATUS "fake NDK: ${ANDROID_ABI} ${ANDROID_PLATFORM}")\n' > fakendk/build/cmake/android.toolchain.cmake
    cat > fakeadb/adb <<'EOF'
#!/bin/sh
case "$1" in
    push) mkdir -p "$FAKE_DEVICE$(dirname "$3")" && cp "$2" "$FAKE_DEVICE$3" ;;
    shell) shift; sh -c "$(printf '%s ' "$@" | sed "s#/data/local/tmp#$FAKE_DEVICE/data/local/tmp#g")" ;;
    *) exit 1 ;;
esac
EOF
    chmod +x fakeadb/adb
    export FAKE_DEVICE="$WORK/fakedevice" ANDROID_NDK_HOME="$WORK/fakendk" PATH="$WORK/fakeadb:$PATH"
    # cx also reads these, and GitHub's runners point them at a real NDK.
    unset ANDROID_NDK_ROOT ANDROID_NDK
    "$CX" -q new droid --vcs none
    cd droid
    out="$("$CX" target list)"
    expect_contains "$out" "aarch64-linux-android"
    expect_contains "$out" "SDK: $WORK/fakendk"
    "$CX" -q target add aarch64-linux-android --api 26
    expect_contains "$(cat .cx/config.toml)" 'cmake-defines = { ANDROID_ABI = "arm64-v8a", ANDROID_PLATFORM = "android-26" }'
    expect_contains "$(cat .cx/config.toml)" '"__run-android"]'
    if out="$("$CX" target add aarch64-linux-android 2>&1)"; then fail "a second cx target add replaced the first"; fi
    expect_contains "$out" "is already configured"
    # The values reach CMake, and the program runs "on the device", with its arguments and exit code.
    out="$("$CX" -v build --target aarch64-linux-android 2>&1)"
    expect_contains "$out" "-DANDROID_ABI=arm64-v8a"
    expect_contains "$out" "fake NDK: arm64-v8a android-26"
    printf '#include <cstdio>\nint main(int argc, char** argv) { std::printf("%%s\\n", argc > 1 ? argv[1] : "none"); return 3; }\n' \
        > src/main.cpp
    out="$("$CX" -q run --target aarch64-linux-android -- "two words" 2>/dev/null)" && fail "the exit code was lost"
    expect_eq "$out" "two words"
    [[ ! -e "$FAKE_DEVICE/data/local/tmp/cx/droid" ]] || fail "the runner left the program on the device"
    # ctest runs the tests through it too.
    mkdir -p tests
    printf 'int main() { return 0; }\n' > tests/ok.cpp
    "$CX" -q test --target aarch64-linux-android >/dev/null 2>&1 || fail "cx test --target didn't run through adb"
    # Without the SDK, the error names the variable to set.
    if out="$(env -u ANDROID_NDK_HOME "$CX" target add x86_64-linux-android 2>&1)"; then fail "no NDK was accepted"; fi
    expect_contains "$out" "ANDROID_NDK_HOME"
    if out="$("$CX" target add riscv64-unknown-elf 2>&1)"; then fail "an unknown preset was accepted"; fi
    expect_contains "$out" "cx has no preset for \`riscv64-unknown-elf\`"
)
fi
# With a real emsdk (CI installs one), a program and its tests run under Node.
if command -v emcc >/dev/null && command -v node >/dev/null; then
(
    cd "$WORK"
    "$CX" -q new --lib wasmlib --vcs none
    cd wasmlib
    "$CX" -q target add wasm32-unknown-emscripten
    "$CX" -q test --target wasm32-unknown-emscripten >/dev/null 2>&1 || fail "the tests didn't pass under Node"
    printf '#include <cstdio>\nint main() { std::puts("hello from wasm"); }\n' > src/main.cpp
    expect_eq "$("$CX" -q run --target wasm32-unknown-emscripten 2>/dev/null)" "hello from wasm"
)
else
    echo "skipped: Emscripten (no emcc or node)"
fi
cd "$WORK"

step "package metadata: [package.metadata] and [workspace.metadata]"
(
    cd "$WORK"
    "$CX" -q new metapkg --lib --vcs none
    cd metapkg
    edit 's/^\[package\]$/[package]\ndescription = "m"\nlicense = "MIT"/' cx.toml
    printf '\n[package.metadata.cx-bloat]\nignore = ["third_party/*"]\nlimits = { size = 3 }\n' >> cx.toml
    out="$("$CX" metadata 2>&1)"
    [[ "$out" != *"unused manifest key"* ]] || fail "metadata keys were warned about: $out"
    expect_contains "$out" '"metadata":{"cx-bloat":{"ignore":["third_party/*"],"limits":{"size":3}}}'
    expect_contains "$out" '"workspace_metadata":null'
    "$CX" -q package --no-verify
    tar -xzf target/package/metapkg-0.1.0.tar.gz -O metapkg-0.1.0/cx.toml | grep -q 'package.metadata.cx-bloat' ||
        fail "cx package dropped [package.metadata]"
    # A workspace's own table.
    mkdir -p "$WORK/metaws" && cd "$WORK/metaws"
    printf '[workspace]\nmembers = ["one"]\n\n[workspace.metadata.release]\ntag-prefix = "v"\n' > cx.toml
    "$CX" -q new one --lib --vcs none
    expect_contains "$("$CX" metadata 2>/dev/null)" '"workspace_metadata":{"release":{"tag-prefix":"v"}}'
)

step "inspection: cx expand, cx asm and cx debug"
(
    cd "$WORK"
    "$CX" -q new inspect --vcs none
    cd inspect
    printf '[features]\nfast = []\n' >> cx.toml
    printf '#include <cstdio>\nint square_it(int v) { return v * v; }\n#ifdef CX_FEATURE_INSPECT_FAST\nint mode() { return 1; }\n#endif\nint main(int argc, char**) { std::printf("%%d\\n", square_it(argc)); }\n' > src/main.cpp
    out="$("$CX" expand src/main.cpp --features fast 2>/dev/null)"
    expect_contains "$out" "int mode() { return 1; }"
    [[ "$out" != *"#ifdef"* ]] || fail "cx expand left a directive in"
    out="$("$CX" asm src/main.cpp square_it 2>/dev/null)"
    expect_contains "$out" "square_it"
    [[ "$out" != *"main:"* ]] || fail "cx asm printed more than the function asked for"
    if out="$("$CX" asm src/main.cpp no_such_function 2>&1)"; then fail "an unknown function was accepted"; fi
    expect_contains "$out" "no function matches \`no_such_function\`"
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped cx debug on Windows: the stand-in debugger is a shell script)"
        exit 0
    fi
    # A stand-in debugger reports what it was started with, and from where.
    printf '#!/bin/sh\necho "cwd=$(pwd)"\nfor a in "$@"; do echo "arg=$a"; done\n' > "$WORK/stub-gdb"
    chmod +x "$WORK/stub-gdb"
    out="$("$CX" debug --debugger "$WORK/stub-gdb" -- one two 2>/dev/null)"
    expect_contains "$out" "arg=--args"
    expect_contains "$out" "arg=$WORK/inspect/target/debug/inspect"
    expect_contains "$out" $'arg=one\narg=two'
    mkdir -p tests && printf 'int main() { return 0; }\n' > tests/unit.cpp
    cd src
    out="$("$CX" debug --test unit --debugger "$WORK/stub-gdb" -- parser 2>/dev/null)"
    expect_contains "$out" "cwd=$WORK/inspect"
    expect_contains "$out" "cx_test_unit"
    expect_contains "$out" "arg=parser"
)

step "dependency hygiene: --unused-deps and feature combinations"
(
    cd "$WORK"
    mkdir -p hyg/used/include/used hyg/unused/include/unused hyg/app/src
    printf '[package]\nname = "used"\n' > hyg/used/cx.toml
    printf 'inline int used_value() { return 0; }\n' > hyg/used/include/used/used.hpp
    printf '[package]\nname = "unused"\n' > hyg/unused/cx.toml
    printf 'inline int nope() { return 1; }\n' > hyg/unused/include/unused/unused.hpp
    cd hyg/app
    printf '[package]\nname = "app"\n\n[dependencies]\nused = { path = "../used" }\nunused = { path = "../unused" }\n\n[features]\njson = []\nxml = []\nboth = ["json", "xml"]\n' > cx.toml
    printf '#include <used/used.hpp>\n#if defined(CX_FEATURE_APP_JSON) && !defined(CX_FEATURE_APP_XML)\n#error json needs xml\n#endif\nint main() { return used_value(); }\n' > src/main.cpp
    out="$("$CX" check --unused-deps 2>&1)"
    expect_contains "$out" "dependency \`unused\` seems unused by \`app\`"
    [[ "$out" != *"\`used\` seems unused"* ]] || fail "a used dependency was reported"
    printf '\n[package.metadata.cx]\nused-dependencies = ["unused"]\n' >> cx.toml
    expect_contains "$("$CX" check --unused-deps 2>&1)" "every dependency is used"
    # Default and all features build; json alone doesn't, and is reported with its flags.
    "$CX" -q build >/dev/null 2>&1 || fail "the default build failed"
    "$CX" -q build --all-features >/dev/null 2>&1 || fail "the all-features build failed"
    if out="$("$CX" check --each-feature 2>&1)"; then fail "a broken feature set passed"; fi
    expect_contains "$out" "1 of 4 feature sets failed"
    expect_contains "$out" "cx check --no-default-features --features json"
    [[ "$out" != *"--features both"* ]] || fail "a feature that only enables others wasn't folded"
    [[ -d target/cx-features ]] || fail "feature sets weren't built in target/cx-features"
    printf 'skip-feature-sets = [["json"]]\n' >> cx.toml
    out="$("$CX" check --feature-powerset --depth 2 2>&1)" || fail "skip-feature-sets didn't skip: $out"
    if out="$("$CX" check --each-feature --features json 2>&1)"; then fail "--features was accepted with --each-feature"; fi
)

step "firmware: freestanding programs with a linker script, images and sizes; bare-metal presets"
(
    cd "$WORK"
    # The presets find GNU cross compilers in PATH, and say which one to install.
    rm -rf fwpre && "$CX" -q new fwpre --vcs none && cd fwpre
    if ! command -v arm-none-eabi-gcc >/dev/null; then
        if out="$("$CX" target add thumbv7m-none-eabi 2>&1)"; then fail "a preset without its compiler was added"; fi
        expect_contains "$out" "arm-none-eabi-gcc"
    fi
    expect_contains "$("$CX" target list 2>&1)" "thumbv7em-none-eabihf"
    cd "$WORK"
    # A freestanding program for an x86-64 "board" without an OS, which this machine can run:
    # its own _start, its own linker script, raw images next to the ELF file.
    if [[ -z "$WINDOWS" && "$(uname -s)-$(uname -m)" == "Linux-x86_64" ]] && command -v gcc >/dev/null &&
        command -v objcopy >/dev/null; then
        rm -rf fwhost && mkdir -p fwhost/src && cd fwhost
        printf '%s\n' '[package]' 'name = "fwhost"' 'version = "0.1.0"' '' '[build]' \
            'flags = ["-fno-stack-protector"]' 'link-flags = ["-static", "-nostdlib", "-no-pie"]' '' \
            '[target.x86_64-unknown-none-elf]' 'cc = "gcc"' 'cxx = "g++"' \
            'cmake-defines = { CMAKE_SYSTEM_NAME = "Generic", CMAKE_TRY_COMPILE_TARGET_TYPE = "STATIC_LIBRARY" }' '' \
            "[target.'cfg(target_os = \"none\")'.build]" 'freestanding = true' 'linker-script = "memory.x"' \
            'binary-formats = ["elf", "bin", "hex"]' > cx.toml
        printf '%s\n' 'ENTRY(_start)' 'SECTIONS' '{' '    . = 0x400000 + SIZEOF_HEADERS;' \
            '    .text : { *(.text .text.*) }' '    .rodata : { *(.rodata .rodata.*) }' '    . = ALIGN(0x1000);' \
            '    .data : { *(.data .data.*) }' '    .bss : { *(.bss .bss.*) *(COMMON) }' '}' > memory.x
        printf '%s\n' 'namespace {' 'int counter = 3;' 'int zeroed[16];' '} // namespace' '' \
            'extern "C" [[noreturn]] void _start() {' '    zeroed[0] = counter;' \
            '    const long code = zeroed[0] == 3 ? 0 : 1;' \
            '    asm volatile("mov $60, %%eax\n\tmov %0, %%rdi\n\tsyscall" : : "r"(code) : "rax", "rdi");' \
            '    __builtin_unreachable();' '}' > src/main.cpp
        out="$("$CX" build --target x86_64-unknown-none-elf --message-format json 2>&1)" ||
            fail "the freestanding build failed: $out"
        expect_contains "$out" "Size fwhost: text "
        expect_contains "$out" '"reason":"firmware-size"'
        for f in fwhost fwhost.bin fwhost.hex; do
            [[ -s "target/x86_64-unknown-none-elf/debug/$f" ]] || fail "no $f"
        done
        ./target/x86_64-unknown-none-elf/debug/fwhost || fail "the freestanding program failed"
        grep -q -- "-ffreestanding" "$(build_tree target/x86_64-unknown-none-elf/debug)/compile_commands.json" ||
            fail "freestanding code isn't compiled with -ffreestanding"
        # A dependency must say it can be built freestanding.
        "$CX" -q new --lib fwdep --vcs none && "$CX" -q add fwdep --path fwdep >/dev/null 2>&1
        if out="$("$CX" build --target x86_64-unknown-none-elf 2>&1)"; then fail "a hosted dependency was accepted"; fi
        expect_contains "$out" "\`fwdep\` doesn't say it works without a hosted C or C++ library"
        cd "$WORK"
        # In a workspace the settings are the root's, and members needn't say that they are freestanding.
        rm -rf fwws && mkdir fwws && cp -r fwhost fwws/fwhost && rm -rf fwws/fwhost/target fwws/fwhost/cx.lock
        mv fwws/fwhost/memory.x fwws/
        sed -n '/^\[target/,$p' fwhost/cx.toml | sed '/^\[dependencies\]/,$d' > fwws/target.toml
        { printf '[workspace]\nmembers = ["fwhost"]\n\n'; cat fwws/target.toml; } > fwws/cx.toml
        sed -i.bak '/^\[target/,$d; /^\[dependencies\]/,$d' fwws/fwhost/cx.toml
        (cd fwws && "$CX" -q build --target x86_64-unknown-none-elf >/dev/null 2>&1 &&
            [[ -s target/x86_64-unknown-none-elf/debug/fwhost.bin ]] &&
            ./target/x86_64-unknown-none-elf/debug/fwhost) || fail "a workspace's firmware settings weren't used"
        # A registry package whose entry says it needs a hosted library is refused before it is downloaded
        # (the archive doesn't exist), and only in the freestanding build.
        mkdir -p fwindex/ho/st && printf 'dl = "archives/{name}-{version}.tar.gz"\n' > fwindex/config.toml
        printf '[[version]]\nversion = "1.0.0"\nbuild = "cx"\nchecksum = "sha256:%064d"\nfreestanding = false\n' 0 \
            > fwindex/ho/st/hosted
        printf '\n[dependencies]\nhosted = "1"\n' >> fwws/fwhost/cx.toml
        if out="$(cd fwws && CX_REGISTRY="$WORK/fwindex" "$CX" build --target x86_64-unknown-none-elf 2>&1)"; then
            fail "a hosted-only registry package was accepted"
        fi
        expect_contains "$out" "\`hosted 1.0.0\`, which \`fwhost\` depends on, needs a hosted C or C++ library"
        expect_contains "$(CX_REGISTRY="$WORK/fwindex" "$CX" info hosted --message-format json)" '"freestanding":false'
        # QEMU's emulated boards take arguments as `-append "..."` and print a program's semihosting output on
        # stderr: with a stand-in for it, the template's test cases are listed and run one by one.
        printf '%s\n' '#!/bin/sh' 'echo "qemu-system-stub: warning: not a real board" >&2' \
            'echo "Timer with period zero, disabling" >&2' \
            '[ "$1" = "-kernel" ] || exit 9' '[ $# -le 2 ] || [ "$3" = "-append" ] || exit 9' \
            'exec "$2" "$4" >&2' > qemu-system-stub && chmod +x qemu-system-stub
        rm -rf fwcases && "$CX" -q new fwcases --template embedded-cortex-m --vcs none
        printf '\n[target.x86_64-board-linux-gnu]\ncc = "gcc"\ncxx = "g++"\nrunner = ["%s", "-kernel"]\n' \
            "$WORK/qemu-system-stub" >> fwcases/cx.toml
        for backend in ninja cmake; do
            out="$(cd fwcases && CX_BUILD_BACKEND=$backend "$CX" test --target x86_64-board-linux-gnu 2>&1)" ||
                fail "the template's tests failed with the $backend backend: $out"
            expect_contains "$out" "startup/the start-up code prepares memory"
            expect_contains "$out" "startup/static constructors run before main()"
            expect_contains "$out" "Finished 2 passed"
        done
    else
        echo "(skipped the freestanding x86-64 program: needs Linux x86-64 with GCC and objcopy)"
    fi
    # The Cortex-M template builds for the host, and on QEMU when the Arm toolchain is here.
    rm -rf blinky && "$CX" -q new blinky --template embedded-cortex-m --vcs none
    grep -q 'linker-script = "memory.x"' blinky/cx.toml || fail "the template has no linker script"
    (cd blinky && "$CX" -q build >/dev/null 2>&1) || fail "the Cortex-M template doesn't build for the host"
    out="$(cd blinky && "$CX" test 2>&1)" || fail "the Cortex-M template's tests fail on the host: $out"
    if command -v arm-none-eabi-gcc >/dev/null && command -v qemu-system-arm >/dev/null; then
        cd blinky
        unset CC CXX # they would win over the preset's cross compiler
        "$CX" -q target add thumbv7m-none-eabi >/dev/null 2>&1 || fail "cx target add thumbv7m-none-eabi failed"
        out="$("$CX" run --target thumbv7m-none-eabi 2>&1)" || fail "blinky didn't run on QEMU: $out"
        [[ -s target/thumbv7m-none-eabi/debug/blinky.bin ]] || fail "no blinky.bin"
        for backend in ninja cmake; do
            out="$(CX_BUILD_BACKEND=$backend "$CX" test --target thumbv7m-none-eabi 2>&1)" ||
                fail "blinky's tests failed on QEMU with the $backend backend: $out"
            expect_contains "$out" "startup/static constructors run before main()"
            expect_contains "$out" "Finished 2 passed"
        done
        cd "$WORK"
    else
        echo "(skipped blinky on QEMU: needs arm-none-eabi-gcc and qemu-system-arm)"
    fi
)
cd "$WORK"

step "plain CMake projects: cx cmake-provider and cx init --cmake-preset"
(
    cd "$WORK"
    mkdir -p cmakeprov/lib/include/provlib cmakeprov/app/src
    printf '[package]\nname = "provlib"\nversion = "2.1.0"\n' > cmakeprov/lib/cx.toml
    printf 'inline int provlib_value() { return 42; }\n' > cmakeprov/lib/include/provlib/provlib.hpp
    cd cmakeprov/app
    cat > CMakeLists.txt <<'EOT'
cmake_minimum_required(VERSION 3.25)
project(bigapp CXX)
find_package(provlib REQUIRED)
find_package(Threads)
message(STATUS "provlib ${provlib_FOUND} ${provlib_VERSION}; Threads ${Threads_FOUND}")
add_executable(bigapp src/main.cpp)
target_link_libraries(bigapp PRIVATE provlib::provlib)
EOT
    printf '#include <provlib/provlib.hpp>\n#include <cstdio>\nint main() { std::printf("%%d\\n", provlib_value()); }\n' > src/main.cpp
    "$CX" -q init --cmake-preset
    expect_contains "$(cat cx.toml)" 'build = "cmake"'
    expect_contains "$(cat CMakePresets.json)" '"name": "cx"'
    [[ -f cx-provider.cmake ]] || fail "no cx-provider.cmake"
    edit 's/^\[dependencies\]$/[dependencies]\nprovlib = { path = "..\/lib" }/' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "cx build built a build = \"cmake\" package"; fi
    expect_contains "$out" "cmake --preset cx"
    provider="$(slashes "$("$CX" cmake-provider 2>/dev/null | tr -d '\r')")"
    expect_eq "$provider" "$WORK/cmakeprov/app/target/cx/provider/provider.cmake"
    out="$(cmake -S . -B build -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES="$provider" 2>&1)"
    expect_contains "$out" "provlib TRUE 2.1.0; Threads TRUE"
    cmake --build build >/dev/null 2>&1 || fail "the CMake project didn't build"
    program=build/bigapp
    # Visual Studio's generator puts it below the configuration's directory.
    [[ -n "$WINDOWS" ]] && program="$(find build -name bigapp.exe | head -n 1)"
    expect_eq "$("$program")" "42"
    # A changed cx.toml makes the next configure run cx again.
    printf '\n[package.metadata.note]\nx = 1\n' >> cx.toml
    expect_contains "$(cmake -S . -B build 2>&1)" "running \`cx cmake-provider\`"
    # The preset works from a fresh checkout, with this cx first in PATH.
    rm -rf target build
    PATH="$(dirname "$CX"):$PATH" cmake --preset cx >/dev/null 2>&1 || fail "cmake --preset cx failed"
    # A second --cmake-preset leaves the preset alone.
    expect_contains "$("$CX" init --cmake-preset 2>&1)" "already has a \`cx\` preset"
)

step "Conan and xmake dependencies with stand-in tools"
(
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped on Windows: the stand-in tools are shell scripts)"
        exit 0
    fi
    cd "$WORK"
    mkdir -p stubtools
    # A stand-in Conan 2: logs its command line, writes CMakeDeps-like package files and a lockfile.
    cat > stubtools/conan <<'EOT'
#!/bin/sh
echo "conan $*" >> "$STUB_LOG"
[ "$1" = "--version" ] && { echo "Conan version 2.35.0"; exit 0; }
[ "$1" = "install" ] || exit 0
dir=$2; out=""; lockout=""
for a in "$@"; do case "$a" in --output-folder=*) out=${a#--output-folder=};; --lockfile-out=*) lockout=${a#--lockfile-out=};; esac; done
mkdir -p "$out/include"
sed -n '/\[requires\]/,/^$/p' "$dir/conanfile.txt" | grep / | while read -r ref; do
  name=${ref%%/*}
  printf 'inline int %s_value() { return 7; }\n' "$name" > "$out/include/$name.h"
  printf 'add_library(%s::%s INTERFACE IMPORTED)\nset_target_properties(%s::%s PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "%s/include")\n' "$name" "$name" "$name" "$name" "$out" > "$out/$name-config.cmake"
done
# The lockfile lists every requirement, plus a zlib that openssl would bring along.
if [ -n "$lockout" ]; then
  refs=$(sed -n '/\[requires\]/,/^$/p' "$dir/conanfile.txt" | grep / | sed 's/.*/"&#0", /' | tr -d '\n')
  printf '{"version": "0.5", "requires": [%s"zlib/1.3.1#0"]}\n' "$refs" > "$lockout"
fi
exit 0
EOT
    # A stand-in xmake, called as `xmake lua private.xrepo <command> ... <spec>`.
    cat > stubtools/xmake <<'EOT'
#!/bin/sh
echo "xmake $*" >> "$STUB_LOG"
[ "$1" = "--version" ] && { echo "xmake v3.1.3"; exit 0; }
shift 2; cmd=$1; shift
for a in "$@"; do last=$a; done
name=${last%% *}; dir="$STUB_ROOT/$name"
case "$cmd" in
  install) mkdir -p "$dir/include"; printf 'inline int %s_x() { return 3; }\n' "$name" > "$dir/include/$name.h" ;;
  fetch) printf '[{"version":"3.4","includedirs":["%s/include"],"syslinks":["m"],"defines":["XR_%s=1"]}]\n' "$dir" "$name" ;;
esac
EOT
    chmod +x stubtools/conan stubtools/xmake
    export CX_CONAN="$WORK/stubtools/conan" CX_XMAKE="$WORK/stubtools/xmake" STUB_LOG="$WORK/stub.log" \
        STUB_ROOT="$WORK/xrepo-packages"
    "$CX" -q new foreignpkgs --vcs none
    cd foreignpkgs
    printf 'openssl = { conan = "openssl/3.3.2", options = ["no_deprecated=True"] }\nglfw = { xmake = "glfw", version = "3.4", options = ["wayland=true"] }\n' >> cx.toml
    printf '#include <openssl.h>\n#include <glfw.h>\n#include <cstdio>\nint main() { std::printf("%%d\\n", openssl_value() + glfw_x() + XR_glfw); }\n' > src/main.cpp
    expect_eq "$("$CX" -q run 2>/dev/null)" "11"
    log="$(cat "$STUB_LOG")"
    expect_contains "$log" "-s:h build_type=Debug -s:h compiler.cppstd=23"
    expect_contains "$log" "lua private.xrepo install -y -p "
    expect_contains "$log" "-m debug -k static --configs=wayland=true glfw 3.4"
    expect_contains "$(cat target/conan/debug/conanfile.txt)" "openssl/*:no_deprecated=True"
    expect_contains "$(cat cx-xmake.lock)" 'version = "3.4"'
    [[ -f cx-conan.lock ]] || fail "no cx-conan.lock"
    ! grep -q "openssl\|glfw" cx.lock || fail "cx.lock mentions Conan or xmake packages"
    # Warm: neither tool runs, offline and locked work.
    rm -f "$STUB_LOG"
    "$CX" -q build --offline --locked >/dev/null 2>&1 || fail "a warm build needed the tools"
    [[ ! -e "$STUB_LOG" ]] || fail "a warm build ran Conan or xrepo: $(cat "$STUB_LOG")"
    # A changed option needs xrepo: not offline, not --locked.
    edit 's/wayland=true/wayland=false/' cx.toml
    if out="$("$CX" build --offline 2>&1)"; then fail "an offline build installed packages"; fi
    expect_contains "$out" "\`glfw\` need to be installed"
    if out="$("$CX" build --locked 2>&1)"; then fail "--locked accepted a lockfile change"; fi
    expect_contains "$out" "cx-xmake.lock"
    "$CX" -q build >/dev/null 2>&1 || fail "the build after the change failed"
    expect_contains "$(cat cx-xmake.lock)" 'wayland=false'
    # cx update forgets the pins.
    "$CX" -q update >/dev/null 2>&1
    [[ ! -e cx-xmake.lock && ! -e cx-conan.lock ]] || fail "cx update kept the Conan or xmake pins"
    # cx add writes the declarations.
    "$CX" -q add zlib --conan zlib/1.3.1 >/dev/null 2>&1 || true
    expect_contains "$(cat cx.toml)" 'zlib = { conan = "zlib/1.3.1" }'
    expect_contains "$("$CX" tree 2>/dev/null)" "(conan: openssl/3.3.2)"
)
cd "$WORK"

step "A library from Conan and from cx's registry: the warning and the root's override"
(
    if [[ -n "$WINDOWS" ]]; then
        echo "(skipped on Windows: the stand-in Conan is a shell script)"
        exit 0
    fi
    cd "$WORK"
    export CX_REGISTRY="${FILE_URL}$INDEX" CX_CONAN="$WORK/stubtools/conan" CX_XMAKE="$WORK/stubtools/xmake" \
        STUB_LOG="$WORK/stub.log" STUB_ROOT="$WORK/xrepo-packages"
    # A registry zlib, and a registry package that needs zlib ^1.3.
    mkdir -p src/zlib-1.3.0/include src/squish-1.0.0/include
    printf '[package]\nname = "zlib"\nversion = "1.3.0"\n' > src/zlib-1.3.0/cx.toml
    printf 'inline int zlib_value() { return 1; }\n' > src/zlib-1.3.0/include/zlib.h
    printf '[package]\nname = "squish"\nversion = "1.0.0"\n[dependencies]\nzlib = "^1.3"\n' > src/squish-1.0.0/cx.toml
    printf '#include <zlib.h>\ninline int squish() { return zlib_value() * 10; }\n' > src/squish-1.0.0/include/squish.h
    publish zlib 1.3.0 cx "$WORK/src/zlib-1.3.0"
    publish squish 1.0.0 cx "$WORK/src/squish-1.0.0" zlib=^1.3
    "$CX" -q new twocopies --vcs none
    cd twocopies
    printf 'squish = "1"\nopenssl = { conan = "openssl/3.3.2" }\n' >> cx.toml
    printf '#include <squish.h>\n#include <cstdio>\nint main() { std::printf("%%d\\n", squish()); }\n' > src/main.cpp
    # Conan's openssl brings a zlib along: two copies, and the fix.
    out="$("$CX" build 2>&1)" || fail "the build with two zlibs failed: $out"
    expect_contains "$out" "\`zlib\` may be linked twice: \`zlib\` 1.3.0 from the registry, and \`zlib/1.3.1\` from Conan"
    expect_contains "$out" "add \`zlib = { conan = \"zlib/1.3.1\" }\` to the root's cx.toml"
    expect_eq "$("$CX" -q run 2>/dev/null)" "10"
    # A range can't override: the error says to use an exact version.
    printf 'zlib = { conan = "zlib/[>=1.3 <2]" }\n' >> cx.toml
    if out="$("$CX" lock 2>&1)"; then fail "a Conan range replaced the registry's zlib"; fi
    expect_contains "$out" "declare it in the root's cx.toml with an exact version"
    # An exact version that squish's ^1.3 doesn't allow: the solver says why.
    edit 's|zlib/\[>=1.3 <2\]|zlib/1.2.13|' cx.toml
    if out="$("$CX" lock 2>&1)"; then fail "zlib 1.2.13 satisfied ^1.3"; fi
    expect_contains "$out" "comes from the root's \`conan+zlib/1.2.13\`, which overrides every other declaration"
    # The override: everyone gets Conan's zlib, which stays out of cx.lock; no warning any more.
    edit 's|zlib/1.2.13|zlib/1.3.1|' cx.toml
    out="$("$CX" build 2>&1)" || fail "the build with Conan's zlib for everyone failed: $out"
    [[ "$out" != *"linked twice"* ]] || fail "the override still warns: $out"
    expect_eq "$("$CX" -q run 2>/dev/null)" "70"
    ! grep -q 'name = "zlib"' cx.lock || fail "cx.lock records the overridden zlib: $(cat cx.lock)"
    grep -q 'name = "squish"' cx.lock || fail "cx.lock lost squish"
    expect_contains "$("$CX" tree 2>/dev/null)" "zlib (conan: zlib/1.3.1)"
    "$CX" -q build --locked --offline >/dev/null 2>&1 || fail "the locked, offline build with the override failed"
)
cd "$WORK"

step "resources: [[resource]] files next to the programs, resource_dir(), cx install and a dependency's files"
(
    cd "$WORK"
    EXE=""
    [[ -n "$WINDOWS" ]] && EXE=.exe
    rm -rf resapp resdata && "$CX" -q new resapp --vcs none && "$CX" -q new resdata --lib --vcs none
    mkdir -p resdata/data resapp/assets/fonts resapp/fixtures
    echo "theme: dark" > resdata/data/theme.txt
    printf '\n[[resource]]\nfiles = ["data/*"]\n' >> resdata/cx.toml
    printf '#pragma once\n#include <string>\nnamespace resdata {\nstd::string theme();\n}\n' > resdata/include/resdata/resdata.hpp
    cat > resdata/src/resdata.cpp <<'EOF'
#include <resdata/resdata.hpp>
#include <resdata/resources.hpp>

#include <fstream>
#include <string>

namespace resdata {
std::string theme() {
    std::ifstream in{resource_dir() / "theme.txt"};
    std::string line;
    std::getline(in, line);
    return line;
}
} // namespace resdata
EOF
    rm -rf resdata/tests
    cd resapp
    echo "Hello from a resource" > assets/greeting.txt
    echo "font" > assets/fonts/mono.ttf
    echo "fixture" > fixtures/input.txt
    edit 's|^\[dependencies\]|[dependencies]\nresdata = { path = "../resdata" }|' cx.toml
    printf '\n[[resource]]\nfiles = ["assets/**"]\nto = "assets"\n\n[[resource]]\nfiles = ["fixtures/*"]\ntargets = ["test:reads"]\n' >> cx.toml
    cat > src/main.cpp <<'EOF'
#include <resapp/resources.hpp>
#include <resdata/resdata.hpp>

#include <fstream>
#include <iostream>
#include <string>

int main() {
    std::ifstream in{resapp::resource_dir() / "assets" / "greeting.txt"};
    std::string line;
    std::getline(in, line);
    std::cout << line << " (" << resdata::theme() << ")\n";
}
EOF
    mkdir -p tests
    cat > tests/reads.cpp <<'EOF'
#include <resapp/resources.hpp>

#include <filesystem>

int main() {
    const auto dir = resapp::resource_dir();
    return std::filesystem::exists(dir / "input.txt") && std::filesystem::exists(dir / "assets" / "greeting.txt") ? 0
                                                                                                                   : 1;
}
EOF
    expect_eq "$("$CX" -q run 2>/dev/null)" "Hello from a resource (theme: dark)"
    [[ -f target/debug/assets/fonts/mono.ttf ]] || fail "the nested resource wasn't copied: $(ls -R target/debug)"
    [[ -f target/debug/resdata/theme.txt ]] || fail "the dependency's resource isn't in its own directory"
    [[ ! -f target/debug/input.txt ]] || fail "the test's fixture was copied next to the binary"
    "$CX" -q test >/dev/null 2>&1 || fail "the test didn't find its resources"
    # A changed resource is copied again, without relinking the program.
    program="target/debug/resapp$EXE"
    before="$(cksum < "$program")"
    sleep 1
    echo "Changed greeting" > assets/greeting.txt
    expect_eq "$("$CX" -q run 2>/dev/null)" "Changed greeting (theme: dark)"
    expect_eq "$(cksum < "$program")" "$before"
    # Installed: the files go to share/<package>/ and the program finds them from anywhere.
    "$CX" -q install --root "$WORK/resprefix" >/dev/null 2>&1 || fail "cx install failed"
    [[ -f "$WORK/resprefix/share/resapp/assets/greeting.txt" && -f "$WORK/resprefix/share/resdata/theme.txt" ]] ||
        fail "cx install left out resources: $(find "$WORK/resprefix" -type f)"
    expect_eq "$(cd / && "$WORK/resprefix/bin/resapp$EXE")" "Changed greeting (theme: dark)"
    # <PACKAGE>_RESOURCE_DIR moves them.
    mkdir -p "$WORK/resmoved/assets" && echo "Moved" > "$WORK/resmoved/assets/greeting.txt"
    expect_eq "$(RESAPP_RESOURCE_DIR="$WORK/resmoved" "$WORK/resprefix/bin/resapp$EXE")" "Moved (theme: dark)"
    "$CX" -q uninstall resapp --root "$WORK/resprefix" >/dev/null 2>&1 || fail "cx uninstall failed"
    [[ ! -e "$WORK/resprefix/share/resapp" ]] || fail "cx uninstall left the resources"
    # A cx dist archive keeps them next to the program.
    if [[ -z "$WINDOWS" ]]; then
        printf '\n[dist]\n' >> cx.toml
        "$CX" -q dist >/dev/null 2>&1 || fail "cx dist failed"
        mkdir -p unpacked && tar -xzf target/dist/resapp-0.1.0-*.tar.gz -C unpacked
        expect_eq "$(cd / && "$WORK"/resapp/unpacked/resapp-0.1.0-*/resapp)" "Changed greeting (theme: dark)"
    fi
    # cx package keeps resources that `exclude` would drop.
    edit 's|^\[package\]|[package]\nexclude = ["data/*"]|' ../resdata/cx.toml
    expect_contains "$(cd ../resdata && "$CX" package --list 2>/dev/null)" "data/theme.txt"
    # The Ninja backend copies them the same way, and installs them too.
    if command -v ninja >/dev/null && [[ -z "$WINDOWS" ]]; then
        rm -rf target
        expect_eq "$(CX_BUILD_BACKEND=ninja "$CX" -q run 2>/dev/null)" "Changed greeting (theme: dark)"
        [[ -f target/debug/cx-ninja/build.ninja ]] || fail "resources sent the build to CMake"
        [[ -f target/debug/assets/fonts/mono.ttf && -f target/debug/resdata/theme.txt ]] ||
            fail "the Ninja backend didn't copy the resources: $(ls -R target/debug | head -20)"
        CX_BUILD_BACKEND=ninja "$CX" -q test >/dev/null 2>&1 || fail "the test didn't find its resources (Ninja)"
        CX_BUILD_BACKEND=ninja "$CX" -q install --root "$WORK/resprefix-ninja" >/dev/null 2>&1 ||
            fail "cx install failed (Ninja)"
        [[ -f "$WORK/resprefix-ninja/share/resapp/assets/greeting.txt" ]] || fail "the Ninja install left out resources"
    fi
    # Two files at one place are an error naming both entries.
    printf '\n[[resource]]\nfiles = ["fixtures/input.txt"]\nto = "assets"\n' >> cx.toml
    mv fixtures/input.txt fixtures/greeting.txt && edit 's|fixtures/input.txt|fixtures/greeting.txt|' cx.toml
    if out="$("$CX" build 2>&1)"; then fail "two resources at one place built"; fi
    expect_contains "$out" "both put a file at \`assets/greeting.txt\`"
)
cd "$WORK"

step "cx why for build settings: --flag, --define, --toolchain and --source"
(
    cd "$WORK"
    rm -rf whyapp && "$CX" -q new whyapp --vcs none && cd whyapp
    printf '\n[features]\ndefault = ["tls"]\ntls = []\n\n[profile.asan]\ninherits = "debug"\nsanitizers = ["address"]\n\n[profile.ci]\ninherits = "asan"\ndefines = ["CI_BUILD=1"]\n' >> cx.toml
    asan_line="$(grep -n '^sanitizers' cx.toml | cut -d: -f1)"
    ci_line="$(grep -n '^inherits = "asan"' cx.toml | cut -d: -f1)"
    out="$("$CX" why --profile ci --flag -fsanitize=address 2>&1)" || fail "cx why --flag failed: $out"
    expect_contains "$out" "set by [profile.asan] sanitizers = [\"address\"]  (cx.toml:$asan_line)"
    expect_contains "$out" "inherited by [profile.ci] inherits = \"asan\"  (cx.toml:$ci_line)"
    expect_contains "$out" "applies to: every package (members and dependencies)"
    expect_contains "$("$CX" why --release --define NDEBUG 2>&1)" "chosen by profile \`release\`"
    expect_contains "$("$CX" why --define CX_FEATURE_WHYAPP_TLS 2>&1)" "enabled by its own feature \`default\`"
    if out="$("$CX" why --define NOT_DEFINED_ANYWHERE 2>&1)"; then fail "an unknown define was explained"; fi
    expect_contains "$out" "no setting of this build (profile \`debug\`) adds the define"
    # The environment wins, and says what it overrides (Windows has no gcc and cc to name).
    if [[ -z "$WINDOWS" ]]; then
        mkdir -p .cx && printf '[toolchain]\ncc = "cc"\n' > .cx/config.toml
        out="$(CC=gcc "$CX" why --toolchain 2>&1)" || fail "cx why --toolchain failed: $out"
        expect_contains "$out" "chosen by CC=gcc  (environment)"
        expect_contains "$out" "overrides toolchain.cc = \"cc\"  (.cx/config.toml:2)"
        rm -rf .cx
    fi
    # --source: before a build without, after it with the command line.
    expect_contains "$("$CX" why --source src/main.cpp 2>&1)" "compiled by the binary \`whyapp\` of \`whyapp\`"
    "$CX" -q build >/dev/null 2>&1 || fail "the build failed"
    expect_contains "$("$CX" why --source src/main.cpp 2>&1)" "command ($(build_tree target/debug)/compile_commands.json):"
    json="$("$CX" why --define CX_FEATURE_WHYAPP_TLS --message-format json 2>/dev/null | sed -n 1p)"
    expect_contains "$json" '"reason":"why-setting"'
    expect_contains "$json" '"location":"cx.toml:'
    # One question at a time.
    if out="$("$CX" why whyapp --toolchain 2>&1)"; then fail "cx why took two questions"; fi
    expect_contains "$out" "one thing at a time"
)
cd "$WORK"

if [[ -n "$KEEP_GOING" && ${#FAILED_STEPS[@]} -gt 0 ]]; then exit 1; fi
printf '\nall e2e checks passed\n'

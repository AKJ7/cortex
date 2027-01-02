/**
 * @file command_docs.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The long descriptions of the commands, in the Markdown subset of `cli/markup`.
 *
 * Links are relative to `docs/src/reference/` (where the commands reference is), and `#cx-<name>`
 * names another command's section of it. A description never repeats the command's summary,
 * which is printed before it, nor its options, which are listed after it.
 */
#include "cx/cli/command_docs.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::cli::command_docs {

namespace {

// clang-format off
const std::map<std::string_view, std::string_view>& table() {
    static const std::map<std::string_view, std::string_view> docs{
// --- creating packages -----------------------------------------------------
{"new", R"md(
Writes `cx.toml`, a `src/main.cpp` (or with `--lib`, a library's `include/`, `src/` and `tests/`)
and a `.gitignore` that ignores `/target`. It runs `git init` unless `--vcs none` is given or the
directory is already inside a git work tree, fills `package.authors` from git as `--author-from`
says, and never overwrites a file. `cx init` does the same in an existing directory.

With `--template`, the package starts from a template instead: a directory, a git URL, a name from
`[templates]` in the configuration, or one of cx's own (`embedded-cortex-m`, see
[Bare-metal targets](../embedded.md)). Its placeholders take their values from `--define`, else a
prompt on a terminal, else their defaults. See
[Project templates](../getting-started.md#project-templates).
)md"},
{"init", R"md(
Like `cx new`, in an existing directory (default: `.`); it never overwrites files.

- **`--from`** drafts cx.toml from the project's `CMakeLists.txt` and `vcpkg.json` without running
  anything: what can't be translated faithfully becomes a note, never a guess. See
  [Importing an existing project](../importing.md).
- **`--cmake-preset`** keeps the CMake build and gets cx.toml's dependencies from cx: it writes a
  cx.toml with `build = "cmake"` (if there is none), `cx-provider.cmake` and a `cx` preset in
  `CMakePresets.json`. See [Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).
)md"},

// --- building and running --------------------------------------------------
{"build", R"md(
Output goes to `target/<profile>/` (`target/<TRIPLE>/<profile>/` with `--target`). On a terminal,
the build's output becomes a progress bar with the compilers' diagnostics and a count of warnings;
`-v` shows everything. See [Profiles](../profiles.md) and [Build output and JSON](../output.md).
)md"},
{"check", R"md(
Compiles for errors only (`-fsyntax-only`, MSVC `/Zs`), without generating code or linking. CUDA
files compiled by nvcc, which has no syntax-only mode, are compiled to a throwaway object instead.
See [cx check](../dev-tools.md#cx-check).
)md"},
{"expand", R"md(
Prints the file on stdout, with the build's exact flags and defines (`CX_FEATURE_*` included) from
`compile_commands.json`. See [cx expand and cx asm](../dev-tools.md#cx-expand-and-cx-asm).
)md"},
{"asm", R"md(
Prints the assembly without the assembler's bookkeeping, or only the functions whose demangled
name (or symbol) contains `FILTER`. `--release` shows optimized code. See
[cx expand and cx asm](../dev-tools.md#cx-expand-and-cx-asm).
)md"},
{"debug", R"md(
Starts the program `cx run` would run (or `--bin`, `--example`, `--test <NAME>`) with `ARGS`.
Programs run in the current directory, test programs in their package's directory, as `cx test`
runs them. The default debugger is LLDB for Clang and on macOS, Visual Studio's for MSVC, and GDB
otherwise. See [cx debug](../dev-tools.md#cx-debug).
)md"},
{"run", R"md(
With a C or C++ `SCRIPT` (`--script` for any other name), builds and runs that single-file program
with its embedded manifest; see [Single-file programs](../scripts.md). Otherwise it builds the
package and runs one of its binaries with `ARGS`. The exit code is the program's.

As in Cargo, `--bin` or `--example` without a name lists the binaries or examples (and exits with
an error), and so does a name that doesn't exist. With several binaries and neither `--bin` nor
`package.default-run`, `cx run` fails and lists them.

```console
$ cx run --example
error: `--example` takes the name of an example; available examples: wc
$ cx run --example wc -- --verbose
```
)md"},
{"test", R"md(
Runs the test programs through `ctest`, then prints a summary:
`Finished 12 passed, 1 failed (core/parser), 1 timed out (net/http)`. By default it stops at the
first failed program (the rest count as "not run"). `ARGS` go to `ctest`, for everything cx
doesn't wrap.

`FILTER` picks the tests whose name contains it. In a workspace with several members, tests are
called `<member>/<stem>`; inside a member's directory (or with `-p`), `FILTER` and `--test` match
the stem. A `FILTER` or `--test` that matches nothing is an error that lists the tests there are.

With a `[test] framework` (see [Test cases](../testing.md#test-cases)), each case of a test program
is a test of its own, called `<program>/<case>` (`<member>/<program>/<case>` in a workspace with
several members): `FILTER`, `--exact`, `--list`, `--timeout`, the summary and the JSON messages all
work per case, and `--test <program>` runs every case of the program.

Failed tests end with `error: 2 tests failed; run one again with ...` and exit code 7, whatever
ctest's own code was. With `--message-format json`, each test adds `test-started` and
`test-finished` [messages](../output.md), and ctest's output goes to stderr.

```console
$ cx test parser                  # tests whose name contains "parser"
$ cx test --test parser_tests     # exactly this program (with a framework: all its cases)
$ cx test "parser: rejects tabs"  # with a framework: cases whose name contains this
$ cx test --no-fail-fast --timeout 60 --junit target/junit.xml
$ cx test --coverage --report lcov --output coverage.info
```
)md"},
{"bench", R"md(
Runs each benchmark with `ARGS`. cx doesn't prescribe a benchmark framework: a benchmark is a
program. The exit code is the first non-zero one.

For benches whose framework cx can read (Google Benchmark, nanobench or Catch2; see
[Benchmark baselines](../testing.md#benchmark-baselines)), cx can also store the results and
compare later runs with them. With `--message-format json`, each benchmark adds a `bench-result`
[message](../output.md), and the benches' output goes to stderr.

```console
$ cx bench --save-baseline main
$ git switch my-change
$ cx bench --baseline main --threshold 3%
Benchmark                      main         now          change
parse/small                    1.21 µs      1.18 µs       -2.5%   (within noise)
parse/large                    84.0 µs      97.3 µs      +15.8%   slower
error: 1 benchmark got slower than the 3% threshold: parse/large (+15.8%)
```
)md"},
{"watch", R"md(
Runs the command again when the files change during a run. With neither `-x` nor a command, it
runs `cx check`. See [Formatting, linting and documentation](../dev-tools.md#cx-watch).
)md"},
{"fuzz", R"md(
Builds into `target/fuzz/` with the `fuzz` profile (or another one built on it). Crashes are
written to `target/fuzz/artifacts/<NAME>/`, new inputs to `target/fuzz/corpus/<NAME>/` (the seeds
in `fuzz/corpus/<NAME>/` stay as they are). The exit code is libFuzzer's. See
[Coverage and fuzzing](../testing.md#fuzzing).
)md"},
{"clean", R"md(
Without options, deletes `target/`. `--release`, `--debug` or `--profile <NAME>` delete only one
profile's directory. `--gc` deletes only stale directories: profiles no longer in `cx.toml`, and
`--target` triples not built for 90 days.
)md"},
{"cache", R"md(
See [Build caches](../build-cache.md#cleaning-up-the-cache).
)md"},

// --- dependencies ------------------------------------------------------------
{"add", R"md(
With no source option, it adds a registry dependency. Without a requirement, it writes
`"^<resolved version>"`. Then it resolves again; if that fails, cx.toml is left as it was.

Adding a dependency that already exists replaces its entry. A dependency declared in another
section (say, a platform's) must be removed first. On `cx add`, `--package` and `--features` are
the dependency's `find_package` name and features, not the workspace member and the package's
features.
)md"},
{"remove", R"md(
Then it resolves again. A platform-specific dependency is removed from its `[target.*]` section.
)md"},
{"update", R"md(
Resolves again, ignoring the locked versions of the packages named (default: all of them), and
writes `cx.lock`. It also forgets the pinned versions of [Conan and xmake](../dependencies.md#conan)
packages (`cx-conan.lock`, `cx-xmake.lock`), which the next build pins again. Options may come
before or after the package names. See [Updating](../lockfile.md#updating).
)md"},
{"upgrade", R"md(
Raises the registry requirements in `cx.toml` to the newest compatible releases (`fmt = "^10.1"` to
`"^10.2.1"`), keeping each operator and the rest of the file, then resolves again and writes
`cx.lock`. If resolving fails, every `cx.toml` is restored. Pinned (`=1.2.3`) and bounded
(`>=1, <2`) requirements change only when named. `cx update --upgrade` is the same command. See
[Upgrading requirements](../dependencies.md#upgrading-requirements).
)md"},
{"lock", R"md(
A `cx.lock` with merge-conflict markers is resolved: every version either side pinned is preferred
(see [merge conflicts](../lockfile.md#merge-conflicts)). `--merge` is git's merge driver for
cx.lock (`cx lock --merge %O %A %B`): it merges entry by entry and never resolves.
)md"},
{"search", R"md(
Prints the matches as lines to paste into `[dependencies]`, best first: the exact name, then names
that start with `QUERY`, names that contain it, and descriptions that contain it. Case and `-`/`_`
don't matter; `cx search ""` lists every package. With `--registry <NAME>`, the lines name that
registry (`fmt = { version = "11.1.4", registry = "corp" }`). With `--message-format json`, it writes one
`search-result` message per package.

```console
$ cx search json
json = "3.11.3"           # JSON for modern C++
json_schema = "2.3.0"
rapidjson = "1.1.0"       # A fast JSON parser
```

The registry needs a `search.toml` or a search API; see [Search](../registries.md#search).
)md"},
{"info", R"md(
Shows one version of a package: description, license, language standard, whether it's a cx
package or plain CMake (and whether it runs build scripts), CMake targets, the archive's URL,
features, dependencies, and every version (yanked ones marked). Without `@REQ`, the newest version
that isn't yanked (releases before pre-releases); `@1.2.3` is that exact version, `@^1` the newest
matching one. With `--message-format json`, it writes one `package-info` message (with `--usage`:
one `usage` message).

A package with CUDA or HIP sources shows `gpu: cuda` (or `hip`): building it needs that toolkit,
unless its GPU code is behind a feature (see [GPU code](../gpu.md)).
)md"},
{"outdated", R"md(
Changes nothing (`cx.lock` included):

```
Name     Locked   Compatible   Latest   Kind
fmt      11.0.2   11.1.4       12.0.0   normal
catch2   3.5.0    3.5.0        3.7.1    dev
```

- **Locked:** the version in `cx.lock` (`-` if it isn't locked yet).
- **Compatible:** what `cx update` would pick: the same resolution, ignoring `cx.lock`, so the
  requirements in cx.toml, standards and pre-release rules all apply.
- **Latest:** the newest version in the registry that isn't yanked (and not a pre-release, unless
  one is in use). Getting it may need a change to `cx.toml`.
- **Held back:** only with `[resolver] exclude-newer` or `cooldown`: the newest version they leave
  out, when it is newer than the compatible one (see
  [Resolving as of a date](../dependencies.md#resolving-as-of-a-date)). JSON messages carry it as
  `held_back`.
- **Kind:** `normal`, `build` or `dev`, and `transitive` for packages below the direct
  dependencies.

Dependencies that are up to date are left out; when all are, cx says so. Git, path, system and
vcpkg dependencies have no registry versions to compare with and aren't shown. In a workspace, a
`Member` column says whose dependency it is. With `--message-format json`, it writes one
`outdated-dependency` message per registry dependency, including the up-to-date ones.
)md"},
{"tree", R"md(
Shows versions, sources and enabled features. Packages already shown are marked `(*)`, and a
dependency's build-dependencies `(build)`. `--target <TRIPLE>` shows the platform-specific
dependencies of that target instead of the host's.

```console
$ cx tree --invert zlib
zlib v1.3.1
├── img v2.1.0
│   └── app v0.1.0
└── png v1.6.43
    └── app v0.1.0
```
)md"},
{"why", R"md(
Shows the shortest path from the root, one line per edge, each with the declaration that made it
and where it is.

```console
$ cx why zlib
app v0.1.0 (/work/app)
└── png v1.6.43 (png = "^1.6", [dependencies] of app)
    └── zlib v1.3.1 (zlib = "^1.2", [dependencies] of png v1.6.43)
```

With `NAME[FEATURE]`, it also says what enabled the feature: a dependent's feature
(`"fmt/color"`), a declaration's `features = [...]`, or one of the package's own features (such as
`default`).

```console
$ cx why fmt[color]
...
fmt[color] is enabled by:
  - the feature `pretty` of img v2.1.0 ("fmt/color")
```

A package that isn't part of the build is an error that says whether cx.lock has it (then it's
only used on other platforms, see `--target <TRIPLE>`, or by a feature that is off). Like
`cx tree`, it resolves as a build would and changes nothing.

### Build settings

With `--define`, `--flag`, `--toolchain` or `--source`, `cx why` explains a setting instead: which
layer adds a define or flag, or picks a compiler, with the file and line, what passed it on and
what it overrode.

```console
$ cx why --profile ci --flag -fsanitize=address
-fsanitize=address
  set by [profile.asan] sanitizers = ["address"]  (cx.toml:41)
    inherited by [profile.ci] inherits = "asan"  (cx.toml:47)
  applies to: every package (members and dependencies)

$ cx why --release --define NDEBUG
NDEBUG
  set by CMake's default flags for the Release build type (CMAKE_CXX_FLAGS_RELEASE, CMAKE_C_FLAGS_RELEASE)
    chosen by profile `release`  (built in)
  applies to: every package (members and dependencies)

$ CXX=g++ cx why --toolchain
C++ compiler: /usr/bin/g++ (g++ (GCC) 15.2.0)
  chosen by CXX=g++  (environment)
    overrides toolchain.compiler = "clang@22"  (.cx/config.toml:3)
...
```

- **`--define NAME`** (with or without `=VALUE`): `NDEBUG` from the Release build type,
  `[build] defines` of any package, the profile's `defines`, `CX_FEATURE_<PACKAGE>_<FEATURE>` with
  what enabled the feature (as `cx why NAME[FEATURE]` says), and static libraries'
  `<ID>_STATIC_DEFINE`.
- **`--flag FLAG`:** the standard (`-std=c++23`, from `package.standard`, `c-standard`, a library's
  `interface-standard` or a profile's `standard`), the profile's opt-level, debug info, sanitizers, LTO, coverage, fuzzing,
  reproducible output, `flags`, `c-flags`, `cxx-flags` and `link-flags` (through `inherits`),
  CMake's build type defaults (`-O3`, `-g`), the same keys of `[build]`, the members' `[lints]` (or the default
  warnings) and `-Werror`. A flag matches exactly, as a prefix (`-O`), or as one entry of a list
  (`-fsanitize=address` in `-fsanitize=address,undefined`).
- **`--toolchain`:** the C++ and C compilers (the managed release, or the program and its
  `--version`) and the layer that chose each: `CC`/`CXX`, a configuration file, cx.toml,
  `[target.<triple>]` with `--target`, or CMake's default; then each lower layer it overrode.
- **`--source FILE`:** which target compiles the file, every define and flag that reaches it, and,
  once the profile has been built, its command line from `compile_commands.json` (which also shows
  flags CMake adds itself).
- **`applies to`** says which code a setting reaches: every package, the members' own code, one
  package's sources, or a package and what uses its library (public settings).
- **JSON:** `--message-format json` writes one `why-setting` message (`kind`, `query`, `profile`,
  `settings` with each `subject`, `chain` of `relation`/`text`/`location`, `applies_to` and
  `packages`; `--source` adds `target`, `package` and `command`).
- **What it doesn't know:** flags that CMake, the compiler or a `build.cmake` add on their own
  aren't settings of cx; `--source` after a build shows them in the command line. Like the rest of
  `cx why`, it never configures.
)md"},

// --- IDEs, CMake and metadata --------------------------------------------------
{"generate", R"md(
Resolves, runs the packages' [build scripts](../build-scripts.md#buildc-and-buildcpp) as for a
debug build, writes the generated CMake project, and prints the path of its `CMakeLists.txt`.
)md"},
{"cmake-provider", R"md(
For a CMake project with a cx.toml (`build = "cmake"`): resolves and fetches the dependencies
(writing `cx.lock`), writes their CMake and a `provider.cmake` into `target/cx/provider/`, and
prints that file's path, to pass to CMake as `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`. See
[Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).
)md"},
{"metadata", R"md(
Resolves without building and prints one JSON document; `--profile` and `--release` change the
directories it names. See [Build output and JSON](../output.md#cx-metadata).
)md"},
{"version", R"md(
Prints the version from `cx.toml`, like `uv version`: `mylib 1.2.0`. In a workspace it prints one
line per member (at the root every member, inside a member that member). For cx's own version,
use `cx --version`, or `cx self version` for its platform and path too.
)md"},

// --- developer tools -------------------------------------------------------------
{"fmt", R"md(
Only the package's own files (in a workspace, the members'), never dependencies. A project's
`.clang-format` wins over cx's default style. See
[Formatting, linting and documentation](../dev-tools.md).
)md"},
{"lint", R"md(
Fails if clang-tidy reports anything. Only the package's own files are checked, never
dependencies; a project's `.clang-tidy` wins over cx's default checks. See
[Formatting, linting and documentation](../dev-tools.md).
)md"},
{"doc", R"md(
Documents the package and every cx package it depends on, like `cargo doc`:
`target/doc/<name>/index.html` for each, linked to each other, and `target/doc/index.html` listing
them. The feature options choose the features whose `#ifdef`s are documented. A project's
`Doxyfile` wins over cx's settings. See
[Formatting, linting and documentation](../dev-tools.md#cx-doc).
)md"},

// --- supply chain ------------------------------------------------------------------
{"audit", R"md(
The database is `--db`, `audit.database` or `CX_AUDIT_DB`. Fails on vulnerabilities, policy
violations, and with `--deny warnings` on informational advisories too. Without a database, only
`[policy]` is checked (and without either, it's an error). It never changes the resolution. See
[Security](../security.md#auditing) and [Dependency policy](../security.md#dependency-policy).
)md"},
{"sbom", R"md(
Lists what the package's build uses on this platform (or `--target`'s), from `cx.lock` and the
manifests. See [Security](../security.md#software-bill-of-materials).
)md"},
{"verify", R"md(
Downloads every locked registry archive again (ignoring the cache) and checks it against `cx.lock`
and the index; checks that locked git commits and tags are unchanged. See
[Security](../security.md#verifying-the-lockfile).

With `--rebuild`, it builds the package, then a copy of it at another path, and compares their
binaries and libraries; it fails if any differ (shown with `diffoscope` when it's installed). The
build options say what to build. See [Reproducible builds](../profiles.md#reproducible-builds).
)md"},
{"index", R"md(
See [Signed indexes](../security.md#signed-indexes), [Search](../registries.md#search) and
[Maintaining an index of upstream libraries](../registries.md#maintaining-an-index-of-upstream-libraries).
)md"},
{"index init", R"md(
Writes `config.toml`, a README and three GitHub workflows: one builds the versions a pull request
changes, one proposes upstream's new releases every night, and one signs the index and publishes it with
its website on GitHub Pages. It never overwrites a file.
)md"},
{"index sign", R"md(
Writes `<file>.sig` next to every index file, and `files.toml`: the signed list of them all with their
checksums and the time. cx refuses a file that isn't the listed one, so nobody can serve an old copy of it.
With `--valid-for 14d`, cx also refuses the whole index when it wasn't signed again for that long: use it where
a schedule signs the index, as in the workflows of `cx index init`. Signing again keeps the time that was given
before; `--valid-for 0` removes it. See [Signed indexes](../security.md#signed-indexes).

A single file, such as a release's `cx-release.toml`, only gets its signature.
)md"},
{"index revise", R"md(
Appends a copy of the version's entry with the next `revision`, a new `published` time and a copy of its
overlay, and leaves the published entry alone. Make the repair in the copy. New resolutions and `cx update`
take it; projects that have the version in their `cx.lock` keep what they have until then. See
[Repairing a published entry](../registries.md#repairing-a-published-entry).
)md"},
{"index import", R"md(
Reads the archive's URL and hash, the version, the license, the dependencies and the CMake options
from vcpkg ports or Conan recipes, without running them. It downloads each archive, checks it
against the recorded hash, applies the port's patches (the changed files become the entry's
overlay) and appends the entry to the index. What it can't translate faithfully is printed and
written above the entry as `# TODO:` comments. Versions the index has already are skipped.

The recipe doesn't say everything, so cx looks in the sources for the rest: the targets that their
CMake project makes, the header that programs include, a CMake minimum that CMake 4 refuses, and the
license. It writes down what is clear and lists the candidates of what isn't.

`--with-dependencies` also imports the dependencies that the index lacks, and theirs, before the
packages that need them.
)md"},
{"index overlay", R"md(
For a library whose sources have no CMake project that cx can use. One of three shapes says what to
write into `overlays/<name>/<version>/CMakeLists.txt`:

- `--header-only`: the library has only headers.
- `--sources <GLOB>`: a static library of these sources. The files are listed by name, so that a new
  release can't add one unseen.
- `--subdirectory <DIR>`: upstream's CMake project is there, not at the top.

The entry gets the file's checksum and the target. cx never replaces a file that exists.

Without a shape, the command brings the entry's checksums up to date after you have edited its overlay;
for an entry without an overlay, it prints the command that fits the sources. An entry that is
published can't change: make a revision of it first (`cx index revise`).
)md"},
{"index check", R"md(
Builds each version as a dependency of a small generated program that includes one of its headers,
in the debug and release profiles. The archive is downloaded again and nothing comes from a cache.
It fails with exit code 6 when a version doesn't build.

A library links without one of its source files as long as nobody calls what is missing. So for
packages whose CMakeLists.txt is the index's own, cx also links every object of their libraries, and names the
symbols that nothing defines. `--link-all` does that for the others too. An entry whose users have to
define a symbol says `link-all = false`, with a comment why. A package with dependencies is also linked
into a program that lists those dependencies itself.

`--jobs <N>` checks that many packages at once; each one's output goes to a file in
`target/index-check/`. `--resume` skips what passed before on this machine, unless the entry, its
overlay, a dependency, the compiler, cx or the options have changed since.

`--isolated` builds in a container without a network, where only compilers and build tools are
installed (Linux, with Podman or Docker). It finds dependencies that the entry forgot because this
machine has them, and builds that download something. The first use makes the image; `--image` names
another one.

`--changed-since <REF>` takes what the current branch of the index's git repository adds or changes, for
CI on pull requests; with `--dependents`, it builds the newest versions of the packages that depend on
those instead. `--all` takes the newest version of every package. `--shard 2/4` builds the second
quarter of them, so that several machines can share the work. The program includes the header that the
entry names (`header`), else the one named after the package. `--feature-sets` also builds a package
without its default features and with all its features.

`--pending` is the worker of a [`cx-registry`](../publishing.md#building-what-is-published):
it asks the registry which versions have no result for this platform, builds them, and sends the
results. **It runs the build scripts of packages other people published, so run it in a machine or
container that holds nothing else.** `--isolated` keeps them from the network and from your files, but a
container is not a security boundary to rely on alone.
)md"},
{"index lint", R"md(
Prints what is wrong, each with the rule's name, and fails if anything is: a missing `description`,
`license`, `targets` or `published`; a license that isn't SPDX; an archive of a branch; a dependency the
index doesn't have; two spellings of one name; an overlay file that is missing or changed; and
`# TODO:` lines that `cx index import` left; `link-all = false` without a comment that says why; and a
revision of a version that is there twice.

With `--changed-since <REF>`, it looks at what the current branch adds or changes, and at the versions
that were there already: they can be yanked, but not changed or removed, because projects have them in
their `cx.lock`. `cx index revise` makes the entry that a repair goes into.
)md"},
{"index archives", R"md(
Compares every version that isn't yanked and has a `url` with its checksum. With `--out <DIR>`, the
archives are kept as `DIR/archives/<sha256>`, and those that are there already aren't downloaded again.
Uploaded somewhere and named as `archive-mirror` in the index's `config.toml`, cx reads them when
upstream's archive is gone. See
[Archives that change or disappear](../registries.md#archives-that-change-or-disappear).
)md"},
{"index bump", R"md(
Finds upstream's newer releases: from the repository's tags for archives on GitHub and GitLab, else
by trying the next versions in the archive's URL. The newest entry is copied with the new URL,
checksum and overlay, and checked like `cx index check`; when that fails, the index stays as it was.
`--all` goes through every package that has an upstream archive.

When an overlay lists its sources and the new release has more files in the same directories, a note
names them.
)md"},
{"index site", R"md(
Writes plain files that any web server can host. The package pages show the versions, their license,
platforms (from `platforms` and `checks.toml`), dependencies and dependents. `--advisories` adds what a
checkout of an advisory database knows about them. `--repository` links each package to its entry.

`--outside <DIR>` lets the search also find the libraries of Conan, vcpkg and xmake, below the index's own
and marked as not checked, with the `cx add` line for each. It reads the checkouts `<DIR>/conan`
(conan-center-index), `<DIR>/vcpkg` and `<DIR>/xmake` (xmake-repo) as text and runs nothing in them.
See [Maintaining an index of upstream
libraries](../registries.md#maintaining-an-index-of-upstream-libraries).
)md"},

// --- installing and distributing -----------------------------------------------------
{"install", R"md(
Builds the current package, `NAME[@REQ]` from a registry, `--git <URL>` (with `--tag`, `--branch`
or `--rev`) or `--path <DIR>`, and installs its binaries. When the registry offers a
[prebuilt binary](../installing.md#prebuilt-binaries) for this machine and nothing but the
defaults is asked for (no features, profile or `--lib`), that is used instead of building.
`cx uninstall` removes what it installed. See [Installing and CMake export](../installing.md).
)md"},
{"uninstall", R"md(
See [Installing and CMake export](../installing.md).
)md"},
{"x", R"md(
Builds the newest matching version once in `<cache>/runs/` (or unpacks a prebuilt binary) and runs
it with `ARGS`; the program's exit code is `cx x`'s. See
[Running a tool without installing it](../installing.md#running-a-tool-without-installing-it).
)md"},
{"dist", R"md(
Writes the archives (`.tar.gz`, `.zip` for Windows targets), `dist-manifest.toml`, `SHA256SUMS`
and, as `[dist]` asks, an SBOM and install scripts. Targets cx finds no toolchain for are skipped
with a note under `--all-targets`. See [Distributing programs](../distributing.md).
)md"},
{"vendor", R"md(
Copies the sources of every locked registry and git dependency (default: into `vendor/` next to
`cx.lock`) and prints the `[source]` setting that makes builds use them. See
[Vendoring](../vendoring.md).
)md"},
{"fetch", R"md(
Resolves the project like `cx build` (writing `cx.lock` when it is missing or out of date, unless
`--locked`), then downloads and checks the archives of registry packages and the commits of git
ones, and applies `[patch]` files. Nothing is built. Afterwards `cx build --offline` finds
everything in the cache, with any features. It only reads `cx.toml` files, `cx.lock` and
`[patch]` files, so a container image can run it before the sources are copied in:

```dockerfile
COPY cx.toml cx.lock ./
RUN cx fetch --tools --locked
COPY . .
RUN cx build --release --offline
```

`--tools` downloads a managed compiler with `--locked` too, which `cx build --locked` never does.
Packages that vcpkg, Conan or xmake install aren't fetched: those tools run during the first build.
See [Continuous integration](../ci.md).
)md"},

// --- publishing ------------------------------------------------------------------------
{"package", R"md(
Writes `target/package/<name>-<version>.tar.gz` (reproducible: sorted, times and owners 0) and
builds the unpacked archive without its dev-dependencies, to check it. It also compares the API
with the default registry's last version (see [`cx semver-check`](#cx-semver-check)). See
[Publishing](../publishing.md).

In a workspace, `--workspace` packages every member and `-p` the ones named, in dependency order;
each is built against the packages of the members before it.
)md"},
{"publish", R"md(
Publishes into a local static index, or through the registry's API. It needs `description` and
`license`, refuses git and path dependencies and dependencies on other registries, and never
replaces a version. Without `package.cx-version`, the index entry gets the version of the newest
`cx.toml` key the manifest uses, with a warning (see [cx.toml](manifest.md#minimum-cx-version)).
In CI, it can exchange the job's identity for a token (see [Publishing](../publishing.md)).

In a workspace, `--workspace` publishes every member and `-p` the ones named, in dependency order.
Versions already in the registry are skipped, and nothing is uploaded before every member was
packaged and checked. Members must depend on each other by version. See
[Publishing a workspace](../publishing.md#publishing-a-workspace).

`--dry-run` runs every check without uploading. When no registry is configured, it compares with the
public index, or skips the checks that need one (the version, the dependencies' registry, the API)
with a warning if that can't be reached.
)md"},
{"semver-check", R"md(
Compares the public API (the headers in `include/` and what C++20 modules export) with the newest
older version in the registry, prints the changes, and fails when the version bump is too small
for them. Needs Clang. `cx package` and
`cx publish` run the same check (`--no-semver-check` skips it).

Every header has to compile on its own, with the dependencies and dev-dependencies. To leave one
out, list it in `cx.toml`:

```toml
[package.metadata.cx]
semver-check-exclude = ["include/mylib/win32.hpp"]
```

See
[Publishing](../publishing.md#api-checks-cx-semver-check).
)md"},
{"yank", R"md(
New resolutions skip a yanked version; lockfiles that have it keep working.
)md"},
{"owner", R"md(
An [owner](../publishing.md#package-owners) is a user or `team:<name>`. Adding and removing need a
user's token of an owner; the last owner can't be removed. Static registries have no owners.
)md"},
{"login", R"md(
Reads the token from standard input and stores it with the registry's first
[credential provider](../configuration.md#credential-providers): by default in
`~/.config/cx/credentials.toml` (mode `0600`).
)md"},
{"logout", R"md(
Removes the token that `cx login` stored with the registry's first
[credential provider](../configuration.md#credential-providers).
)md"},

// --- configuration and tools ------------------------------------------------------------
{"config", R"md(
See [Configuration](../configuration.md).
)md"},
{"config list", R"md(
Each setting comes with the file or environment variable it came from.
)md"},
{"config get", R"md(
`get registries.<name>` notes the registry's [mirror](../registries.md#mirrors) on stderr.
)md"},
{"config set", R"md(
Edits `~/.config/cx/config.toml`, or with `--project` the project's `.cx/config.toml`. Keys:
`registries.<name>`, `net.offline`, `net.retries`, `build.jobs`, `term.color`, `tools.<name>`,
`tools.mirror`, `alias.<name>`, `archive.max-size`, and the others in [Configuration](../configuration.md). A list
(`build.artifact-keys`) is given comma-separated or as a TOML list. A registry's mirror settings
are edited in the file.
)md"},
{"tools", R"md(
See [External tools](../external-tools.md).
)md"},
{"tools list", R"md(
Prints, for each tool (`cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, `python`,
`scons`, `conan`, `xmake`, `vcpkg`, `make`, `autoreconf`, `pkg-config`, the coverage tools and
the debuggers), its version, the program cx runs and why (from `PATH`, managed by cx, or set by
`tools.<name>`), on stdout. The first line is the project's C++ compiler and what chose it
(`CXX`, `toolchain.cxx`, a [managed compiler](../toolchains.md#managed-compilers) or CMake's
default).
)md"},
{"tools install", R"md(
Without `TOOL`: CMake, Ninja, clang-format, clang-tidy and Doxygen. `python`, `scons`, `conan` and
`xmake` are only installed when named. `vcpkg`, `make`, `autoreconf`, `pkg-config`, the coverage
tools and the debuggers have no download.
)md"},
{"toolchain", R"md(
See [Managed compilers](../toolchains.md#managed-compilers).
)md"},
{"toolchain list", R"md(
Prints the installed releases (marking the one this project uses) and the releases cx can download
for this platform, on stdout.
)md"},
{"toolchain install", R"md(
Downloads, checks and unpacks the release (`clang@22`, `clang@22.1.8`, `clang`) into
`<cache>/toolchains/`. Use it before working offline or with `--locked`. With `--target <TRIPLE>`,
it installs the [cross compiler](../toolchains.md#managed-cross-toolchains) for that target (GCC);
with `--sysroot <TRIPLE>`, the target's sysroot (for Clang) instead of a compiler.
)md"},
{"target", R"md(
See [Target presets](../toolchains.md#target-presets-webassembly-android-ios-and-bare-metal) and
[Bare-metal targets](../embedded.md).
)md"},
{"target add", R"md(
Writes `cmake-toolchain-file` or `cc`/`cxx`, `runner` and `cmake-defines`, never replacing a
section. It fails if the SDK or cross compiler isn't found (naming the variable to set or the
toolchain to install) or the target is already configured.
)md"},
{"self", R"md(
See [Updating cx](../installation.md#updating-cx).
)md"},
{"self update", R"md(
Installs from `https://github.com/AKJ7/cortex/releases` (or `CX_SELF_UPDATE_URL`); `VERSION` may
be `0.1.0` or `v0.1.0`, also older than this cx. It replaces the running `cx` and the
`cx-registry` next to it, after checking the archive's SHA-256, the release's signature (once
releases are signed) and that the new `cx` runs. It refuses to replace a cx installed by a package
manager (Homebrew, Scoop, winget, PyPI, the AUR, Nix, the system's) and names that package
manager's update command instead.
)md"},
{"self version", R"md(
Prints on stdout: `cx 0.1.0 (linux-x86_64, /home/me/.local/bin/cx)`.
)md"},

// --- agents, help and shells ----------------------------------------------------------------
{"mcp", R"md(
A [Model Context Protocol](https://modelcontextprotocol.io) server: JSON-RPC messages, one per
line. Its tools are cx commands (`build`, `check`, `test`, `run`, `fmt`, `add`, `remove`,
`metadata`, `tree`, `why`, `info`, `search`, `help`), run in the directory `cx mcp` was started
in. Each result is the command's output followed by `[cx exited with code N (kind)]`, an error
when `N` isn't 0. It stops when its input ends. See [Coding agents](../agents.md#mcp-server).
)md"},
{"skills", R"md(
The skills are compiled into cx, so they always describe the installed version. See
[Agent skills](../agents.md#agent-skills).
)md"},
{"skills list", R"md(
With `--message-format json`: one `skill` message each, with `name`, `description` and `files`.
)md"},
{"skills install", R"md(
Writes into the workspace root's `.claude/skills/` (the current directory's outside a project).
Each skill is a directory `cx-<topic>/` with a `SKILL.md`; files that are already current are left
alone, and nothing else in the directory is touched.
)md"},
{"help", R"md(
Without `--format` (or with `text`), the same as `cx <command> --help`; with no command, cx's
overview. The other formats describe this cx exactly, from the same command table as `--help`, the
man pages and the completion scripts:

- **`json`:** one document. Without a command: `format_version`, `program`, `version`,
  `global_options`, `commands` and `exit_codes` (`code`, `kind`, `meaning`). Each command has
  `name`, `summary`, `description` (Markdown), `usage`, `arguments` (`name`, `help`, `required`,
  `choices`), `trailing_arguments` (when it takes arguments after `--`), `options` (`long`,
  `short`, `value`, `help`, `details`, `repeatable`, `optional_value`, `choices`) and
  `subcommands`. With a command, just that command's object.
- **`markdown`:** the reference of every command (this page), or of one (`cx help build --format
  markdown`).

A name that isn't a built-in command is explained as an alias, or answered by `cx-<name> --help`.
)md"},
{"completions", R"md(
The script completes commands, subcommands, options and their fixed values, and asks cx for what
depends on the project (binaries, examples, tests, features, profiles, workspace members,
dependencies) through a hidden `cx __complete`, which only reads `cx.toml` and `cx.lock`. See
[Shell completions](../installation.md#shell-completions).

`cx completions man <DIR>` writes man pages instead: `cx.1` and one page per command and
subcommand (`cx-build.1`, `cx-cache-gc.1`, ...), from the same command table as `--help`; see
[Man pages](../installation.md#man-pages). Files whose text is unchanged keep their timestamps.
)md"},

// --- cx-registry ---------------------------------------------------------------------------------
{"cx-registry init", R"md(
With `--signing-key`, `config.toml` is signed.
)md"},
{"cx-registry serve", R"md(
Serves the index directory (no dot files) with ETags and implements the publish API. Every upload
is checked before anything is written. `/` is a website: a page per package with its versions,
README, dependents and downloads, and the published sources. It has no TLS: put it behind a reverse
proxy.

`--quota` and `--max-uploads-per-hour` count for each user, and for each repository that publishes
with [trusted publishing](../publishing.md#trusted-publishing-from-ci); tokens without a user are the
administrator's and have no limits.

With `--storage`, the public files live in a bucket of an S3 object store, and `ROOT` keeps only
`config.toml` and the server's own files. The credentials are `AWS_ACCESS_KEY_ID`,
`AWS_SECRET_ACCESS_KEY` and `AWS_REGION`; see [Object stores](../publishing.md#object-stores).

With `ROOT/.cx-registry/github.toml`, people sign in with GitHub to make their own accounts, tokens and
scopes; see [Accounts through GitHub](../publishing.md#accounts-through-github).
)md"},
{"cx-registry token", R"md(
`add` prints the new token once; the tokens file stores only its SHA-256. The scope `check` is for
[the worker that builds what is published](../publishing.md#building-what-is-published), and only works
without `--user`.
)md"},
{"cx-registry user", R"md(
`user add` creates a user and prints their first token (named after them). A user's tokens may
publish and yank only the packages the user owns; see
[Package owners](../publishing.md#package-owners).

`user link --github-id <N>` lets a GitHub account sign in as an existing user; see
[Accounts through GitHub](../publishing.md#accounts-through-github).
)md"},
{"cx-registry scope", R"md(
A scope's owners may publish and yank every `<scope>/<name>` package; nobody else can publish a new
one. `add` with an existing scope adds owners, and `remove` without `--owner` removes the scope (its
packages stay published). See [Scoped packages](../publishing.md#scoped-packages).
)md"},
{"cx-registry trust", R"md(
See [Trusted publishing from CI](../publishing.md#trusted-publishing-from-ci).
)md"},
{"cx-registry owner", R"md(
Changes are logged in `.cx-registry/log.toml`.
)md"},
    };
    return docs;
}
// clang-format on

/** A raw string starts and ends with a newline, so the text reads well where it is written. */
std::string_view trimmed(std::string_view text) {
    while (!text.empty() && text.front() == '\n') {
        text.remove_prefix(1);
    }
    while (!text.empty() && text.back() == '\n') {
        text.remove_suffix(1);
    }
    return text;
}

} // namespace

std::string key(const args::Command& command) {
    return command.program == "cx" ? command.name : command.program + " " + command.name;
}

std::string_view description(std::string_view key) {
    const auto& docs = table();
    const auto it = docs.find(key);
    return it == docs.end() ? std::string_view{} : trimmed(it->second);
}

std::vector<std::string> keys() {
    std::vector<std::string> out;
    for (const auto& [name, _] : table()) {
        out.emplace_back(name);
    }
    return out;
}

void attach(args::Command& command) {
    command.description = std::string{description(key(command))};
    for (auto& sub : command.subcommands) {
        // A subcommand's key has its parent's name, as args::subcommand_named() names it.
        auto named = sub;
        named.name = command.name + " " + sub.name;
        named.program = command.program;
        sub.description = std::string{description(key(named))};
        for (auto& inner : sub.subcommands) {
            auto inner_named = inner;
            inner_named.name = named.name + " " + inner.name;
            inner_named.program = command.program;
            inner.description = std::string{description(key(inner_named))};
        }
    }
}

std::string_view reference_intro() {
    return trimmed(R"md(
Every command, generated from cx's command table by `cx help --format markdown`, so it always
matches what this cx accepts. `cx <command> --help` (or `cx help <command>`) prints the same in
the terminal, `-h` a shorter form, and `cx completions man <DIR>` writes it as man pages.
Commands with subcommands (`cache`, `config`, `fuzz`, `index`, `owner`, `self`, `skills`, `tools`,
`toolchain` and `target`) list them, and each subcommand has its own help: `cx cache gc --help` or
`cx help cache gc`. The command's options (such as `--registry` for `cx owner`) go before or after
the subcommand's name.
)md");
}

std::string_view global_options_note() {
    return trimmed(R"md(
A name that isn't a built-in command runs an alias from `[alias]`, else a `cx-<name>` program (see
[Aliases and external commands](../extending.md)); `cx help <name>` explains an alias or runs
`cx-<name> --help`.

Most commands also take the feature and workspace options: `-F`/`--features`,
`--no-default-features` and `--all-features` (see [Features](../features.md)), `-p`/`--package`
and `--workspace` (see [Workspaces](../workspaces.md)), and `--message-format json` for
[JSON lines](../output.md) on stdout. Each command's table lists the ones it takes.
)md");
}

std::string_view exit_codes_note() {
    return trimmed(R"md(
`cx run`, `cx bench`, `cx fuzz`, `cx x` and [external commands](../extending.md) exit with the
program's own code. With `--message-format json`, the last line is an
[`exit` message](../output.md) with the code and its name. See
[Coding agents](../agents.md#exit-codes).
)md");
}

std::string_view registry_intro() {
    return trimmed(R"md(
A separate program, installed next to `cx`: a small registry server. Its commands take the index
directory `ROOT`, and their own subcommand (`ACTION`) where they have several. See
[Running a registry](../publishing.md#running-a-registry-cx-registry).
)md");
}

} // namespace cx::cli::command_docs

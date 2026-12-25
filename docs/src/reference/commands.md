# Commands {#reference-commands}

Run `cx help <command>` or `cx <command> --help` for the same information in
the terminal, or `cx help --format json` / `--format markdown` for the
reference of the installed cx (see [cx help](#cx-help)). Commands with subcommands (`cache`, `config`, `fuzz`, `index`,
`owner`, `self`, `skills`, `tools` and `toolchain`) list them, and each subcommand has its
own help: `cx cache gc --help` or `cx help cache gc`. The command's options
(such as `--registry` for `cx owner`) go before or after the subcommand's name.

## Options for every command

| Option | Meaning |
| --- | --- |
| `-q`, `--quiet` | don't print status messages |
| `-v`, `--verbose` | print the commands cx runs, its HTTP requests, and full CMake output |
| `--color <WHEN>` | `auto` (default), `always` or `never` |
| `--offline` | never use the network; use cached registry data and git clones |
| `-h`, `--help` | print help |
| `-V`, `--version` | print cx's own version (before the command name); `cx version` prints the package's |
| `--list` | list the built-in commands, [aliases and external commands](../extending.md) (before the command name) |

A name that isn't a built-in command runs an alias from `[alias]`, else a
`cx-<name>` program (see [Aliases and external commands](../extending.md));
`cx help <name>` explains an alias or runs `cx-<name> --help`.

## Exit codes

| Code | Meaning |
| --- | --- |
| `0` | success |
| `1` | any other error |
| `2` | usage error: an unknown command or option, a bad argument |
| `3` | an invalid `cx.toml` or configuration file, or no `cx.toml` at all |
| `4` | the dependencies could not be resolved |
| `5` | a network or registry error, including what `--offline` can't find in the cache |
| `6` | the build failed (configuring, compiling or linking; `cx check`'s errors too) |
| `7` | tests failed |
| `8` | `--locked` would change `cx.lock` (or `cx-conan.lock`, `cx-xmake.lock`) |
| `9` | `cx audit` found advisories or policy violations |

`cx run`, `cx bench`, `cx fuzz` and [external commands](../extending.md)
exit with the program's own code. With `--message-format json`, the last
line is an [`exit` message](../output.md) with the code and its name. See
[Coding agents](../agents.md#exit-codes).

## Feature and workspace options

These apply to `build`, `check`, `run`, `test`, `fuzz`, `bench`, `lint`,
`doc`, `tree`, `why`, `generate` and `sbom`. `metadata` and `install` take the
feature options and `-p` (`metadata` also `--workspace`):

| Option | Meaning |
| --- | --- |
| `-F`, `--features <LIST>` | features to enable, comma-separated or repeated |
| `--no-default-features` | don't enable the `default` feature |
| `--all-features` | enable every feature |
| `-p`, `--package <NAME>` | in a [workspace](../workspaces.md): only this member |
| `--workspace` | in a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: [JSON lines](../output.md) on stdout |

`cx update`, `cx outdated`, `cx version` and `cx fmt` also take `-p` and
`--workspace`; `search`, `info` and `outdated` also take `--message-format`.
(On `cx add`, `--package` and `--features` mean the dependency's
`find_package` name and features instead.)

## cx new / cx init

```
cx new [OPTIONS] <PATH>
cx init [OPTIONS] [PATH]
```

`new` creates a package in a new directory. `init` creates one in an existing
directory (default: `.`) and never overwrites files.

| Option | Meaning |
| --- | --- |
| `--lib` / `--bin` | create a library / a binary (the default) |
| `--c` | create a C package instead of C++ |
| `--std <N>` | language standard (default: C++23 / C17) |
| `--modules` | C++ modules and `import std;` instead of headers: a module interface in `src/`, `import-std = true` (C++23 or newer). Warns when the compiler found can't `import std`. See [C++20 modules](../modules.md#import-std) |
| `--name <NAME>` | package name (default: the directory name) |
| `--vcs <VCS>` | `git` (default) or `none` |
| `--author-from <SOURCE>` | where `package.authors` comes from: `auto` (default: git's author, if git knows one), `git` (an error if it doesn't) or `none` |
| `--from <FILE>` | `init` only: draft cx.toml from an existing `CMakeLists.txt` or `vcpkg.json`; repeat it to read both. See [Importing an existing project](../importing.md) |
| `--dry-run` | with `--from`: print the cx.toml instead of writing it |
| `--cmake-preset` | `init` only, in a CMake project: keep its `CMakeLists.txt` and get cx.toml's dependencies from cx. Writes a cx.toml with `build = "cmake"` (if there is none), `cx-provider.cmake` and a `cx` preset in `CMakePresets.json`. See [Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt) |
| `--template <SOURCE>` | `new` only: start from a template, a directory, a git URL (`?dir=` for a subdirectory), a name from `[templates]` or one of cx's (`embedded-cortex-m`, see [Bare-metal targets](../embedded.md)). See [Project templates](../getting-started.md#project-templates) |
| `--define <KEY=VALUE>`, `-D` | with `--template`: a placeholder's value (repeatable) |
| `--tag`, `--branch`, `--rev` | with a git `--template`: the ref to use |

## cx build

```
cx build [OPTIONS]
```

Compiles the package and its dependencies.

| Option | Meaning |
| --- | --- |
| `-r`, `--release` | build with optimizations (the `release` profile) |
| `--profile <NAME>` | build with a [profile](../profiles.md) (default: `debug`); output goes to `target/<NAME>/` |
| `--target <TRIPLE>` | cross-compile with `[target.<TRIPLE>]` (see [Toolchains](../toolchains.md)); output goes to `target/<TRIPLE>/<profile>/`. Also on `check`, `run`, `test`, `bench`, `lint`, `tree`, `why`, `metadata`, `sbom` and `clean` |
| `-j`, `--jobs <N>` | parallel jobs (default: `build.jobs` from the configuration, else the number of CPUs) |
| `--locked` | fail if `cx.lock` needs to change |
| `--deny-warnings` | treat the package's warnings as errors (also `CX_DENY_WARNINGS=1`); see [Warnings and lints](../profiles.md#warnings-and-lints). Also on `check`, `run` and `test` |
| `--bins` | build the binaries (they're always built) |
| `--tests` | also build the test programs |
| `--examples` | also build the examples |
| `--example <NAME>` | also build this example (repeatable); without `NAME`, lists the examples |
| `--benches` | also build the benchmarks |
| `--all-targets` | also build tests, examples and benchmarks |
| `--unused-deps` | warn about dependencies none of the package's files include. Also on `check` and `test`. See [Unused dependencies](../dev-tools.md#unused-dependencies) |
| `--each-feature` | build once per feature on its own, plus with none and all, each in `target/cx-features/`. Also on `check` and `test`. See [Feature combinations](../dev-tools.md#feature-combinations) |
| `--feature-powerset` (with `--depth <N>`) | build once per combination of features (of at most `N`) |
| `--timings[=<KIND>]` | write a report of where the build's time went to `target/cx-timings/` (see [Build timings](../output.md#build-timings)): `html` (the default), `json` (also `timing-info` messages with `--message-format json`) or `trace` (also Clang's `-ftime-trace` of the package's own sources) |

## cx run

```
cx run [OPTIONS] [-- <ARGS>...]
cx run [OPTIONS] <FILE> [-- <ARGS>...]
```

With a C or C++ `FILE` (`--script` for any other name), builds and runs that
single-file program with its embedded manifest; see
[Single-file programs](../scripts.md). Otherwise:

Builds the package and runs one of its binaries with `ARGS`. Accepts
`--release`, `--profile`, `--jobs`, `--locked` and `--deny-warnings`. The exit
code is the program's.

| Option | Meaning |
| --- | --- |
| `--bin <NAME>` | the binary to run (default: the only one, or `package.default-run`) |
| `--example <NAME>` | build and run an example from `examples/` instead; only that example is built |
| `--script` | the first argument is a single-file program, and everything after it is the program's (for `#!` lines) |
| `--coverage` | build with the `coverage` profile, run the program, then report its coverage (as for `cx test`) |
| `--report <KIND>`, `--output <PATH>`, `--include-deps` | with `--coverage`, as for `cx test` |

As in Cargo, `--bin` or `--example` without a name lists the binaries or
examples (and exits with an error), and so does a name that doesn't exist.
With several binaries and neither `--bin` nor `default-run`, `cx run` fails
and lists them.

```console
$ cx run --example
error: `--example` takes the name of an example; available examples: wc
$ cx run --example wc -- --verbose
```

## cx test

```
cx test [OPTIONS] [FILTER] [-- <ARGS>...]
```

Builds and runs the test programs in `tests/` through `ctest`, then prints a
summary: `Finished 12 passed, 1 failed (core/parser), 1 timed out (net/http)`.
By default it stops at the first failed program (the rest count as "not
run"). Accepts `--release`, `--profile`, `--target`, `--jobs`, `--locked` and
`--deny-warnings`. `ARGS` go to `ctest`, for everything cx doesn't wrap.

`FILTER` picks the tests whose name contains it. In a workspace with several
members, tests are called `<member>/<stem>`; inside a member's directory (or
with `-p`), `FILTER` and `--test` match the stem. A `FILTER` or `--test` that
matches nothing is an error that lists the tests there are.

With a `[test] framework` (see [Test cases](../testing.md#test-cases)), each
case of a test program is a test of its own, called `<program>/<case>`
(`<member>/<program>/<case>` in a workspace with several members): `FILTER`,
`--exact`, `--list`, `--timeout`, the summary and the JSON messages all work per
case, and `--test <program>` runs every case of the program.

| Option | Meaning |
| --- | --- |
| `--test <NAME>` | only this test program (repeatable; with a framework, all of its cases); the whole name or the stem |
| `--exact` | `FILTER` must be the whole name (or the stem), not a part of it |
| `--no-fail-fast` | run every test, even after one failed |
| `--timeout <SECS>` | seconds each test (a program, or a case) may run; default: `[test] timeout` in `cx.toml`, else no limit |
| `--junit <FILE>` | also write a JUnit XML report (ctest's) to `FILE` |
| `--list` | print the names of the selected tests, and run none |
| `--message-format json` | adds `test-started` and `test-finished` [messages](../output.md); ctest's output goes to stderr |
| `--coverage` | build with the `coverage` profile (in `target/coverage/`), run the tests and print their coverage; see [Coverage and fuzzing](../testing.md#coverage) |
| `--report <KIND>` | with `--coverage`: `summary` (default), `html` (`target/coverage/report/`), `lcov` (`target/coverage/lcov.info`) or `cobertura` (`target/coverage/cobertura.xml`) |
| `--output <PATH>` | with `--report`: where to write it |
| `--include-deps` | with `--coverage`: measure the dependencies too |

Failed tests end with `error: 2 tests failed; run one again with ...` and
exit code 7, whatever ctest's own code was.

```console
$ cx test parser                  # tests whose name contains "parser"
$ cx test --test parser_tests     # exactly this program (with a framework: all its cases)
$ cx test "parser: rejects tabs"  # with a framework: cases whose name contains this
$ cx test --no-fail-fast --timeout 60 --junit target/junit.xml
$ cx test --coverage --report lcov --output coverage.info
```

## cx bench

```
cx bench [OPTIONS] [-- <ARGS>...]
```

Builds the benchmarks in `benches/` with the `release` profile (or
`--profile`), then runs each one with `ARGS`. Accepts `--jobs`, `--locked` and
`--target`. cx doesn't prescribe a
benchmark framework: a benchmark is a program. The exit code is the first
non-zero one.

For benches whose framework cx can read (Google Benchmark, nanobench or
Catch2; see [Benchmark baselines](../testing.md#benchmark-baselines)), cx can
also store the results and compare later runs with them.

| Option | Meaning |
| --- | --- |
| `--profile <NAME>` | build with this profile (default: `release`) |
| `-r`, `--release` | the `release` profile (the default, accepted as for `build`, `run` and `test`) |
| `--debug` | the `debug` profile, for a benchmark run of unoptimized code |
| `--bench <NAME>` | only run this benchmark |
| `--save-baseline <NAME>` | store the results as the baseline `NAME`, in `target/bench/<NAME>/` |
| `--baseline <NAME>` | compare the results with the baseline `NAME` and print a table |
| `--threshold <PCT>` | with `--baseline`: fail if a benchmark got more than `PCT`% slower (`3%` or `3`); changes within noise never fail |
| `--message-format json` | adds a `bench-result` [message](../output.md) per benchmark; the benches' output goes to stderr |

```console
$ cx bench --save-baseline main
$ git switch my-change
$ cx bench --baseline main --threshold 3%
Benchmark                      main         now          change
parse/small                    1.21 µs      1.18 µs       -2.5%   (within noise)
parse/large                    84.0 µs      97.3 µs      +15.8%   slower
error: 1 benchmark got slower than the 3% threshold: parse/large (+15.8%)
```

## cx watch

```
cx watch [-x <COMMAND>]... [--no-clear] [COMMAND [ARGS...]]
```

Runs a cx command (default: `check`) whenever the package's files change, and
again when they change during a run. See
[Formatting, linting and documentation](../dev-tools.md#cx-watch).

| Option | Meaning |
| --- | --- |
| `-x`, `--exec <COMMAND>` | a cx command to run, such as `'cx test'` (repeatable; in order, stopping at the first failure) |
| `--no-clear` | don't clear the screen before each run |

## cx fuzz

```
cx fuzz list
cx fuzz run <NAME> [--time <SECS>] [-- <ARGS>...]
cx fuzz run --all --time <SECS>
cx fuzz reproduce <NAME> <INPUT>
cx fuzz minimize <NAME>
```

Builds the libFuzzer targets in `fuzz/` with the `fuzz` profile (Clang only)
into `target/fuzz/`, and runs one. `ARGS` go to libFuzzer. Crashes are
written to `target/fuzz/artifacts/<NAME>/`, new inputs to
`target/fuzz/corpus/<NAME>/` (the seeds in `fuzz/corpus/<NAME>/` stay as they
are). The exit code is libFuzzer's. Accepts `--profile` (one built on `fuzz`),
`--jobs`, `--locked`, the feature options and `-p`. See
[Coverage and fuzzing](../testing.md#fuzzing).

| Option | Meaning |
| --- | --- |
| `--time <SECS>` | `run`: stop after this many seconds (libFuzzer's `-max_total_time`) |
| `--all` | `run`: every fuzz target, one after the other; needs `--time` |

## cx fmt

```
cx fmt [--check] [-p <NAME>] [--workspace]
```

Formats the package's own files with clang-format. `--check` only lists the
files that need formatting and fails if there are any. See
[Formatting, linting and docs](../dev-tools.md).

## cx lint

```
cx lint [OPTIONS]
```

Builds, then runs clang-tidy on every source file of the package, and fails
if it reports anything. `--fix` applies its fixes. Accepts `--release`,
`--profile`, `--target`, `--jobs`, `--locked`, the feature options, `-p` and
`--workspace`.

## cx doc

```
cx doc [--open] [--no-deps] [--document-private-items] [FEATURES] [--locked] [-p <NAME>] [--workspace]
```

Generates the API reference of the package and of every cx package it depends
on with Doxygen, like `cargo doc`: `target/doc/<name>/index.html` for each,
linked to each other, and `target/doc/index.html` listing them. See
[Formatting, linting and documentation](../dev-tools.md#cx-doc).

| Option | Meaning |
| --- | --- |
| `--open` | open the package's page (or the index, for several) in the browser |
| `--no-deps` | don't document the dependencies |
| `--document-private-items` | also document `src/` and private members |
| `-F`, `--features`, `--all-features`, `--no-default-features` | the features whose `#ifdef`s are documented |
| `--locked` | fail instead of changing `cx.lock` |

## cx add

```
cx add [OPTIONS] <NAME[@REQ]>
```

Adds a dependency to `cx.toml` and resolves. With no source option, it adds a
registry dependency. Without a requirement, it writes `"^<resolved
version>"`.

| Option | Meaning |
| --- | --- |
| `--git <URL>` with `--tag` / `--branch` / `--rev` | git dependency |
| `--path <PATH>` | path dependency |
| `--system` with `--package <NAME>`, `--component <NAME>` | system dependency |
| `--vcpkg` with `--package <NAME>`, `--component <NAME>` | vcpkg dependency: the port `NAME` (`vcpkg = true`) |
| `--conan [<REFERENCE>]` with `--remote <REMOTE>`, `--package`, `--component` | [Conan](../dependencies.md#conan) dependency: `conan = "<REFERENCE>"`, or `conan = true` without one |
| `--xmake [<SPEC>]` | [xmake](../dependencies.md#xmake) dependency: `xmake = "<SPEC>"`, or `xmake = true` without one |
| `--pkg-config <MODULE>` (with `--version <REQ>`) | system dependency found with [pkg-config](../dependencies.md#pkg-config) |
| `--build-system <SYSTEM>` | with `--git`/`--path`: `cmake`, `configure` or `scons` |
| `--lib <NAME>` | a library a configure or SCons project builds (repeatable; `libs`) |
| `--registry <NAME>` | registry to use (default: the default registry) |
| `--version <VERSION>` | requirement (registry), exact provided version (plain CMake git/path), or minimum (system, vcpkg) |
| `--target <TARGET>` | CMake target to link (repeatable) |
| `--option <KEY=VALUE>` | CMake option for the dependency (repeatable) |
| `--dev` | add to `[dev-dependencies]` |
| `--optional` | only include it when a feature enables it |
| `-F`, `--features <LIST>` | features of the dependency to enable |
| `--no-default-features` | don't enable the dependency's `default` feature |
| `--public` | part of the library's interface: users get its headers too (`public = true`) |
| `--platform <COND>` | only on these platforms: add to `[target.<COND>.dependencies]`, where `COND` is `cfg(...)` or a triple |
| `--build` | add to `[build-dependencies]`: a tool whose binaries `[[generate]]` runs |
| `--script <FILE>` | edit the manifest embedded in this [single-file program](../scripts.md) instead of `cx.toml` |

Adding a dependency that already exists replaces its entry. A dependency
declared in another section (say, a platform's) must be removed first.

## cx remove

```
cx remove [OPTIONS] <NAME>
```

Removes a dependency (`--dev` for a dev-dependency) and resolves again. A
platform-specific dependency is removed from its `[target.*]` section.
`--script <FILE>` edits a [single-file program](../scripts.md)'s embedded
manifest instead.

## cx update

```
cx update [OPTIONS] [PACKAGES]...
```

Resolves again, ignoring the locked versions of `PACKAGES` (default: all of
them), and writes `cx.lock`. It also forgets the pinned versions of
[Conan and xmake](../dependencies.md#conan) packages (`cx-conan.lock`,
`cx-xmake.lock`), which the next build pins again. Options may come before or
after the package names.

| Option | Meaning |
| --- | --- |
| `--resolution <STRATEGY>` | prefer `highest` (default) or `lowest` allowed versions |
| `--precise <VERSION>` | lock the one package named at exactly `VERSION`, keeping everything else (see [Updating](../lockfile.md#updating)) |
| `--exclude-newer <TIME>` | leave out versions published after `TIME` (`2026-11-01` or an RFC 3339 time), instead of `resolver.exclude-newer` (see [Resolving as of a date](../dependencies.md#resolving-as-of-a-date)) |
| `--cooldown <DURATION>` | leave out versions published less than `DURATION` ago (`7d`, `12h`; `0` for none), instead of `resolver.cooldown` |
| `--upgrade` | raise the requirements in `cx.toml` first: the same as [`cx upgrade`](#cx-upgrade) with the same `PACKAGES` (not with `--precise`, `--resolution`, `--script`, `--exclude-newer` or `--cooldown`) |
| `--incompatible`, `--dry-run` | with `--upgrade`: as on `cx upgrade` |
| `--script <FILE>` | resolve this [single-file program](../scripts.md), and write `<FILE>.lock` next to it |
| `-p`, `--package <NAME>`, `--workspace` | in a workspace: as on other commands |

## cx upgrade

```
cx upgrade [OPTIONS] [PACKAGES]...
```

Raises the registry requirements in `cx.toml` to the newest compatible
releases (`fmt = "^10.1"` to `"^10.2.1"`), keeping each operator and the rest
of the file, then resolves again and writes `cx.lock`. If resolving fails,
every `cx.toml` is restored. `PACKAGES` limits it to those dependencies;
pinned (`=1.2.3`) and bounded (`>=1, <2`) requirements change only when
named. `cx update --upgrade` is the same command. See
[Upgrading requirements](../dependencies.md#upgrading-requirements).

| Option | Meaning |
| --- | --- |
| `--incompatible` | also move to releases the requirement doesn't allow (`^1` to `^2.0.0`) |
| `--dry-run` | show what would change, and change nothing |
| `-p`, `--package <NAME>`, `--workspace` | in a workspace: one member's requirements (and the workspace dependencies it uses), or all |
| `--locked` | an error: `cx upgrade` changes cx.toml and cx.lock |

## cx lock

```
cx lock [OPTIONS]
cx lock --merge BASE OURS THEIRS
```

Resolves the dependencies and writes `cx.lock`, building nothing. A
`cx.lock` with merge-conflict markers is resolved: every version either side
pinned is preferred (see [merge conflicts](../lockfile.md#merge-conflicts)).

| Option | Meaning |
| --- | --- |
| `--check` | fail if cx.lock is out of date or conflicted, and change nothing |
| `--merge` | merge BASE, OURS and THEIRS into OURS (a git merge driver: `cx lock --merge %O %A %B`) |

## cx search

```
cx search [OPTIONS] <QUERY>
```

Searches the registry's package names and descriptions, and prints the
matches as lines to paste into `[dependencies]`, best first: the exact name,
then names that start with `QUERY`, names that contain it, and descriptions
that contain it. Case and `-`/`_` don't matter; `cx search ""` lists every
package.

```console
$ cx search json
json = "3.11.3"           # JSON for modern C++
json_schema = "2.3.0"
rapidjson = "1.1.0"       # A fast JSON parser
```

| Option | Meaning |
| --- | --- |
| `--registry <NAME>` | the registry to search (default: the default registry) |
| `--limit <N>` | show at most N packages (default: 20) |
| `--message-format json` | one `search-result` message per package |

The registry needs a `search.toml` or a search API; see
[Search](../registries.md#search).

## cx info

```
cx info [OPTIONS] <NAME[@REQ]>
```

Shows one version of a package from the registry: description, license,
language standard, whether it's a cx package or plain CMake (and whether it
runs build scripts), CMake targets, the archive's URL, features, dependencies,
and every version (yanked ones marked). Without `@REQ`, the newest version
that isn't yanked (releases before pre-releases); `@1.2.3` is that exact
version, `@^1` the newest matching one.

| Option | Meaning |
| --- | --- |
| `--registry <NAME>` | the registry to look in (default: the default registry) |
| `--usage` | print the package's [usage notes](../agents.md#usage-notes) instead (downloads the archive): the file `package.usage` names, else its README's `## Usage` section |
| `--message-format json` | one `package-info` message (with `--usage`: one `usage` message) |

A package with CUDA or HIP sources shows `gpu: cuda` (or `hip`): building it
needs that toolkit, unless its GPU code is behind a feature (see
[GPU code](../gpu.md)).

## cx outdated

```
cx outdated [OPTIONS]
```

Shows the registry dependencies for which a newer version exists, without
changing anything (`cx.lock` included):

```
Name     Locked   Compatible   Latest   Kind
fmt      11.0.2   11.1.4       12.0.0   normal
catch2   3.5.0    3.5.0        3.7.1    dev
```

- **Locked:** the version in `cx.lock` (`-` if it isn't locked yet).
- **Compatible:** what `cx update` would pick: the same resolution, ignoring
  `cx.lock`, so the requirements in cx.toml, standards and pre-release rules
  all apply.
- **Latest:** the newest version in the registry that isn't yanked (and not a
  pre-release, unless one is in use). Getting it may need a change to
  `cx.toml`.
- **Held back:** only with `[resolver] exclude-newer` or `cooldown`: the
  newest version they leave out, when it is newer than the compatible one
  (see [Resolving as of a date](../dependencies.md#resolving-as-of-a-date)).
  JSON messages carry it as `held_back`.
- **Kind:** `normal`, `build` or `dev`, and `transitive` for packages below
  the direct dependencies.

Dependencies that are up to date are left out; when all are, cx says so.
Git, path, system and vcpkg dependencies have no registry versions to compare
with and aren't shown. In a workspace, a `Member` column says whose
dependency it is (`-p` and `--workspace` work as for `cx build`).

| Option | Meaning |
| --- | --- |
| `--depth <N>` | also show the dependencies of dependencies, N levels deep (default: 1, the direct ones) |
| `--message-format json` | one `outdated-dependency` message per registry dependency, including the up-to-date ones |

## cx tree

```
cx tree [OPTIONS]
```

Shows the dependency tree with versions, sources and enabled features. Accepts
`--locked`. Packages already shown are marked `(*)`, and a dependency's
build-dependencies `(build)`. `--target <TRIPLE>` shows the platform-specific
dependencies of that target instead of the host's.

| Option | Meaning |
| --- | --- |
| `-i`, `--invert <NAME>` | show `NAME`, then everything that depends on it, up to the root (`(dev)` and `(build)` mark those edges) |
| `--depth <N>` | only N levels below the first line (`--invert NAME --depth 1`: its direct dependents) |
| `-e`, `--edges features` | also show which features each edge turns on: `(enables color via pretty)` is the parent's `pretty` feature, a bare name the declaration's `features` |

```console
$ cx tree --invert zlib
zlib v1.3.1
├── img v2.1.0
│   └── app v0.1.0
└── png v1.6.43
    └── app v0.1.0
```

## cx why

```
cx why [OPTIONS] <NAME[FEATURE]>
cx why [OPTIONS] --define <NAME> | --flag <FLAG> | --toolchain | --source <FILE>
```

Shows why a package is a dependency: the shortest path from the root, one line
per edge, each with the declaration that made it and where it is.

```console
$ cx why zlib
app v0.1.0 (/work/app)
└── png v1.6.43 (png = "^1.6", [dependencies] of app)
    └── zlib v1.3.1 (zlib = "^1.2", [dependencies] of png v1.6.43)
```

With `NAME[FEATURE]`, it also says what enabled the feature: a dependent's
feature (`"fmt/color"`), a declaration's `features = [...]`, or one of the
package's own features (such as `default`).

```console
$ cx why fmt[color]
...
fmt[color] is enabled by:
  - the feature `pretty` of img v2.1.0 ("fmt/color")
```

A package that isn't part of the build is an error that says whether cx.lock
has it (then it's only used on other platforms, see `--target <TRIPLE>`, or by
a feature that is off). Accepts `--locked`, `--target` and the feature options.
Like `cx tree`, it resolves as a build would and changes nothing.

### Build settings

With `--define`, `--flag`, `--toolchain` or `--source`, `cx why` explains a
setting instead: which layer adds a define or flag, or picks a compiler, with
the file and line, what passed it on and what it overrode.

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

- **`--define NAME`** (with or without `=VALUE`): `NDEBUG` from the Release
  build type, `[build] defines` of any package, the profile's `defines`,
  `CX_FEATURE_<PACKAGE>_<FEATURE>` with what enabled the feature (as
  `cx why NAME[FEATURE]` says), and static libraries' `<ID>_STATIC_DEFINE`.
- **`--flag FLAG`:** the standard (`-std=c++23`), the profile's opt-level,
  debug info, sanitizers, LTO, coverage, fuzzing, reproducible output,
  `flags` and `link-flags` (through `inherits`), CMake's build type defaults
  (`-O3`, `-g`), `[build] flags` and `link-flags`, the members' `[lints]` (or
  the default warnings) and `-Werror`. A flag matches exactly, as a prefix
  (`-O`), or as one entry of a list (`-fsanitize=address` in
  `-fsanitize=address,undefined`).
- **`--toolchain`:** the C++ and C compilers (the managed release, or the
  program and its `--version`) and the layer that chose each: `CC`/`CXX`, a
  configuration file, cx.toml, `[target.<triple>]` with `--target`, or CMake's
  default; then each lower layer it overrode.
- **`--source FILE`:** which target compiles the file, every define and flag
  that reaches it, and, once the profile has been built, its command line from
  `compile_commands.json` (which also shows flags CMake adds itself).
- **`applies to`** says which code a setting reaches: every package, the
  members' own code, one package's sources, or a package and what uses its
  library (public settings).
- **Options:** `--release` and `--profile` pick the profile (default `debug`),
  `--target` the platform, `--deny-warnings` counts as it would for a build.
  `--message-format json` writes one `why-setting` message (`kind`, `query`,
  `profile`, `settings` with each `subject`, `chain` of `relation`/`text`/
  `location`, `applies_to` and `packages`; `--source` adds `target`,
  `package` and `command`).
- **What it doesn't know:** flags that CMake, the compiler or a `build.cmake`
  add on their own aren't settings of cx; `--source` after a build shows them
  in the command line. Like the rest of `cx why`, it never configures.

## cx generate

```
cx generate [OPTIONS]
```

Resolves, runs the packages' [build scripts](../build-scripts.md#buildc-and-buildcpp)
as for a debug build, writes the generated CMake project, and prints the path
of its `CMakeLists.txt`. Use it for IDEs. Accepts `--locked`.

## cx clean

```
cx clean [OPTIONS]
```

Deletes `target/`. Use `--release`, `--debug` or `--profile <NAME>` to delete
only one profile. `--gc` only deletes stale directories: profiles no longer in
`cx.toml`, and `--target` triples not built for 90 days.

## cx cache

```
cx cache info
cx cache gc [--max-age <AGE>] [--max-size <SIZE>] [--kind <KIND>]... [--dry-run]
cx cache clean [--kind <KIND>]... [--dry-run]
```

Shows or cleans up cx's cache (see [Build caches](../build-cache.md#cleaning-up-the-cache)).

| Option | Meaning |
| --- | --- |
| `--max-age <AGE>` | `gc`: remove what wasn't used for this long, e.g. `30d`, `12h`, `2w` (default `90d`) |
| `--max-size <SIZE>` | `gc`: then remove the least recently used until this much is left, e.g. `10GiB` |
| `--kind <KIND>` | only `registry`, `index`, `git`, `artifacts`, `tools`, `toolchains`, `install`, `scripts`, `patched`, `conan`, `std-modules` or `runs` (repeatable) |
| `--dry-run` | show what would be removed |

## cx check

```
cx check [OPTIONS]
```

Compiles the package's sources for errors only (`-fsyntax-only`, MSVC `/Zs`),
without generating code or linking. CUDA files compiled by nvcc, which has no
syntax-only mode, are compiled to a throwaway object instead. Accepts the options of `cx build`
(`--release`, `--profile`, `--target`, `--jobs`, `--locked`, `--deny-warnings`, features, `-p`).
`--all-targets` also checks tests, examples and benches. `--unused-deps`,
`--each-feature` and `--feature-powerset [--depth <N>]` work as on `cx
build`. See [cx check](../dev-tools.md#cx-check).

## cx expand

```
cx expand [OPTIONS] <FILE>
```

Prints a source file after the preprocessor, on stdout, with the build's
exact flags and defines (`CX_FEATURE_*` included), from
`compile_commands.json`. `--line-markers` keeps the `# <line> "<file>"`
lines. Accepts the options of `cx check`. See
[cx expand and cx asm](../dev-tools.md#cx-expand-and-cx-asm).

## cx asm

```
cx asm [OPTIONS] <FILE> [FILTER]
```

Prints the assembly the build's compiler generates for a source file, without
the assembler's bookkeeping, or only the functions whose demangled name (or
symbol) contains `FILTER`.

| Option | Meaning |
| --- | --- |
| `--intel` / `--att` | Intel or AT&T syntax (x86) |
| `--source` | interleave the source lines |

Accepts the options of `cx check` (`--release` to see optimized code).

## cx debug

```
cx debug [OPTIONS] [-- <ARGS>...]
```

Builds, then starts the program `cx run` would run (or `--bin`, `--example`,
`--test <NAME>`) under a debugger, with `ARGS`. Programs run in the current
directory, test programs in their package's directory, as `cx test` runs them.

| Option | Meaning |
| --- | --- |
| `--debugger <NAME>` | `gdb`, `lldb`, `vs` (Visual Studio), or a debugger's path (default: LLDB for Clang and on macOS, Visual Studio's for MSVC, GDB otherwise) |
| `--test <NAME>` | debug a test program |
| `--gdb-port <PORT>` | with a QEMU runner (`--target`): the port the program waits on (default `1234`) |

Accepts the options of `cx run`. See [cx debug](../dev-tools.md#cx-debug).

## cx cmake-provider

```
cx cmake-provider [OPTIONS]
```

For a CMake project with a cx.toml (`build = "cmake"`): resolves and fetches
the dependencies (writing `cx.lock`), writes their CMake and a
`provider.cmake` into `target/cx/provider/`, and prints that file's path, to
pass to CMake as `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`. Accepts `--locked` and
the feature options. See
[Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).

## cx metadata

```
cx metadata [OPTIONS]
```

Resolves without building and prints the packages, their targets and the
build directories as one JSON document. See
[Build output and JSON](../output.md#cx-metadata). Accepts `--profile`,
`--release`, `--locked`, the feature options, `-p` and `--workspace`.

## cx version

```
cx version [OPTIONS]
```

Prints the current package's version from its `cx.toml`, like `uv version`:
`mylib 1.2.0`. In a workspace it prints one line per member (at the root
every member, inside a member that member; `-p` and `--workspace` as
usual). For cx's own version, use `cx --version`, or `cx self version` for
its platform and path too.

| Option | Meaning |
| --- | --- |
| `--short` | print only the version number (`1.2.0`); needs a single package |
| `-p <NAME>` | the workspace member |
| `--workspace` | every member, even inside a member's directory |

## cx audit

```
cx audit [--db <URL>] [--deny warnings] [--policy-only]
```

Checks `cx.lock` against an advisory database (`--db`, `audit.database` or
`CX_AUDIT_DB`), and the dependencies against the root's `[policy]`. Fails on
vulnerabilities, policy violations, and with `--deny warnings` on
informational advisories too. Without a database, only `[policy]` is checked
(and without either, it's an error). See [Security](../security.md#auditing)
and [Dependency policy](../security.md#dependency-policy).

| Option | Meaning |
| --- | --- |
| `--db <URL>` | advisory database: a git URL or directory (default: `audit.database`) |
| `--deny warnings` | also fail on informational advisories (unmaintained packages and the like) |
| `--policy-only` | only check `[policy]` |

## cx sbom

```
cx sbom [OPTIONS]
```

Writes a software bill of materials for the package: what its build uses on
this platform (or `--target`'s), from `cx.lock` and the manifests. See
[Security](../security.md#software-bill-of-materials). Accepts `--locked`,
the feature options, `-p` and `--workspace`.

| Option | Meaning |
| --- | --- |
| `--format <FORMAT>` | `cyclonedx` (CycloneDX 1.6, the default) or `spdx` (SPDX 2.3) |
| `-o`, `--output <FILE>` | write the document to `FILE` instead of stdout |
| `--target <TRIPLE>` | the dependencies used for this target |
| `--include-dev` | also list dev- and build-dependencies, marked as such |
| `--with-vulnerabilities` | add `cx audit`'s vulnerabilities (CycloneDX only) |
| `--db <URL>` | the advisory database for `--with-vulnerabilities` (default: `audit.database`) |

## cx verify

```
cx verify
cx verify --rebuild [--release | --profile <NAME>] [--target <TRIPLE>]
```

Downloads every locked registry archive again (ignoring the cache) and checks
it against `cx.lock` and the index; checks that locked git commits and tags
are unchanged. See [Security](../security.md#verifying-the-lockfile).

With `--rebuild`, builds the package, then a copy of it at another path, and
compares their binaries and libraries; fails if any differ (shown with
`diffoscope` when it's installed). See
[Reproducible builds](../profiles.md#reproducible-builds).

| Option | Meaning |
| --- | --- |
| `--rebuild` | build twice, in different directories, and compare the outputs |
| `--release`, `--profile <NAME>`, `--target <TRIPLE>`, `--jobs <N>`, `-p <NAME>`, `--workspace` | with `--rebuild`: what to build, as for `cx build` |

## cx index

```
cx index keygen --out <FILE>
cx index sign --key <FILE> [DIR | FILE]
cx index search [--key <FILE>] [DIR]
cx index pubkey --key <FILE>
```

Maintains a static registry index: `keygen` writes a new secret key and prints
its public key, `sign` signs every index file in `DIR` (or just `FILE`, such as
a release's `cx-release.toml`), `search` writes `DIR/search.toml` from the
package files (and signs it with `--key`; see
[Search](../registries.md#search)), `pubkey` prints the public key of a secret
key. See [Security](../security.md#signed-indexes).

## cx install / cx uninstall

```
cx install [OPTIONS] [NAME[@REQ]]
cx uninstall [--root <DIR>] <NAME>
```

`install` builds a package (the current one, `NAME[@REQ]` from a registry,
`--git <URL>` with `--tag`/`--branch`/`--rev`, or `--path <DIR>`) in release
mode and installs its binaries. `uninstall` removes what `install` installed.
See [Installing and CMake export](../installing.md).

| Option | Meaning |
| --- | --- |
| `--root <DIR>` | the prefix (default: `CX_INSTALL_ROOT`, else `~/.local`) |
| `--lib` | also install the library, its headers and a CMake package config |
| `--registry <NAME>` | the registry for `NAME[@REQ]` |
| `--debug`, `--profile <NAME>` | install another profile's build |
| `--build` | build `NAME` from source even when the registry offers a [prebuilt binary](../installing.md#prebuilt-binaries) for this machine (used otherwise when no features, profile or `--lib` are asked for) |
| `-p <NAME>` | the workspace member to install |
| `-j`, `--jobs <N>`, `--locked`, the feature options | as for `cx build` |

## cx x

```
cx x [OPTIONS] <NAME[@REQ]> [-- <ARGS>...]
```

Runs a registry package's program without installing it: builds the newest
matching version once in `<cache>/runs/` (or unpacks a prebuilt binary) and
runs it with `ARGS`; the program's exit code is `cx x`'s. See
[Running a tool without installing it](../installing.md#running-a-tool-without-installing-it).

| Option | Meaning |
| --- | --- |
| `--from <PACKAGE[@REQ]>` | the package that has the program, when `NAME` (then the program) differs from it |
| `--registry <NAME>` | the registry (default: the default one) |
| `--build` | build from source even when the registry offers a prebuilt binary |
| `--refresh` | read the registry's index again instead of its cached copy |
| `--profile <NAME>`, `-j`, `--locked`, the feature options | as for `cx build` (default profile: `release`) |

## cx dist

```
cx dist [OPTIONS]
```

Builds the package's programs and writes release archives (`.tar.gz`, `.zip`
for Windows targets), `dist-manifest.toml`, `SHA256SUMS` and, as `[dist]`
asks, an SBOM and install scripts into `target/dist/`. See
[Distributing programs](../distributing.md).

| Option | Meaning |
| --- | --- |
| `--target <TRIPLE>` | build for this target instead of the host |
| `--all-targets` | build every `[dist] targets` entry cx finds a toolchain for (the others are skipped with a note) |
| `--sign <KEY>` | sign `dist-manifest.toml` with this secret key (`cx index keygen`); without it, an old signature is removed |
| `--manifest-only` | build nothing: write the manifest, checksums and install scripts for the archives already in `target/dist/` |
| `--profile <NAME>` | build another profile (default: `[dist] profile`, else `release`) |
| `-p <NAME>` | the workspace member to pack |
| `-j`, `--jobs <N>`, `--locked`, the feature options | as for `cx build` |

## cx vendor

```
cx vendor [--dir <DIR>] [--locked]
```

Copies the sources of every locked registry and git dependency into `DIR`
(default: `vendor/` next to `cx.lock`) and prints the `[source]` setting that
makes builds use them. See [Vendoring](../vendoring.md).

## cx package

```
cx package [OPTIONS]
```

Writes `target/package/<name>-<version>.tar.gz` and builds the unpacked
archive to check it. See [Publishing](../publishing.md).

| Option | Meaning |
| --- | --- |
| `--list` | print the files that would be packaged, and stop |
| `--no-verify` | don't build the unpacked archive |
| `--no-semver-check` | don't compare the API with the default registry's last version (see `cx semver-check`) |

## cx publish

```
cx publish [OPTIONS]
```

Packages the package and publishes it: into a local static index, or through
the registry's API.

| Option | Meaning |
| --- | --- |
| `--registry <NAME>` | registry to publish to (default: the default registry) |
| `--index <DIR>` | publish into this local index directory (a checkout of a static registry) |
| `--dry-run` | do everything except publishing |
| `--no-verify` | don't build the unpacked archive |
| `--no-semver-check` | don't compare the API with the last published version (see `cx semver-check`) |
| `--binaries <DIR>` | also publish the prebuilt binaries [`cx dist`](#cx-dist) wrote into `DIR` (e.g. `target/dist`); see [Prebuilt binaries](../publishing.md#prebuilt-binaries) |
| `--sign-key <FILE>` | sign the changed index file (static registries) |

Without `package.cx-version`, the index entry gets the version of the newest
`cx.toml` key the manifest uses, with a warning. See
[cx.toml](manifest.md#minimum-cx-version).

## cx semver-check

```
cx semver-check [OPTIONS]
```

Compares the public API (`include/`) with the newest older version in the
registry, prints the changes, and fails when the version bump is too small
for them. Needs Clang. `cx package` and `cx publish` run the same check
(`--no-semver-check` skips it). See
[Publishing](../publishing.md#api-checks-cx-semver-check).

| Option | Meaning |
| --- | --- |
| `--baseline <VERSION>` | compare with this published version |
| `--registry <NAME>` | the registry to compare with (default: the default registry) |
| `--index <DIR>` | compare with the versions in this local index directory |

## cx yank

```
cx yank [OPTIONS] <NAME@VERSION>
```

Marks a published version as yanked, so new resolutions skip it.

| Option | Meaning |
| --- | --- |
| `--undo` | un-yank the version |
| `--registry <NAME>` | registry (default: the default registry) |
| `--index <DIR>` | yank in this local index directory |
| `--sign-key <FILE>` | sign the changed index file |

## cx owner

```
cx owner list <NAME>
cx owner add <NAME> <OWNER>
cx owner remove <NAME> <OWNER>
```

Lists, adds or removes the [owners](../publishing.md#package-owners) of a
package on a `cx-registry` server. An owner is a user or `team:<name>`.
Adding and removing need a user's token of an owner; the last owner can't be
removed. Static registries have no owners.

| Option | Meaning |
| --- | --- |
| `--registry <NAME>` | registry (default: the default registry) |

## cx config

```
cx config list
cx config get <KEY>
cx config set <KEY> <VALUE> [--project]
cx config unset <KEY> [--project]
```

Shows or changes settings in the [configuration files](../configuration.md).
`list` shows every setting with where it came from. `set` and `unset` edit
`~/.config/cx/config.toml`, or with `--project` the project's
`.cx/config.toml`. Keys: `registries.<name>`, `net.offline`, `net.retries`,
`build.jobs`, `term.color`, `tools.<name>`, `tools.mirror`, `alias.<name>`,
and the others in [Configuration](../configuration.md). A list
(`build.artifact-keys`) is given comma-separated or as a TOML list. `get
registries.<name>` notes the registry's [mirror](../registries.md#mirrors) on
stderr; the mirror settings themselves are edited in the file.

## cx tools

```
cx tools list
cx tools install [TOOL]
```

Shows or downloads the [external tools](../external-tools.md) cx runs:
`cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, `python`,
`scons`, `conan`, `xmake`, `vcpkg`, `make`, `autoreconf`, `pkg-config`, the
coverage tools and the debuggers.

- **`list`** prints, for each tool, its version, the program cx runs and
  why (from `PATH`, managed by cx, or set by `tools.<name>`), on stdout. The
  first line is the project's C++ compiler and what chose it (`CXX`,
  `toolchain.cxx`, a [managed compiler](../toolchains.md#managed-compilers)
  or CMake's default). It never downloads anything.
- **`install`** downloads and unpacks the pinned release of `TOOL`, or of
  CMake, Ninja, clang-format, clang-tidy and Doxygen, unless it's in the
  cache already. `python`, `scons`, `conan` and `xmake` are only installed
  when named. `vcpkg`, `make`, `autoreconf`, `pkg-config`, the coverage tools
  and the debuggers have no download.

## cx toolchain

```
cx toolchain list
cx toolchain install [COMPILER] [--target <TRIPLE>]
cx toolchain install --sysroot <TRIPLE>
cx toolchain remove <COMPILER>
```

Lists, downloads or removes [managed compilers](../toolchains.md#managed-compilers),
the releases `toolchain.compiler` names.

- **`list`** prints the installed releases (marking the one this project
  uses) and the releases cx can download for this platform, on stdout.
- **`install`** downloads, checks and unpacks the newest pinned release
  matching `COMPILER` (`clang@22`, `clang@22.1.8`, `clang`), or the
  project's `toolchain.compiler`, into `<cache>/toolchains/`, unless it's
  there already. Use it before working offline or with `--locked`. With
  `--target <TRIPLE>`, the [cross compiler](../toolchains.md#managed-cross-toolchains)
  for that target (GCC); with `--sysroot <TRIPLE>`, the target's sysroot
  (for Clang) instead of a compiler.
- **`remove`** deletes every installed release matching `COMPILER`.

## cx target

```
cx target list
cx target add <TRIPLE> [--api <LEVEL>]
```

[Target presets](../toolchains.md#target-presets-webassembly-android-ios-and-bare-metal)
for WebAssembly, Android, iOS and [bare-metal targets](../embedded.md).

- **`list`** prints each preset, whether its SDK was found (and where), and
  its runner, on stdout. It never downloads anything.
- **`add`** writes the preset's `[target.<TRIPLE>]` (`cmake-toolchain-file`
  or `cc`/`cxx`, `runner`, `cmake-defines`) to the project's
  `.cx/config.toml`. It fails if the SDK or cross compiler isn't found
  (naming the variable to set or the toolchain to install) or the target is
  already configured.

| Option | Meaning |
| --- | --- |
| `--api <LEVEL>` | Android: the API level (default: 24); iOS: the deployment target (default: 15.0) |

## cx self

```
cx self update [VERSION] [--dry-run]
cx self version
```

Updates cx itself, like `uv self update`. See
[Updating cx](../installation.md#updating-cx).

- **`update`** installs the latest release, or `VERSION` (`0.1.0` or `v0.1.0`,
  also older than this cx), from `https://github.com/AKJ7/cortex/releases`
  (or `CX_SELF_UPDATE_URL`). It replaces the running `cx` and the
  `cx-registry` next to it, after checking the archive's SHA-256, the
  release's signature (once releases are signed) and that the new `cx` runs.
  It refuses to replace a cx installed by a package manager (Homebrew,
  Scoop, winget, PyPI, the AUR, Nix, the system's) and names that package
  manager's update command instead.
- **`version`** prints this cx's version, platform and path on stdout:
  `cx 0.1.0 (linux-x86_64, /home/me/.local/bin/cx)`.

| Option | Meaning |
| --- | --- |
| `--dry-run` | `update`: show what would be installed, and change nothing |

## cx mcp

```
cx mcp
```

A [Model Context Protocol](https://modelcontextprotocol.io) server on
standard input and output, for coding agents: JSON-RPC messages, one per
line. Its tools are cx commands (`build`, `check`, `test`, `run`, `fmt`,
`add`, `remove`, `metadata`, `tree`, `why`, `info`, `search`, `help`), run
in the directory `cx mcp` was started in. Each result is the command's
output followed by `[cx exited with code N (kind)]`, an error when `N` isn't
0. It stops when its input ends. See
[Coding agents](../agents.md#mcp-server).

## cx skills

```
cx skills list
cx skills install [--skill <NAME>]... [--global | --dir <DIR>]
```

The [agent skills](../agents.md#agent-skills) for Claude Code that are
compiled into this cx, so they always describe the installed version.

- **`list`** prints each skill's name and description (`--message-format
  json`: one `skill` message each, with `name`, `description`, `files`).
- **`install`** writes them into the project's `.claude/skills/` (the
  workspace root's; the current directory's outside a project). Each skill
  is a directory `cx-<topic>/` with a `SKILL.md`; files that are already
  current are left alone, and nothing else in the directory is touched.

| Option | Meaning |
| --- | --- |
| `--skill <NAME>` | `install`: only this skill (repeatable) |
| `--global` | `install`: into `~/.claude/skills/`, for every project |
| `--dir <DIR>` | `install`: into this skills directory |

## cx help

```
cx help [COMMAND [SUBCOMMAND]] [--format text|json|markdown]
```

Without `--format` (or with `text`), the same as `cx <command> --help`; with
no command, cx's overview. The other formats describe this cx exactly, from
the same command table as `--help` and the completion scripts:

- **`json`:** one document. Without a command: `format_version`,
  `program`, `version`, `global_options`, `commands` and `exit_codes`
  (`code`, `kind`). Each command has `name`, `summary`, `usage`,
  `arguments` (`name`, `help`, `required`, `choices`), `trailing_arguments`
  (when it takes arguments after `--`), `options` (`long`, `short`,
  `value`, `help`, `repeatable`, `optional_value`, `choices`) and
  `subcommands`. With a command, just that command's object.
- **`markdown`:** the reference of every command, or of one (`cx help build
  --format markdown`), with a table of arguments and of options each.

## cx completions

```
cx completions <SHELL>
cx completions man <DIR>
```

Prints the Tab-completion script for `bash`, `zsh`, `fish` or `powershell`
on stdout; see [Shell completions](../installation.md#shell-completions). The
script completes commands, subcommands, options and their fixed values, and
asks cx for what depends on the project (binaries, examples, tests, features,
profiles, workspace members, dependencies) through a hidden
`cx __complete`, which only reads `cx.toml` and `cx.lock`.

`cx completions man <DIR>` writes man pages instead: `cx.1` and one page per
command and subcommand (`cx-build.1`, `cx-cache-gc.1`, ...), generated from the
same command table as `--help`; see [Man pages](../installation.md#man-pages).
Files whose text is unchanged keep their timestamps.

## cx login / cx logout

```
cx login [--registry <NAME>]
cx logout [--registry <NAME>]
```

`login` reads a token from standard input and stores it for the registry
(default: the default registry) with the registry's first
[credential provider](../configuration.md#credential-providers): by default
in `~/.config/cx/credentials.toml` (mode `0600`). `logout` removes it.

## cx-registry

```
cx-registry init <ROOT> [--url <URL>] [--signing-key <FILE>]
cx-registry serve <ROOT> [--listen <HOST:PORT>] [--tokens <FILE>] [--signing-key <FILE>] [--max-upload <MIB>]
cx-registry token add <ROOT> --name <NAME> [--scope <SCOPE>]... [--package <GLOB>]... [--tokens <FILE>]
cx-registry token list <ROOT> [--tokens <FILE>]
cx-registry token remove <ROOT> <NAME> [--tokens <FILE>]
cx-registry user add|remove <ROOT> <NAME> [--tokens <FILE>]
cx-registry user list <ROOT>
cx-registry team add <ROOT> <NAME> [--member <USER>]...
cx-registry team list <ROOT>
cx-registry team remove <ROOT> <NAME>
cx-registry owner list <ROOT> <PACKAGE>
cx-registry owner add|remove <ROOT> <PACKAGE> <OWNER>
```

A separate program, installed next to `cx`: a small registry server. See
[Running a registry](../publishing.md#running-a-registry-cx-registry).

| Option | Meaning |
| --- | --- |
| `--url <URL>` | `init`: write an absolute `api` URL (default: `api`, relative to the index) |
| `--signing-key <FILE>` | sign `config.toml` (`init`) and every changed index file (`serve`) |
| `--listen <HOST:PORT>` | where to listen (default `127.0.0.1:8080`; port `0` picks a free one) |
| `--tokens <FILE>` | the tokens file (default `<ROOT>/.cx-registry/tokens.toml`) |
| `--max-upload <MIB>` | the largest accepted upload (default 64) |
| `--name <NAME>` | the new token's name |
| `--scope <SCOPE>` | `publish`, `yank` or `owners` (repeatable; default `publish` and `yank`, all three with `--user`) |
| `--package <GLOB>` | only for matching packages (repeatable; default all) |
| `--user <USER>` | `token add`: the token's user, who may then only publish and yank packages they own (see [Package owners](../publishing.md#package-owners)) |
| `--member <USER>` | `team add`: a member (repeatable; added to an existing team's members) |

`user add` creates a user and prints their first token (named after them).
`owner` changes any package's owners as the administrator, and is logged.

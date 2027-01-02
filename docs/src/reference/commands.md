# Commands {#reference-commands}

Every command, generated from cx's command table by `cx help --format markdown`, so it always
matches what this cx accepts. `cx <command> --help` (or `cx help <command>`) prints the same in
the terminal, `-h` a shorter form, and `cx completions man <DIR>` writes it as man pages.
Commands with subcommands (`cache`, `config`, `fuzz`, `index`, `owner`, `self`, `skills`, `tools`,
`toolchain` and `target`) list them, and each subcommand has its own help: `cx cache gc --help` or
`cx help cache gc`. The command's options (such as `--registry` for `cx owner`) go before or after
the subcommand's name.

## Options for every command

These come before the command (`cx -v build`). The first four also work after it, and `-h`/`--help` with every command, so the commands' tables below leave them out.

| Option | Meaning |
| --- | --- |
| `-q, --quiet` | Do not print cx status messages |
| `-v, --verbose` | Print the commands cx runs. Also its HTTP requests, and the full output of CMake and the build tool. |
| `--color <WHEN>` | Use colors: auto (default), always or never |
| `--offline` | Never use the network; use cached registry data and git clones |
| `--list` | List commands, aliases and external `cx-*` commands. See [Aliases and external commands](../extending.md). |
| `-V, --version` | Print cx's version. `cx version` prints the package's version instead. |
| `-h, --help` | Print help. `--help` with the commands' descriptions and the options' details, `-h` without. |

A name that isn't a built-in command runs an alias from `[alias]`, else a `cx-<name>` program (see
[Aliases and external commands](../extending.md)); `cx help <name>` explains an alias or runs
`cx-<name> --help`.

Most commands also take the feature and workspace options: `-F`/`--features`,
`--no-default-features` and `--all-features` (see [Features](../features.md)), `-p`/`--package`
and `--workspace` (see [Workspaces](../workspaces.md)), and `--message-format json` for
[JSON lines](../output.md) on stdout. Each command's table lists the ones it takes.

## Exit codes

| Code | Name | Meaning |
| --- | --- | --- |
| `0` | | success |
| `1` | `other` | any other error |
| `2` | `usage` | usage error: an unknown command or option, a bad argument |
| `3` | `invalid-manifest` | an invalid `cx.toml` or configuration file, or no `cx.toml` at all |
| `4` | `resolution-failed` | the dependencies could not be resolved |
| `5` | `network` | a network or registry error, including what `--offline` can't find in the cache |
| `6` | `build-failed` | the build failed (configuring, compiling or linking; `cx check`'s errors too) |
| `7` | `tests-failed` | tests failed |
| `8` | `lockfile-changed` | `--locked` would change `cx.lock` (or `cx-conan.lock`, `cx-xmake.lock`) |
| `9` | `audit-findings` | `cx audit` found advisories or policy violations |

`cx run`, `cx bench`, `cx fuzz`, `cx x` and [external commands](../extending.md) exit with the
program's own code. With `--message-format json`, the last line is an
[`exit` message](../output.md) with the code and its name. See
[Coding agents](../agents.md#exit-codes).

## cx new

Create a new cx package in a new directory

**Usage:** `cx new [OPTIONS] <PATH>`

Writes `cx.toml`, a `src/main.cpp` (or with `--lib`, a library's `include/`, `src/` and `tests/`)
and a `.gitignore` that ignores `/target`. It runs `git init` unless `--vcs none` is given or the
directory is already inside a git work tree, fills `package.authors` from git as `--author-from`
says, and never overwrites a file. `cx init` does the same in an existing directory.

With `--template`, the package starts from a template instead: a directory, a git URL, a name from
`[templates]` in the configuration, or one of cx's own (`embedded-cortex-m`, see
[Bare-metal targets](../embedded.md)). Its placeholders take their values from `--define`, else a
prompt on a terminal, else their defaults. See
[Project templates](../getting-started.md#project-templates).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<PATH>` | Directory to create |

**Options:**

| Option | Description |
| --- | --- |
| `--lib` | Create a library package (default: binary) |
| `--bin` | Create a binary package |
| `--c` | Create a C package instead of C++ |
| `--std <N>` | Language standard (default: C++23 / C17) |
| `--modules` | Use C++ modules and `import std;` instead of headers (C++23 or newer). A module interface in `src/` and `import-std = true`; warns when the compiler found can't `import std`. See [C++20 modules](../modules.md#import-std). |
| `--name <NAME>` | Package name (default: the directory name) |
| `--vcs <VCS>` | Initialize a version control repository: git (default) or none |
| `--author-from <SOURCE>` | Fill in `package.authors`: auto (default: from git, if it knows you), git or none |
| `--template <SOURCE>` | Start from a template: a directory, a git URL (`?dir=` for a subdirectory) or a name from `[templates]`. Or one of cx's own: `embedded-cortex-m`. See [Project templates](../getting-started.md#project-templates). |
| `-D, --define <KEY=VALUE>` | With --template: a placeholder's value (repeatable) |
| `--tag <TAG>` | With a git --template: the tag to use |
| `--branch <BRANCH>` | With a git --template: the branch to use |
| `--rev <REV>` | With a git --template: the commit to use |

## cx init

Create a new cx package in an existing directory

**Usage:** `cx init [OPTIONS] [PATH]`

Like `cx new`, in an existing directory (default: `.`); it never overwrites files.

- **`--from`** drafts cx.toml from the project's `CMakeLists.txt` and `vcpkg.json` without running
  anything: what can't be translated faithfully becomes a note, never a guess. See
  [Importing an existing project](../importing.md).
- **`--cmake-preset`** keeps the CMake build and gets cx.toml's dependencies from cx: it writes a
  cx.toml with `build = "cmake"` (if there is none), `cx-provider.cmake` and a `cx` preset in
  `CMakePresets.json`. See [Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[PATH]` | Directory (default: .) |

**Options:**

| Option | Description |
| --- | --- |
| `--lib` | Create a library package (default: binary) |
| `--bin` | Create a binary package |
| `--c` | Create a C package instead of C++ |
| `--std <N>` | Language standard (default: C++23 / C17) |
| `--modules` | Use C++ modules and `import std;` instead of headers (C++23 or newer). A module interface in `src/` and `import-std = true`; warns when the compiler found can't `import std`. See [C++20 modules](../modules.md#import-std). |
| `--name <NAME>` | Package name (default: the directory name) |
| `--vcs <VCS>` | Initialize a version control repository: git (default) or none |
| `--author-from <SOURCE>` | Fill in `package.authors`: auto (default: from git, if it knows you), git or none |
| `--from <FILE>` | Draft cx.toml from an existing CMakeLists.txt or vcpkg.json (repeatable: both). See [Importing an existing project](../importing.md). |
| `--dry-run` | With --from: print the cx.toml instead of writing it |
| `--cmake-preset` | Keep the CMake build: add a `cx` preset to CMakePresets.json that gets cx.toml's dependencies from cx (and a cx.toml with `build = "cmake"` if there is none) |

## cx check

Check the current package for errors without generating code or linking

**Usage:** `cx check [OPTIONS]`

Compiles for errors only (`-fsyntax-only`, MSVC `/Zs`), without generating code or linking. CUDA
files compiled by nvcc, which has no syntax-only mode, are compiled to a throwaway object instead.
See [cx check](../dev-tools.md#cx-check).

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--deny-warnings` | Treat the package's warnings as errors (also CX_DENY_WARNINGS=1). Dependencies are never compiled with warnings. See [Warnings and lints](../profiles.md#warnings-and-lints). |
| `--all-targets` | Also check tests, examples and benches |
| `--unused-deps` | Warn about dependencies none of the package's files include. See [Unused dependencies](../dev-tools.md#unused-dependencies). |
| `--each-feature` | Build once per feature on its own, plus with none and all (in target/cx-features/). See [Feature combinations](../dev-tools.md#feature-combinations). |
| `--feature-powerset` | Build once per combination of features (in target/cx-features/) |
| `--depth <N>` | With --feature-powerset: combine at most N features |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx expand

Print a source file after the preprocessor, with the build's flags and defines

**Usage:** `cx expand [OPTIONS] <FILE>`

Prints the file on stdout, with the build's exact flags and defines (`CX_FEATURE_*` included) from
`compile_commands.json`. See [cx expand and cx asm](../dev-tools.md#cx-expand-and-cx-asm).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<FILE>` | A source file of the package or of a dependency |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--line-markers` | Keep the preprocessor's `# <line> "<file>"` lines |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx asm

Print the assembly the compiler generates for a source file, or for the functions matching FILTER

**Usage:** `cx asm [OPTIONS] <FILE> [FILTER]`

Prints the assembly without the assembler's bookkeeping, or only the functions whose demangled
name (or symbol) contains `FILTER`. `--release` shows optimized code. See
[cx expand and cx asm](../dev-tools.md#cx-expand-and-cx-asm).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<FILE>` | A source file of the package or of a dependency |
| `[FILTER]` | Only functions whose demangled name contains FILTER |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--intel` | Intel syntax (x86) |
| `--att` | AT&T syntax (x86) |
| `--source` | Interleave the source lines |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx debug

Build, then start a binary, example or test program under a debugger

**Usage:** `cx debug [OPTIONS] [-- <ARGS>...]`

Starts the program `cx run` would run (or `--bin`, `--example`, `--test <NAME>`) with `ARGS`.
Programs run in the current directory, test programs in their package's directory, as `cx test`
runs them. The default debugger is LLDB for Clang and on macOS, Visual Studio's for MSVC, and GDB
otherwise. See [cx debug](../dev-tools.md#cx-debug).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | Arguments passed to the program |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--bin [<NAME>]` | Binary to debug (default: the one `cx run` runs; no NAME lists them) |
| `--example [<NAME>]` | Example to debug (no NAME lists them) |
| `--test <NAME>` | Test program to debug (run in its package's directory) |
| `--debugger <NAME>` | `gdb`, `lldb`, `vs`, or a debugger's path (default: follows the compiler) |
| `--gdb-port <PORT>` | With a QEMU runner (`--target`): the port it waits on (default 1234) |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx build

Compile the current package and its dependencies

**Usage:** `cx build [OPTIONS]`

Output goes to `target/<profile>/` (`target/<TRIPLE>/<profile>/` with `--target`). On a terminal,
the build's output becomes a progress bar with the compilers' diagnostics and a count of warnings;
`-v` shows everything. See [Profiles](../profiles.md) and [Build output and JSON](../output.md).

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--deny-warnings` | Treat the package's warnings as errors (also CX_DENY_WARNINGS=1). Dependencies are never compiled with warnings. See [Warnings and lints](../profiles.md#warnings-and-lints). |
| `--bins` | Build the binaries (they are always built) |
| `--tests` | Also build the test executables |
| `--examples` | Also build the examples |
| `--example [<NAME>]` | Also build this example (repeatable; no NAME lists them) |
| `--benches` | Also build the benchmarks |
| `--all-targets` | Also build tests, examples and benchmarks |
| `--timings [<KIND>]` | Write a report of where the time went to target/cx-timings/: `html` (default), `json` (also `timing-info` messages) or `trace` (also Clang's -ftime-trace of the package). See [Build timings](../output.md#build-timings). |
| `--unused-deps` | Warn about dependencies none of the package's files include. See [Unused dependencies](../dev-tools.md#unused-dependencies). |
| `--each-feature` | Build once per feature on its own, plus with none and all (in target/cx-features/). See [Feature combinations](../dev-tools.md#feature-combinations). |
| `--feature-powerset` | Build once per combination of features (in target/cx-features/) |
| `--depth <N>` | With --feature-powerset: combine at most N features |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx run

Build and run a binary or example of the package, or a single-file program

**Usage:** `cx run [OPTIONS] [SCRIPT] [-- <ARGS>...]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[SCRIPT]` | A C or C++ file with an embedded manifest to build and run instead (see --script) |
| `[ARGS]...` | Arguments passed to the program |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--deny-warnings` | Treat the package's warnings as errors (also CX_DENY_WARNINGS=1). Dependencies are never compiled with warnings. See [Warnings and lints](../profiles.md#warnings-and-lints). |
| `--bin [<NAME>]` | Binary to run (default: the only one, or `default-run`; no NAME lists them) |
| `--example [<NAME>]` | Example to run (no NAME lists them) |
| `--script` | SCRIPT is a single-file program, whatever its extension (for `#!` lines) |
| `--coverage` | Build with the `coverage` profile and measure the package's own code. Builds into `target/coverage/`, runs, then prints the coverage. See [Coverage and fuzzing](../testing.md#coverage). |
| `--report <KIND>` | With --coverage: `summary` (default), `html`, `lcov` or `cobertura`. `html` is written to `target/coverage/report/`, `lcov` to `target/coverage/lcov.info` and `cobertura` to `target/coverage/cobertura.xml`. |
| `--output <PATH>` | With --report: where to write it (default: in target/coverage/) |
| `--include-deps` | With --coverage: measure the dependencies too |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx test

Build and run the tests in tests/

**Usage:** `cx test [OPTIONS] [FILTER] [-- <ARGS>...]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[FILTER]` | Only run tests whose name contains FILTER (inside a member: its stem) |
| `[ARGS]...` | Arguments passed to ctest |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--deny-warnings` | Treat the package's warnings as errors (also CX_DENY_WARNINGS=1). Dependencies are never compiled with warnings. See [Warnings and lints](../profiles.md#warnings-and-lints). |
| `--test <NAME>` | Only run this test program (repeatable). The whole name or the stem; with a test framework, all of the program's cases. |
| `--exact` | FILTER must match the whole name (or the stem) |
| `--no-fail-fast` | Run every test, even after one failed |
| `--timeout <SECS>` | Seconds each test program may run (default: `test.timeout`, else none). With a test framework, each case may run this long. |
| `--junit <FILE>` | Also write a JUnit XML report to FILE. ctest's report. |
| `--list` | Print the names of the tests, and run none |
| `--coverage` | Build with the `coverage` profile and measure the package's own code. Builds into `target/coverage/`, runs, then prints the coverage. See [Coverage and fuzzing](../testing.md#coverage). |
| `--report <KIND>` | With --coverage: `summary` (default), `html`, `lcov` or `cobertura`. `html` is written to `target/coverage/report/`, `lcov` to `target/coverage/lcov.info` and `cobertura` to `target/coverage/cobertura.xml`. |
| `--output <PATH>` | With --report: where to write it (default: in target/coverage/) |
| `--include-deps` | With --coverage: measure the dependencies too |
| `--unused-deps` | Warn about dependencies none of the package's files include. See [Unused dependencies](../dev-tools.md#unused-dependencies). |
| `--each-feature` | Build once per feature on its own, plus with none and all (in target/cx-features/). See [Feature combinations](../dev-tools.md#feature-combinations). |
| `--feature-powerset` | Build once per combination of features (in target/cx-features/) |
| `--depth <N>` | With --feature-powerset: combine at most N features |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx watch

Run a cx command (default: `check`) again whenever the package's files change

**Usage:** `cx watch [OPTIONS] [-- <ARGS>...]`

Runs the command again when the files change during a run. With neither `-x` nor a command, it
runs `cx check`. See [Formatting, linting and documentation](../dev-tools.md#cx-watch).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | The cx command and its arguments, e.g. `test parser` or `run -- --port 8080` |

**Options:**

| Option | Description |
| --- | --- |
| `-x, --exec <COMMAND>` | A cx command to run, such as 'cx test' (repeatable; in order). The commands stop at the first one that fails. |
| `--no-clear` | Don't clear the screen before each run |

## cx fuzz

Build the libFuzzer targets in fuzz/ (the `fuzz` profile, with Clang) and run them

**Usage:** `cx fuzz [OPTIONS] <COMMAND>`

Builds into `target/fuzz/` with the `fuzz` profile (or another one built on it). Crashes are
written to `target/fuzz/artifacts/<NAME>/`, new inputs to `target/fuzz/corpus/<NAME>/` (the seeds
in `fuzz/corpus/<NAME>/` stay as they are). The exit code is libFuzzer's. See
[Coverage and fuzzing](../testing.md#fuzzing).

**Options:**

| Option | Description |
| --- | --- |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

**Commands:**

| Command | Description |
| --- | --- |
| `cx fuzz list` | List the fuzz targets |
| `cx fuzz run` | Build a fuzz target and run it until Ctrl-C, a crash or `--time` |
| `cx fuzz reproduce` | Build a fuzz target and run it once on an input, such as a crash |
| `cx fuzz minimize` | Minimize a fuzz target's corpus in target/fuzz/corpus/ |

### cx fuzz list

List the fuzz targets

**Usage:** `cx fuzz list [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

### cx fuzz run

Build a fuzz target and run it until Ctrl-C, a crash or `--time`

**Usage:** `cx fuzz run [OPTIONS] [NAME] [-- <ARGS>...]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `[NAME]` | The fuzz target |
| `[ARGS]...` | Arguments passed to libFuzzer |

**Options:**

| Option | Description |
| --- | --- |
| `--time <SECS>` | Stop after SECS seconds (default: until Ctrl-C or a crash) |
| `--all` | Run every fuzz target, one after the other (needs --time) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

### cx fuzz reproduce

Build a fuzz target and run it once on an input, such as a crash

**Usage:** `cx fuzz reproduce [OPTIONS] [NAME] [INPUT] [-- <ARGS>...]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `[NAME]` | The fuzz target |
| `[INPUT]` | The input to run once |
| `[ARGS]...` | Arguments passed to libFuzzer |

**Options:**

| Option | Description |
| --- | --- |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

### cx fuzz minimize

Minimize a fuzz target's corpus in target/fuzz/corpus/

**Usage:** `cx fuzz minimize [OPTIONS] [NAME] [-- <ARGS>...]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `[NAME]` | The fuzz target |
| `[ARGS]...` | Arguments passed to libFuzzer |

**Options:**

| Option | Description |
| --- | --- |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx bench

Build the benchmarks in benches/ (release profile) and run them

**Usage:** `cx bench [OPTIONS] [-- <ARGS>...]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | Arguments passed to each benchmark |

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--debug` | Build with the `debug` profile instead of `release` |
| `--profile <NAME>` | Build with the given profile (default: `release`) |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--bench <NAME>` | Only run this benchmark |
| `--save-baseline <NAME>` | Store the results as the baseline NAME (in target/bench/) |
| `--baseline <NAME>` | Compare the results with the baseline NAME |
| `--threshold <PCT>` | With --baseline: fail if a benchmark got more than PCT% slower. `3%` or `3`. A change within the two runs' noise never fails. |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx clean

Remove the target directory

**Usage:** `cx clean [OPTIONS]`

Without options, deletes `target/`. `--release`, `--debug` or `--profile <NAME>` delete only one
profile's directory. `--gc` deletes only stale directories: profiles no longer in `cx.toml`, and
`--target` triples not built for 90 days.

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Only remove release artifacts |
| `--debug` | Only remove debug artifacts |
| `--profile <NAME>` | Only remove the artifacts of this profile |
| `--target <TRIPLE>` | Only remove the artifacts built for this target |
| `--gc` | Only remove stale directories: removed profiles, targets unused for 90 days |

## cx cache

Show or clean up cx's cache (downloads, checkouts, compiled dependencies, tools)

**Usage:** `cx cache [OPTIONS] <COMMAND>`

See [Build caches](../build-cache.md#cleaning-up-the-cache).

**Commands:**

| Command | Description |
| --- | --- |
| `cx cache info` | Show where the cache is, and its entries, size and oldest use by kind |
| `cx cache gc` | Remove entries that weren't used for a while (never what this project's cx.lock needs) |
| `cx cache clean` | Remove every cache entry (or every one of the given kinds) |

### cx cache info

Show where the cache is, and its entries, size and oldest use by kind

**Usage:** `cx cache info [OPTIONS]`

### cx cache gc

Remove entries that weren't used for a while (never what this project's cx.lock needs)

**Usage:** `cx cache gc [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--max-age <AGE>` | Remove what wasn't used for this long, e.g. 30d (default: 90d) |
| `--max-size <SIZE>` | Then remove the least recently used until this much is left, e.g. 10GiB |
| `--kind <KIND>` | Only this kind: registry, index, git, artifacts, tools, toolchains, install, scripts, patched, conan, std-modules, runs or index-checks (repeatable) |
| `--dry-run` | Show what would be removed, and remove nothing |

### cx cache clean

Remove every cache entry (or every one of the given kinds)

**Usage:** `cx cache clean [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--kind <KIND>` | Only this kind: registry, index, git, artifacts, tools, toolchains, install, scripts, patched, conan, std-modules, runs or index-checks (repeatable) |
| `--dry-run` | Show what would be removed, and remove nothing |

## cx add

Add a dependency to cx.toml

**Usage:** `cx add [OPTIONS] <NAME[@REQ]>`

With no source option, it adds a registry dependency. Without a requirement, it writes
`"^<resolved version>"`. Then it resolves again; if that fails, cx.toml is left as it was.

Adding a dependency that already exists replaces its entry. A dependency declared in another
section (say, a platform's) must be removed first. On `cx add`, `--package` and `--features` are
the dependency's `find_package` name and features, not the workspace member and the package's
features.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME[@REQ]>` | Dependency name, optionally with a version requirement |

**Options:**

| Option | Description |
| --- | --- |
| `--git <URL>` | Git repository URL |
| `--tag <TAG>` | Git tag to use |
| `--branch <BRANCH>` | Git branch to use |
| `--rev <REV>` | Git revision (commit) to use |
| `--path <PATH>` | Local path to the dependency |
| `--system` | Use an installed package found with CMake's find_package() |
| `--vcpkg` | Install the vcpkg port NAME, then find it with find_package() |
| `--conan [<REFERENCE>]` | Install with Conan (`openssl/3.3.2`; no REFERENCE: NAME at any version), then find_package() it. See [Conan](../dependencies.md#conan). |
| `--remote <REMOTE>` | With --conan: the Conan remote to install from |
| `--xmake [<SPEC>]` | Install with xrepo (`glfw 3.4`; no SPEC: NAME), linked as NAME::NAME. See [xmake](../dependencies.md#xmake). |
| `--pkg-config <MODULE>` | Use an installed library found with pkg-config (implies --system). `--version` is then the module's requirement. See [pkg-config](../dependencies.md#pkg-config). |
| `--build-system <SYSTEM>` | How a git/path source without cx.toml builds: cmake, configure, scons |
| `--lib <NAME>` | Library a configure/SCons project builds (repeatable; default: NAME) |
| `--registry <NAME>` | Registry to use (default: $CX_REGISTRY) |
| `--package <NAME>` | find_package() name for --system or --vcpkg (default: NAME) |
| `--version <VERSION>` | Version requirement (registry), exact version (plain CMake git/path), or minimum (--system, --vcpkg) |
| `--component <NAME>` | find_package() component for --system or --vcpkg (repeatable) |
| `--target <TARGET>` | CMake target to link (repeatable; default: guessed) |
| `--option <KEY=VALUE>` | CMake option for the dependency (repeatable) |
| `--dev` | Add as a dev-dependency (only used by tests) |
| `--optional` | Only include the dependency when a feature enables it |
| `-F, --features <LIST>` | Features of the dependency to enable (comma-separated, repeatable) |
| `--no-default-features` | Do not enable the dependency's `default` feature |
| `--public` | Part of the library's interface: users get its headers too. Writes `public = true`. |
| `--build` | Add to [build-dependencies]: a tool whose binaries `[[generate]]` runs |
| `--platform <COND>` | Only on these platforms: `cfg(...)` or a triple ([target.&lt;COND&gt;.dependencies]) |
| `--script <FILE>` | Edit the manifest embedded in this single-file program instead of cx.toml. See [Single-file programs](../scripts.md). |

## cx remove

Remove a dependency from cx.toml

**Usage:** `cx remove [OPTIONS] <NAME>`

Then it resolves again. A platform-specific dependency is removed from its `[target.*]` section.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | Dependency name |

**Options:**

| Option | Description |
| --- | --- |
| `--dev` | Remove from dev-dependencies |
| `--script <FILE>` | Edit the manifest embedded in this single-file program instead |

## cx update

Update locked dependencies to the newest versions allowed by cx.toml

**Usage:** `cx update [OPTIONS] [-- <ARGS>...]`

Resolves again, ignoring the locked versions of the packages named (default: all of them), and
writes `cx.lock`. It also forgets the pinned versions of [Conan and xmake](../dependencies.md#conan)
packages (`cx-conan.lock`, `cx-xmake.lock`), which the next build pins again. Options may come
before or after the package names. See [Updating](../lockfile.md#updating).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | Only update these packages (default: all) |

**Options:**

| Option | Description |
| --- | --- |
| `--resolution <STRATEGY>` | Prefer `highest` (default) or `lowest` allowed versions |
| `--precise <VERSION>` | Lock the one package named to exactly VERSION, keeping everything else. See [Updating](../lockfile.md#updating). |
| `--exclude-newer <TIME>` | Leave out versions published after TIME (`2026-11-01` or RFC 3339), instead of `resolver.exclude-newer`. See [Resolving as of a date](../dependencies.md#resolving-as-of-a-date). |
| `--cooldown <DURATION>` | Leave out versions younger than DURATION (`7d`, `12h`; `0` for none), instead of `resolver.cooldown` |
| `--upgrade` | Raise the requirements in cx.toml first, as `cx upgrade` does. The same as [`cx upgrade`](#cx-upgrade) with the same packages; not with `--precise`, `--resolution`, `--script`, `--exclude-newer` or `--cooldown`. |
| `--incompatible` | With --upgrade: also move to releases the requirement doesn't allow |
| `--dry-run` | With --upgrade: show what would change, and change nothing |
| `--script <FILE>` | Resolve this single-file program, and write `<FILE>.lock` next to it |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx upgrade

Raise the version requirements in cx.toml to the newest releases, then update cx.lock

**Usage:** `cx upgrade [OPTIONS] [-- <ARGS>...]`

Raises the registry requirements in `cx.toml` to the newest compatible releases (`fmt = "^10.1"` to
`"^10.2.1"`), keeping each operator and the rest of the file, then resolves again and writes
`cx.lock`. If resolving fails, every `cx.toml` is restored. Pinned (`=1.2.3`) and bounded
(`>=1, <2`) requirements change only when named. `cx update --upgrade` is the same command. See
[Upgrading requirements](../dependencies.md#upgrading-requirements).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | Only upgrade these dependencies (default: all; pinned and bounded ones only when named) |

**Options:**

| Option | Description |
| --- | --- |
| `--incompatible` | Also move to releases the requirement doesn't allow (^1 -&gt; ^2) |
| `--dry-run` | Show what would change, and change nothing |
| `--locked` | Refused: `cx upgrade` exists to change cx.toml and cx.lock |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx lock

Resolve the dependencies and write cx.lock, building nothing (also resolves merge conflicts)

**Usage:** `cx lock [OPTIONS] [BASE] [OURS] [THEIRS]`

A `cx.lock` with merge-conflict markers is resolved: every version either side pinned is preferred
(see [merge conflicts](../lockfile.md#merge-conflicts)). `--merge` is git's merge driver for
cx.lock (`cx lock --merge %O %A %B`): it merges entry by entry and never resolves.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[BASE]` | With --merge: the merge base's cx.lock (git's %O) |
| `[OURS]` | With --merge: our cx.lock, which receives the result (git's %A) |
| `[THEIRS]` | With --merge: their cx.lock (git's %B) |

**Options:**

| Option | Description |
| --- | --- |
| `--check` | Fail if cx.lock is out of date or conflicted, and change nothing |
| `--merge` | Merge BASE, OURS and THEIRS into OURS (a git merge driver) |

## cx tree

Display the dependency tree

**Usage:** `cx tree [OPTIONS]`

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

**Options:**

| Option | Description |
| --- | --- |
| `--locked` | Fail if cx.lock needs to change |
| `--target <TRIPLE>` | Show the dependencies used for this target |
| `-i, --invert <NAME>` | Show what depends on NAME, up to the root |
| `--depth <N>` | Show only N levels below the first line |
| `-e, --edges <KIND>` | `features`: also show which features each edge enables. `(enables color via pretty)` is the parent's `pretty` feature, a bare name the declaration's `features`. |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx why

Show why a package (or a feature, NAME[FEATURE]) is a dependency, or which setting adds a define, flag or compiler

**Usage:** `cx why [OPTIONS] [NAME[FEATURE]]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[NAME[FEATURE]]` | The package, optionally with one of its features |

**Options:**

| Option | Description |
| --- | --- |
| `--locked` | Fail if cx.lock needs to change |
| `--target <TRIPLE>` | Use the dependencies and toolchain of this target |
| `--define <NAME>` | Show which settings define NAME, for which packages |
| `--flag <FLAG>` | Show which settings add FLAG (e.g. `-fsanitize=address`, `-O2`) |
| `--toolchain` | Show the C and C++ compilers and which setting chose them |
| `--source <FILE>` | Show what compiles FILE, with which settings and command line |
| `-r, --release` | Explain the settings of the `release` profile |
| `--profile <NAME>` | Explain the settings of this profile (default: `debug`) |
| `--deny-warnings` | Explain the settings as `--deny-warnings` would build |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx search

Search the registry for packages by name and description

**Usage:** `cx search [OPTIONS] <QUERY>`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `<QUERY>` | Text to look for (an empty QUERY lists every package) |

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry to search (default: the default registry) |
| `--limit <N>` | Show at most N packages (default: 20) |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx info

Show a package from the registry: versions, features, dependencies

**Usage:** `cx info [OPTIONS] <NAME[@REQ]>`

Shows one version of a package: description, license, language standard, whether it's a cx
package or plain CMake (and whether it runs build scripts), CMake targets, the archive's URL,
features, dependencies, and every version (yanked ones marked). Without `@REQ`, the newest version
that isn't yanked (releases before pre-releases); `@1.2.3` is that exact version, `@^1` the newest
matching one. With `--message-format json`, it writes one `package-info` message (with `--usage`:
one `usage` message).

A package with CUDA or HIP sources shows `gpu: cuda` (or `hip`): building it needs that toolkit,
unless its GPU code is behind a feature (see [GPU code](../gpu.md)).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME[@REQ]>` | The package, and optionally a version or requirement (default: the newest) |

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry to look in (default: the default registry) |
| `--usage` | Print the package's usage notes for coding agents (downloads it) |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx outdated

Show dependencies with newer versions: compatible with cx.toml, or not

**Usage:** `cx outdated [OPTIONS]`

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

**Options:**

| Option | Description |
| --- | --- |
| `--depth <N>` | Also show dependencies of dependencies, N levels deep (default: 1) |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx generate

Write the CMake project for IDEs and print its path

**Usage:** `cx generate [OPTIONS]`

Resolves, runs the packages' [build scripts](../build-scripts.md#buildc-and-buildcpp) as for a
debug build, writes the generated CMake project, and prints the path of its `CMakeLists.txt`.

**Options:**

| Option | Description |
| --- | --- |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx cmake-provider

Resolve and fetch the dependencies for a CMake project, and print the provider.cmake to pass to CMake

**Usage:** `cx cmake-provider [OPTIONS]`

For a CMake project with a cx.toml (`build = "cmake"`): resolves and fetches the dependencies
(writing `cx.lock`), writes their CMake and a `provider.cmake` into `target/cx/provider/`, and
prints that file's path, to pass to CMake as `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`. See
[Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).

**Options:**

| Option | Description |
| --- | --- |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx metadata

Print the resolved packages, their targets and the build paths as JSON

**Usage:** `cx metadata [OPTIONS]`

Resolves without building and prints one JSON document; `--profile` and `--release` change the
directories it names. See [Build output and JSON](../output.md#cx-metadata).

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx version

Print the package's version (each member's in a workspace); `cx --version` prints cx's

**Usage:** `cx version [OPTIONS]`

Prints the version from `cx.toml`, like `uv version`: `mylib 1.2.0`. In a workspace it prints one
line per member (at the root every member, inside a member that member). For cx's own version,
use `cx --version`, or `cx self version` for its platform and path too.

**Options:**

| Option | Description |
| --- | --- |
| `--short` | Print only the version number |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx index

Manage a static registry index: signing keys, signatures and search.toml

**Usage:** `cx index [OPTIONS] <COMMAND>`

See [Signed indexes](../security.md#signed-indexes), [Search](../registries.md#search) and
[Maintaining an index of upstream libraries](../registries.md#maintaining-an-index-of-upstream-libraries).

**Commands:**

| Command | Description |
| --- | --- |
| `cx index keygen` | Write a new secret signing key, and print its public key |
| `cx index sign` | Sign every index file in a directory, or one file |
| `cx index search` | Write search.toml (what `cx search` reads) from the index's package files |
| `cx index init` | Start the repository of an index: config.toml, and GitHub workflows that check, update and publish it |
| `cx index import` | Draft entries from vcpkg ports or Conan recipes |
| `cx index check` | Build versions as a user would, with nothing from the cache |
| `cx index lint` | Check entries without building them: fields, overlays, dependencies, and that published versions stay |
| `cx index revise` | Copy a published entry as its next revision, to repair it there |
| `cx index overlay` | Write the CMakeLists.txt of an entry's overlay, or bring its checksums up to date |
| `cx index archives` | Download upstream's archives, and report those that changed or are gone |
| `cx index bump` | Add upstream's newest releases of packages |
| `cx index site` | Write the index's website: a page per package, index.json and a feed of new versions |
| `cx index pubkey` | Print the public key of a secret key |

### cx index keygen

Write a new secret signing key, and print its public key

**Usage:** `cx index keygen [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--out <FILE>` | Where to write the secret key (never over an existing file) |

### cx index sign

Sign every index file in a directory, or one file

**Usage:** `cx index sign [OPTIONS] [PATH]`

Writes `<file>.sig` next to every index file, and `files.toml`: the signed list of them all with their
checksums and the time. cx refuses a file that isn't the listed one, so nobody can serve an old copy of it.
With `--valid-for 14d`, cx also refuses the whole index when it wasn't signed again for that long: use it where
a schedule signs the index, as in the workflows of `cx index init`. Signing again keeps the time that was given
before; `--valid-for 0` removes it. See [Signed indexes](../security.md#signed-indexes).

A single file, such as a release's `cx-release.toml`, only gets its signature.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[PATH]` | The index directory (default: .), or one file such as a release's cx-release.toml |

**Options:**

| Option | Description |
| --- | --- |
| `--key <FILE>` | The secret key to sign with |
| `--valid-for <TIME>` | cx refuses the index after this long unless it is signed again (`14d`; default: as before, or never) |

### cx index search

Write search.toml (what `cx search` reads) from the index's package files

**Usage:** `cx index search [OPTIONS] [DIR]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `[DIR]` | The index directory (default: .) |

**Options:**

| Option | Description |
| --- | --- |
| `--key <FILE>` | Also sign search.toml with this secret key |

### cx index init

Start the repository of an index: config.toml, and GitHub workflows that check, update and publish it

**Usage:** `cx index init [OPTIONS] [DIR]`

Writes `config.toml`, a README and three GitHub workflows: one builds the versions a pull request
changes, one proposes upstream's new releases every night, and one signs the index and publishes it with
its website on GitHub Pages. It never overwrites a file.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[DIR]` | Where to write it (default: .) |

### cx index import

Draft entries from vcpkg ports or Conan recipes

**Usage:** `cx index import [OPTIONS] <KIND> <FROM> [-- <ARGS>...]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `<KIND>` | What to read: `vcpkg` or `conan` |
| `<FROM>` | vcpkg's `ports` or conan-center-index's `recipes` directory |
| `[ARGS]...` | The ports or recipes |

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--version <VERSION>` | The recipe's version (Conan; default: the newest) |
| `--with-dependencies` | Also import the dependencies that the index lacks, first |
| `--dry-run` | Print the entries instead of adding them |

### cx index check

Build versions as a user would, with nothing from the cache

**Usage:** `cx index check [OPTIONS] [-- <ARGS>...]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | The packages, as `NAME` (its newest version) or `NAME@VERSION` |

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--profile <NAME>` | Build this profile (repeatable; default: debug and release) |
| `--target <TRIPLE>` | Cross-compile for this target instead of the host (repeatable) |
| `--header <HEADER>` | The header the test program includes (`""`: none) |
| `--record` | Write the results into the index's checks.toml |
| `--changed-since <REF>` | Check what was added or changed since this branch or commit |
| `--dependents` | With `--changed-since`: check what depends on the changed packages instead |
| `--all` | Check the newest version of every package |
| `--shard <K/N>` | Only check the K-th of N parts, to spread the work over machines |
| `--feature-sets` | Also build with no features and with all of them |
| `--link-all` | Link every object, also of packages that upstream's own CMake builds |
| `-j, --jobs <N>` | Check this many packages at once (default: 1); their output goes to log files |
| `--resume` | Skip what passed before, if nothing that could change the result is different |
| `--isolated` | Build in a container without a network or other libraries (Linux) |
| `--image <NAME>` | With `--isolated`: use this image instead of cx's own |
| `--pending` | Check what a `cx-registry` has no result for, and send it the results |
| `--registry <NAME>` | The registry of `--pending` (default: the default one) |
| `--every <TIME>` | With `--pending`: look for new versions this often (`5m`), forever |

### cx index lint

Check entries without building them: fields, overlays, dependencies, and that published versions stay

**Usage:** `cx index lint [OPTIONS]`

Prints what is wrong, each with the rule's name, and fails if anything is: a missing `description`,
`license`, `targets` or `published`; a license that isn't SPDX; an archive of a branch; a dependency the
index doesn't have; two spellings of one name; an overlay file that is missing or changed; and
`# TODO:` lines that `cx index import` left; `link-all = false` without a comment that says why; and a
revision of a version that is there twice.

With `--changed-since <REF>`, it looks at what the current branch adds or changes, and at the versions
that were there already: they can be yanked, but not changed or removed, because projects have them in
their `cx.lock`. `cx index revise` makes the entry that a repair goes into.

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--changed-since <REF>` | Only what was added or changed since this branch or commit |

### cx index revise

Copy a published entry as its next revision, to repair it there

**Usage:** `cx index revise [OPTIONS] <PACKAGE>`

Appends a copy of the version's entry with the next `revision`, a new `published` time and a copy of its
overlay, and leaves the published entry alone. Make the repair in the copy. New resolutions and `cx update`
take it; projects that have the version in their `cx.lock` keep what they have until then. See
[Repairing a published entry](../registries.md#repairing-a-published-entry).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<PACKAGE>` | The package, as `NAME` (its newest version) or `NAME@VERSION` |

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |

### cx index overlay

Write the CMakeLists.txt of an entry's overlay, or bring its checksums up to date

**Usage:** `cx index overlay [OPTIONS] <PACKAGE>`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `<PACKAGE>` | The package, as `NAME` (its newest version) or `NAME@VERSION` |

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--header-only` | The library is headers only |
| `--sources <GLOB>` | Compile these sources of the archive, such as `src/*.c` (repeatable) |
| `--include <DIR>` | Where the headers are (repeatable; default: `include`, else the top) |
| `--subdirectory <DIR>` | Upstream's CMake project is in this directory |
| `--threads` | Link the system's thread library |
| `--math` | Link the system's math library (`m`) |
| `--changed-since <REF>` | Entries of this branch or commit are published (default: the repository's default branch) |

### cx index archives

Download upstream's archives, and report those that changed or are gone

**Usage:** `cx index archives [OPTIONS]`

Compares every version that isn't yanked and has a `url` with its checksum. With `--out <DIR>`, the
archives are kept as `DIR/archives/<sha256>`, and those that are there already aren't downloaded again.
Uploaded somewhere and named as `archive-mirror` in the index's `config.toml`, cx reads them when
upstream's archive is gone. See
[Archives that change or disappear](../registries.md#archives-that-change-or-disappear).

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--out <DIR>` | Keep them as DIR/archives/&lt;sha256&gt;, for an `archive-mirror` |

### cx index bump

Add upstream's newest releases of packages

**Usage:** `cx index bump [OPTIONS] [-- <ARGS>...]`

Finds upstream's newer releases: from the repository's tags for archives on GitHub and GitLab, else
by trying the next versions in the archive's URL. The newest entry is copied with the new URL,
checksum and overlay, and checked like `cx index check`; when that fails, the index stays as it was.
`--all` goes through every package that has an upstream archive.

When an overlay lists its sources and the new release has more files in the same directories, a note
names them.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[ARGS]...` | The packages |

**Options:**

| Option | Description |
| --- | --- |
| `--index <DIR>` | The index directory (default: .) |
| `--version <VERSION>` | Upstream's version to add (default: the newest) |
| `--all` | Every package with an upstream archive |
| `--no-check` | Don't build the new version |
| `--dry-run` | Print the new entries instead of adding them |

### cx index site

Write the index's website: a page per package, index.json and a feed of new versions

**Usage:** `cx index site [OPTIONS] <DIR> <OUT>`

Writes plain files that any web server can host. The package pages show the versions, their license,
platforms (from `platforms` and `checks.toml`), dependencies and dependents. `--advisories` adds what a
checkout of an advisory database knows about them. `--repository` links each package to its entry.

`--outside <DIR>` lets the search also find the libraries of Conan, vcpkg and xmake, below the index's own
and marked as not checked, with the `cx add` line for each. It reads the checkouts `<DIR>/conan`
(conan-center-index), `<DIR>/vcpkg` and `<DIR>/xmake` (xmake-repo) as text and runs nothing in them.
See [Maintaining an index of upstream
libraries](../registries.md#maintaining-an-index-of-upstream-libraries).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<DIR>` | The index directory |
| `<OUT>` | Where to write the site |

**Options:**

| Option | Description |
| --- | --- |
| `--url <URL>` | The site's address, for the links in the feed |
| `--title <TEXT>` | The site's title (default: `cx packages`) |
| `--readme` | Download each package's newest version to show its README |
| `--advisories <DIR>` | Show the advisories of this directory on the packages' pages |
| `--repository <URL>` | The index's repository on GitHub, to link to its entries and issues |
| `--intro` | Say on the start page what cx is and how to install it |
| `--outside <DIR>` | Let the search find the packages of the `conan/`, `vcpkg/` and `xmake/` checkouts in this directory |

### cx index pubkey

Print the public key of a secret key

**Usage:** `cx index pubkey [OPTIONS]`

**Options:**

| Option | Description |
| --- | --- |
| `--key <FILE>` | The secret key |

## cx fmt

Format the package's sources with clang-format

**Usage:** `cx fmt [OPTIONS]`

Only the package's own files (in a workspace, the members'), never dependencies. A project's
`.clang-format` wins over cx's default style. See
[Formatting, linting and documentation](../dev-tools.md).

**Options:**

| Option | Description |
| --- | --- |
| `--check` | Only list files that need formatting, and fail if there are any |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx lint

Build, then run clang-tidy on the package's sources

**Usage:** `cx lint [OPTIONS]`

Fails if clang-tidy reports anything. Only the package's own files are checked, never
dependencies; a project's `.clang-tidy` wins over cx's default checks. See
[Formatting, linting and documentation](../dev-tools.md).

**Options:**

| Option | Description |
| --- | --- |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `--fix` | Apply clang-tidy's fixes |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx doc

Generate the API reference of the package and its dependencies with Doxygen into target/doc

**Usage:** `cx doc [OPTIONS]`

Documents the package and every cx package it depends on, like `cargo doc`:
`target/doc/<name>/index.html` for each, linked to each other, and `target/doc/index.html` listing
them. The feature options choose the features whose `#ifdef`s are documented. A project's
`Doxyfile` wins over cx's settings. See
[Formatting, linting and documentation](../dev-tools.md#cx-doc).

**Options:**

| Option | Description |
| --- | --- |
| `--open` | Open it in the browser |
| `--no-deps` | Don't document the dependencies |
| `--document-private-items` | Also document src/ and private members |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx audit

Check cx.lock against an advisory database, and the dependencies against cx.toml's [policy]

**Usage:** `cx audit [OPTIONS]`

The database is `--db`, `audit.database` or `CX_AUDIT_DB`. Fails on vulnerabilities, policy
violations, and with `--deny warnings` on informational advisories too. Without a database, only
`[policy]` is checked (and without either, it's an error). It never changes the resolution. See
[Security](../security.md#auditing) and [Dependency policy](../security.md#dependency-policy).

**Options:**

| Option | Description |
| --- | --- |
| `--db <URL>` | Advisory database: a git URL or directory (default: `audit.database`) |
| `--deny <KIND>` | Also fail on `warnings` (unmaintained packages and the like) (repeatable) |
| `--policy-only` | Only check [policy] (licenses, sources, denied packages) |

## cx sbom

Write a software bill of materials (CycloneDX or SPDX JSON) for the package

**Usage:** `cx sbom [OPTIONS]`

Lists what the package's build uses on this platform (or `--target`'s), from `cx.lock` and the
manifests. See [Security](../security.md#software-bill-of-materials).

**Options:**

| Option | Description |
| --- | --- |
| `--locked` | Fail if cx.lock needs to change |
| `--format <FORMAT>` | `cyclonedx` (CycloneDX 1.6, default) or `spdx` (SPDX 2.3) |
| `-o, --output <FILE>` | Write the document to FILE instead of stdout |
| `--target <TRIPLE>` | List the dependencies used for this target |
| `--include-dev` | Also list dev- and build-dependencies (marked as such) |
| `--with-vulnerabilities` | Add `cx audit`'s vulnerabilities (CycloneDX only) |
| `--db <URL>` | Advisory database for --with-vulnerabilities (default: `audit.database`) |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

## cx verify

Download every locked package again and check it against cx.lock; or build twice and compare (--rebuild)

**Usage:** `cx verify [OPTIONS]`

Downloads every locked registry archive again (ignoring the cache) and checks it against `cx.lock`
and the index; checks that locked git commits and tags are unchanged. See
[Security](../security.md#verifying-the-lockfile).

With `--rebuild`, it builds the package, then a copy of it at another path, and compares their
binaries and libraries; it fails if any differ (shown with `diffoscope` when it's installed). The
build options say what to build. See [Reproducible builds](../profiles.md#reproducible-builds).

**Options:**

| Option | Description |
| --- | --- |
| `--rebuild` | Build the package, then a copy at another path, and compare the outputs (reproducible builds) |
| `-r, --release` | Build with optimizations (the `release` profile) |
| `--profile <NAME>` | Build with the given profile (default: `debug`). Output goes to `target/<NAME>/`. See [Profiles](../profiles.md). |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |
| `--workspace` | In a workspace: every member, even inside a member's directory |

## cx install

Build a package in release mode and install its binaries (and with --lib, its library)

**Usage:** `cx install [OPTIONS] [NAME[@REQ]]`

Builds the current package, `NAME[@REQ]` from a registry, `--git <URL>` (with `--tag`, `--branch`
or `--rev`) or `--path <DIR>`, and installs its binaries. When the registry offers a
[prebuilt binary](../installing.md#prebuilt-binaries) for this machine and nothing but the
defaults is asked for (no features, profile or `--lib`), that is used instead of building.
`cx uninstall` removes what it installed. See [Installing and CMake export](../installing.md).

**Arguments:**

| Argument | Description |
| --- | --- |
| `[NAME[@REQ]]` | Install this package from the registry (default: the current package) |

**Options:**

| Option | Description |
| --- | --- |
| `--root <DIR>` | Where to install (default: $CX_INSTALL_ROOT, else ~/.local) |
| `--lib` | Also install the library, its headers and a CMake package config |
| `--git <URL>` | Install from a git repository |
| `--tag <TAG>` | Git tag |
| `--branch <BRANCH>` | Git branch |
| `--rev <REV>` | Git revision |
| `--path <DIR>` | Install the package in this directory |
| `--registry <NAME>` | Registry for NAME[\@REQ] (default: the default registry) |
| `--debug` | Install a debug build |
| `--build` | Build NAME from source even when the registry offers a prebuilt binary |
| `--profile <NAME>` | Install this profile's build (default: `release`) |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |

## cx x

Run a registry package's program without installing it: build it once (or use a prebuilt binary) and run

**Usage:** `cx x [OPTIONS] <NAME[@REQ]> [-- <ARGS>...]`

Builds the newest matching version once in `<cache>/runs/` (or unpacks a prebuilt binary) and runs
it with `ARGS`; the program's exit code is `cx x`'s. See
[Running a tool without installing it](../installing.md#running-a-tool-without-installing-it).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME[@REQ]>` | The package and its program (with --from: the program) |
| `[ARGS]...` | Arguments passed to the program |

**Options:**

| Option | Description |
| --- | --- |
| `--from <PACKAGE[@REQ]>` | The package that has the program, when its name differs |
| `--registry <NAME>` | The registry (default: the default registry) |
| `--build` | Build from source even when the registry offers a prebuilt binary |
| `--refresh` | Read the registry's index again instead of its cached copy |
| `--profile <NAME>` | Build with this profile (default: `release`) |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |

## cx dist

Build release archives of the package's programs, with checksums and install scripts, into target/dist/

**Usage:** `cx dist [OPTIONS]`

Writes the archives (`.tar.gz`, `.zip` for Windows targets), `dist-manifest.toml`, `SHA256SUMS`
and, as `[dist]` asks, an SBOM and install scripts. Targets cx finds no toolchain for are skipped
with a note under `--all-targets`. See [Distributing programs](../distributing.md).

**Options:**

| Option | Description |
| --- | --- |
| `--target <TRIPLE>` | Cross-compile for `[target.<TRIPLE>]` (output in target/&lt;TRIPLE&gt;/). See [Toolchains](../toolchains.md). |
| `--all-targets` | Build every `[dist] targets` entry that cx finds a toolchain for |
| `--sign <KEY>` | Sign the manifest with this secret key (`cx index keygen`) |
| `--manifest-only` | Build nothing: write the manifest, checksums and install scripts for the archives already in target/dist/ |
| `--profile <NAME>` | Build this profile (default: `[dist] profile`, else `release`) |
| `-j, --jobs <N>` | Number of parallel jobs (default: `build.jobs`, else the number of CPUs) |
| `--locked` | Fail if cx.lock needs to change |
| `-F, --features <LIST>` | Features to enable (comma-separated, repeatable). See [Features](../features.md). |
| `--no-default-features` | Do not enable the `default` feature |
| `--all-features` | Enable every feature |
| `-p, --package <NAME>` | In a workspace: only this member. See [Workspaces](../workspaces.md). |

## cx uninstall

Remove a package that `cx install` installed

**Usage:** `cx uninstall [OPTIONS] <NAME>`

See [Installing and CMake export](../installing.md).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | The package |

**Options:**

| Option | Description |
| --- | --- |
| `--root <DIR>` | Where it was installed (default: $CX_INSTALL_ROOT, else ~/.local) |

## cx vendor

Copy the sources of every locked dependency into a directory, for offline builds

**Usage:** `cx vendor [OPTIONS]`

Copies the sources of every locked registry and git dependency (default: into `vendor/` next to
`cx.lock`) and prints the `[source]` setting that makes builds use them. See
[Vendoring](../vendoring.md).

**Options:**

| Option | Description |
| --- | --- |
| `--dir <DIR>` | Where to put them (default: `vendor`, next to cx.lock) |
| `--locked` | Fail if cx.lock needs to change |

## cx fetch

Download the sources of every locked dependency into the cache, without building

**Usage:** `cx fetch [OPTIONS]`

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

**Options:**

| Option | Description |
| --- | --- |
| `--target <TRIPLE>` | Only what this target uses (default: every platform) |
| `--tools` | Also download the compiler and build tools cx manages for this project |
| `--locked` | Fail if cx.lock needs to change |

## cx package

Build a package archive in target/package and check that it builds

**Usage:** `cx package [OPTIONS]`

Writes `target/package/<name>-<version>.tar.gz` (reproducible: sorted, times and owners 0) and
builds the unpacked archive without its dev-dependencies, to check it. It also compares the API
with the default registry's last version (see [`cx semver-check`](#cx-semver-check)). See
[Publishing](../publishing.md).

In a workspace, `--workspace` packages every member and `-p` the ones named, in dependency order;
each is built against the packages of the members before it.

**Options:**

| Option | Description |
| --- | --- |
| `--no-verify` | Don't build the unpacked archive |
| `--no-semver-check` | Don't compare the API with the last published version |
| `--list` | Print the files that would be packaged, and stop |
| `-p, --package <NAME>` | In a workspace: this member (repeatable). Several members are taken in dependency order. See [Publishing a workspace](../publishing.md#publishing-a-workspace). |
| `--workspace` | In a workspace: every member, without those with `publish = false` |

## cx semver-check

Compare the public API with the last published version, and check the version bump

**Usage:** `cx semver-check [OPTIONS]`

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

**Options:**

| Option | Description |
| --- | --- |
| `--baseline <VERSION>` | Compare with this published version (default: the newest older one) |
| `--registry <NAME>` | Registry to compare with (default: the default registry) |
| `--index <DIR>` | Compare with the versions in this local index directory |

## cx publish

Package the current package and upload it to a registry

**Usage:** `cx publish [OPTIONS]`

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

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry to publish to (default: the default registry) |
| `--index <DIR>` | Publish into this local index directory (a static registry) |
| `-p, --package <NAME>` | In a workspace: this member (repeatable). Several members are taken in dependency order. See [Publishing a workspace](../publishing.md#publishing-a-workspace). |
| `--workspace` | In a workspace: every member, without those with `publish = false` |
| `--dry-run` | Do everything except uploading |
| `--no-verify` | Don't build the unpacked archive |
| `--no-semver-check` | Don't compare the API with the last published version |
| `--binaries <DIR>` | Also publish the prebuilt binaries `cx dist` wrote into DIR (e.g. target/dist). See [Prebuilt binaries](../publishing.md#prebuilt-binaries). |
| `--sign-key <FILE>` | Sign the changed index file with this key (static registries) |

## cx yank

Mark a published version as yanked (or not, with --undo)

**Usage:** `cx yank [OPTIONS] <NAME@VERSION>`

New resolutions skip a yanked version; lockfiles that have it keep working.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME@VERSION>` | The version to yank |

**Options:**

| Option | Description |
| --- | --- |
| `--undo` | Undo a yank |
| `--registry <NAME>` | Registry (default: the default registry) |
| `--index <DIR>` | Yank in this local index directory (a static registry) |
| `--sign-key <FILE>` | Sign the changed index file with this key (static registries) |

## cx owner

List, add or remove the owners of a package on a `cx-registry` server

**Usage:** `cx owner [OPTIONS] <COMMAND>`

An [owner](../publishing.md#package-owners) is a user or `team:<name>`. Adding and removing need a
user's token of an owner; the last owner can't be removed. Static registries have no owners.

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry (default: the default registry) |

**Commands:**

| Command | Description |
| --- | --- |
| `cx owner list` | List the owners of a package |
| `cx owner add` | Add an owner (needs the token of a user who owns the package) |
| `cx owner remove` | Remove an owner (never the last one) |

### cx owner list

List the owners of a package

**Usage:** `cx owner list [OPTIONS] <NAME>`

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | The package |

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry (default: the default registry) |

### cx owner add

Add an owner (needs the token of a user who owns the package)

**Usage:** `cx owner add [OPTIONS] <NAME> <OWNER>`

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | The package |
| `<OWNER>` | A user, or `team:<name>` |

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry (default: the default registry) |

### cx owner remove

Remove an owner (never the last one)

**Usage:** `cx owner remove [OPTIONS] <NAME> <OWNER>`

**Arguments:**

| Argument | Description |
| --- | --- |
| `<NAME>` | The package |
| `<OWNER>` | A user, or `team:<name>` |

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry (default: the default registry) |

## cx config

Show or change settings in the configuration files

**Usage:** `cx config [OPTIONS] <COMMAND>`

See [Configuration](../configuration.md).

**Commands:**

| Command | Description |
| --- | --- |
| `cx config list` | Show every setting and the file (or variable) it comes from |
| `cx config get` | Print a setting's value |
| `cx config set` | Change a setting in the user's config.toml (or the project's) |
| `cx config unset` | Remove a setting from the user's config.toml (or the project's) |

### cx config list

Show every setting and the file (or variable) it comes from

**Usage:** `cx config list [OPTIONS]`

Each setting comes with the file or environment variable it came from.

### cx config get

Print a setting's value

**Usage:** `cx config get [OPTIONS] <KEY>`

`get registries.<name>` notes the registry's [mirror](../registries.md#mirrors) on stderr.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<KEY>` | The setting, e.g. `registries.default` or `build.jobs` |

### cx config set

Change a setting in the user's config.toml (or the project's)

**Usage:** `cx config set [OPTIONS] <KEY> <VALUE>`

Edits `~/.config/cx/config.toml`, or with `--project` the project's `.cx/config.toml`. Keys:
`registries.<name>`, `net.offline`, `net.retries`, `build.jobs`, `term.color`, `tools.<name>`,
`tools.mirror`, `alias.<name>`, `archive.max-size`, and the others in [Configuration](../configuration.md). A list
(`build.artifact-keys`) is given comma-separated or as a TOML list. A registry's mirror settings
are edited in the file.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<KEY>` | The setting, e.g. `registries.default` or `build.jobs` |
| `<VALUE>` | The new value (a list: comma-separated or as TOML) |

**Options:**

| Option | Description |
| --- | --- |
| `--project` | Edit the project's .cx/config.toml instead of the user file |

### cx config unset

Remove a setting from the user's config.toml (or the project's)

**Usage:** `cx config unset [OPTIONS] <KEY>`

**Arguments:**

| Argument | Description |
| --- | --- |
| `<KEY>` | The setting, e.g. `registries.default` or `build.jobs` |

**Options:**

| Option | Description |
| --- | --- |
| `--project` | Edit the project's .cx/config.toml instead of the user file |

## cx tools

Show or download the external tools cx runs (CMake, Ninja, LLVM tools, Doxygen, Python, SCons, Conan, xmake, vcpkg, make, pkg-config, debuggers)

**Usage:** `cx tools [OPTIONS] <COMMAND>`

See [External tools](../external-tools.md).

**Commands:**

| Command | Description |
| --- | --- |
| `cx tools list` | Show each tool's version, the program cx runs and why (never downloads) |
| `cx tools install` | Download and unpack a tool's pinned release, unless it's cached |

### cx tools list

Show each tool's version, the program cx runs and why (never downloads)

**Usage:** `cx tools list [OPTIONS]`

Prints, for each tool (`cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, `python`,
`scons`, `conan`, `xmake`, `vcpkg`, `make`, `autoreconf`, `pkg-config`, the coverage tools and
the debuggers), its version, the program cx runs and why (from `PATH`, managed by cx, or set by
`tools.<name>`), on stdout. The first line is the project's C++ compiler and what chose it
(`CXX`, `toolchain.cxx`, a [managed compiler](../toolchains.md#managed-compilers) or CMake's
default).

### cx tools install

Download and unpack a tool's pinned release, unless it's cached

**Usage:** `cx tools install [OPTIONS] [TOOL]`

Without `TOOL`: CMake, Ninja, clang-format, clang-tidy and Doxygen. `python`, `scons`, `conan` and
`xmake` are only installed when named. `vcpkg`, `make`, `autoreconf`, `pkg-config`, the coverage
tools and the debuggers have no download.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[TOOL]` | `cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, `python`, `scons`, `conan` or `xmake` (default: the first five) |

## cx toolchain

List, download or remove the compilers cx manages (`toolchain.compiler`, e.g. "clang\@22")

**Usage:** `cx toolchain [OPTIONS] <COMMAND>`

See [Managed compilers](../toolchains.md#managed-compilers).

**Commands:**

| Command | Description |
| --- | --- |
| `cx toolchain list` | Show the installed compilers and the ones cx can download for this platform |
| `cx toolchain install` | Download the newest pinned release matching COMPILER, unless it's installed |
| `cx toolchain remove` | Remove every installed release matching COMPILER |

### cx toolchain list

Show the installed compilers and the ones cx can download for this platform

**Usage:** `cx toolchain list [OPTIONS]`

Prints the installed releases (marking the one this project uses) and the releases cx can download
for this platform, on stdout.

### cx toolchain install

Download the newest pinned release matching COMPILER, unless it's installed

**Usage:** `cx toolchain install [OPTIONS] [COMPILER]`

Downloads, checks and unpacks the release (`clang@22`, `clang@22.1.8`, `clang`) into
`<cache>/toolchains/`. Use it before working offline or with `--locked`. With `--target <TRIPLE>`,
it installs the [cross compiler](../toolchains.md#managed-cross-toolchains) for that target (GCC);
with `--sysroot <TRIPLE>`, the target's sysroot (for Clang) instead of a compiler.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[COMPILER]` | e.g. `clang@22` or `clang@22.1.8` (default: the project's `toolchain.compiler`) |

**Options:**

| Option | Description |
| --- | --- |
| `--target <TRIPLE>` | A cross compiler for this target, e.g. `aarch64-linux-gnu` (GCC) |
| `--sysroot <TRIPLE>` | The sysroot of a target instead, e.g. `x86_64-linux-musl` (for Clang) |

### cx toolchain remove

Remove every installed release matching COMPILER

**Usage:** `cx toolchain remove [OPTIONS] [COMPILER]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `[COMPILER]` | e.g. `clang@22` or `clang@22.1.8` (default: the project's `toolchain.compiler`) |

## cx target

List the WebAssembly, Android, iOS and bare-metal target presets, or add one to .cx/config.toml

**Usage:** `cx target [OPTIONS] <COMMAND>`

See [Target presets](../toolchains.md#target-presets-webassembly-android-ios-and-bare-metal) and
[Bare-metal targets](../embedded.md).

**Commands:**

| Command | Description |
| --- | --- |
| `cx target list` | Show each preset, and whether its SDK and runner were found (never downloads) |
| `cx target add` | Write a preset's `[target.<TRIPLE>]` (toolchain file or compilers, runner, CMake values) to .cx/config.toml |

### cx target list

Show each preset, and whether its SDK and runner were found (never downloads)

**Usage:** `cx target list [OPTIONS]`

### cx target add

Write a preset's `[target.<TRIPLE>]` (toolchain file or compilers, runner, CMake values) to .cx/config.toml

**Usage:** `cx target add [OPTIONS] <TRIPLE>`

Writes `cmake-toolchain-file` or `cc`/`cxx`, `runner` and `cmake-defines`, never replacing a
section. It fails if the SDK or cross compiler isn't found (naming the variable to set or the
toolchain to install) or the target is already configured.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<TRIPLE>` | The preset, e.g. `wasm32-unknown-emscripten` or `aarch64-linux-android` (one of `wasm32-unknown-emscripten`, `wasm32-wasip1`, `aarch64-linux-android`, `x86_64-linux-android`, `aarch64-apple-ios`, `aarch64-apple-ios-sim`, `thumbv6m-none-eabi`, `thumbv7m-none-eabi`, `thumbv7em-none-eabi`, `thumbv7em-none-eabihf`, `thumbv8m.main-none-eabi`, `thumbv8m.main-none-eabihf`, `riscv32imac-unknown-none-elf`, `riscv64gc-unknown-none-elf`, `xtensa-esp32-none-elf`) |

**Options:**

| Option | Description |
| --- | --- |
| `--api <LEVEL>` | Android: the API level (default: 24); iOS: the deployment target (default: 15.0) |

## cx self

Update cx itself to the latest release (or another version), or show which cx this is

**Usage:** `cx self [OPTIONS] <COMMAND>`

See [Updating cx](../installation.md#updating-cx).

**Commands:**

| Command | Description |
| --- | --- |
| `cx self update` | Replace this cx with the latest release (or VERSION), after checking it |
| `cx self version` | Print this cx's version, platform and path |

### cx self update

Replace this cx with the latest release (or VERSION), after checking it

**Usage:** `cx self update [OPTIONS] [VERSION]`

Installs from `https://github.com/AKJ7/cortex/releases` (or `CX_SELF_UPDATE_URL`); `VERSION` may
be `0.1.0` or `v0.1.0`, also older than this cx. It replaces the running `cx` and the
`cx-registry` next to it, after checking the archive's SHA-256, the release's signature (once
releases are signed) and that the new `cx` runs. It refuses to replace a cx installed by a package
manager (Homebrew, Scoop, winget, PyPI, the AUR, Nix, the system's) and names that package
manager's update command instead.

**Arguments:**

| Argument | Description |
| --- | --- |
| `[VERSION]` | The version to install, e.g. `0.0.5` (default: the latest) |

**Options:**

| Option | Description |
| --- | --- |
| `--dry-run` | Show what would be installed, and change nothing |

### cx self version

Print this cx's version, platform and path

**Usage:** `cx self version [OPTIONS]`

Prints on stdout: `cx 0.1.0 (linux-x86_64, /home/me/.local/bin/cx)`.

## cx mcp

Serve cx's commands as tools to coding agents (Model Context Protocol on stdin and stdout)

**Usage:** `cx mcp [OPTIONS]`

A [Model Context Protocol](https://modelcontextprotocol.io) server: JSON-RPC messages, one per
line. Its tools are cx commands (`build`, `check`, `test`, `run`, `fmt`, `add`, `remove`,
`metadata`, `tree`, `why`, `info`, `search`, `help`), run in the directory `cx mcp` was started
in. Each result is the command's output followed by `[cx exited with code N (kind)]`, an error
when `N` isn't 0. It stops when its input ends. See [Coding agents](../agents.md#mcp-server).

## cx skills

List or install the agent skills (Claude Code) that describe this cx

**Usage:** `cx skills [OPTIONS] <COMMAND>`

The skills are compiled into cx, so they always describe the installed version. See
[Agent skills](../agents.md#agent-skills).

**Commands:**

| Command | Description |
| --- | --- |
| `cx skills list` | List the skills compiled into this cx |
| `cx skills install` | Write the skills into the project's `.claude/skills/` (replacing older copies of cx's skills) |

### cx skills list

List the skills compiled into this cx

**Usage:** `cx skills list [OPTIONS]`

With `--message-format json`: one `skill` message each, with `name`, `description` and `files`.

**Options:**

| Option | Description |
| --- | --- |
| `--message-format <FMT>` | `human` (default) or `json`: JSON lines on stdout. See [Build output and JSON](../output.md). |

### cx skills install

Write the skills into the project's `.claude/skills/` (replacing older copies of cx's skills)

**Usage:** `cx skills install [OPTIONS]`

Writes into the workspace root's `.claude/skills/` (the current directory's outside a project).
Each skill is a directory `cx-<topic>/` with a `SKILL.md`; files that are already current are left
alone, and nothing else in the directory is touched.

**Options:**

| Option | Description |
| --- | --- |
| `--skill <NAME>` | Only this skill (repeatable) |
| `--global` | Install into `~/.claude/skills/`, for every project |
| `--dir <DIR>` | Install into this skills directory |

## cx completions

Print the completion script for a shell (bash, zsh, fish or powershell), or write man pages

**Usage:** `cx completions [OPTIONS] <SHELL> [DIR]`

The script completes commands, subcommands, options and their fixed values, and asks cx for what
depends on the project (binaries, examples, tests, features, profiles, workspace members,
dependencies) through a hidden `cx __complete`, which only reads `cx.toml` and `cx.lock`. See
[Shell completions](../installation.md#shell-completions).

`cx completions man <DIR>` writes man pages instead: `cx.1` and one page per command and
subcommand (`cx-build.1`, `cx-cache-gc.1`, ...), from the same command table as `--help`; see
[Man pages](../installation.md#man-pages). Files whose text is unchanged keep their timestamps.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<SHELL>` | `bash`, `zsh`, `fish` or `powershell`; or `man`, for man pages |
| `[DIR]` | With `man`: the directory to write `cx.1`, `cx-build.1`, ... into |

## cx login

Store a registry token (read from standard input) with the registry's credential provider

**Usage:** `cx login [OPTIONS]`

Reads the token from standard input and stores it with the registry's first
[credential provider](../configuration.md#credential-providers): by default in
`~/.config/cx/credentials.toml` (mode `0600`).

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry the token is for (default: the default registry) |

## cx logout

Remove a registry token from the registry's credential provider

**Usage:** `cx logout [OPTIONS]`

Removes the token that `cx login` stored with the registry's first
[credential provider](../configuration.md#credential-providers).

**Options:**

| Option | Description |
| --- | --- |
| `--registry <NAME>` | Registry the token is for (default: the default registry) |

## cx help

Print help for a command

**Usage:** `cx help [OPTIONS] [COMMAND]`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `[COMMAND]` | The command, and its subcommands (`cx help cache gc`) |

**Options:**

| Option | Description |
| --- | --- |
| `--format <FMT>` | `text` (default), `json` or `markdown`: the reference of cx or a command |

## cx-registry

A separate program, installed next to `cx`: a small registry server. Its commands take the index
directory `ROOT`, and their own subcommand (`ACTION`) where they have several. See
[Running a registry](../publishing.md#running-a-registry-cx-registry).

### cx-registry init

Create a registry in a directory: its config.toml, with `dl` and `api`

**Usage:** `cx-registry init [OPTIONS] <ROOT>`

With `--signing-key`, `config.toml` is signed.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ROOT>` | The index directory |

**Options:**

| Option | Description |
| --- | --- |
| `--url <URL>` | The address clients use, e.g. https://cx.example.com (default: `api` relative to the index) |
| `--signing-key <FILE>` | Sign index files with this key (from `cx index keygen`) |

### cx-registry serve

Serve the registry and its publish API

**Usage:** `cx-registry serve [OPTIONS] <ROOT>`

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

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ROOT>` | The index directory |

**Options:**

| Option | Description |
| --- | --- |
| `--listen <HOST:PORT>` | Where to listen (default: 127.0.0.1:8080; port 0 picks a free one) |
| `--tokens <FILE>` | The tokens file (default: &lt;ROOT&gt;/.cx-registry/tokens.toml) |
| `--signing-key <FILE>` | Sign index files with this key (from `cx index keygen`) |
| `--max-upload <MIB>` | The largest accepted upload, in MiB (default: 64) |
| `--quota <MIB>` | What a user's packages may take together, in MiB (default: no limit) |
| `--max-uploads-per-hour <N>` | How often a user may upload within an hour (default: no limit) |
| `--storage <URL>` | Keep the index and archives in an object store: s3://&lt;BUCKET&gt;[/&lt;PREFIX&gt;] |
| `--s3-endpoint <URL>` | The object store's address (default: Amazon's for AWS_REGION) |
| `--threads <N>` | How many requests are handled at the same time (default: 8) |

### cx-registry token

Manage publish tokens: `token add|list|remove`

**Usage:** `cx-registry token [OPTIONS] <ACTION> <ROOT> [NAME]`

`add` prints the new token once; the tokens file stores only its SHA-256. The scope `check` is for
[the worker that builds what is published](../publishing.md#building-what-is-published), and only works
without `--user`.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | add, list or remove |
| `<ROOT>` | The index directory |
| `[NAME]` | The token's name (remove) |

**Options:**

| Option | Description |
| --- | --- |
| `--name <NAME>` | The new token's name (add) |
| `--scope <SCOPE>` | publish, yank, owners or check (repeatable; default: the first three with --user, else the first two) |
| `--package <GLOB>` | Only for these packages (repeatable; default: all) |
| `--user <USER>` | The token's user, who may then only publish packages they own (add) |
| `--tokens <FILE>` | The tokens file (default: &lt;ROOT&gt;/.cx-registry/tokens.toml) |

### cx-registry user

Manage users, who own packages: `user add|list|remove|link`

**Usage:** `cx-registry user [OPTIONS] <ACTION> <ROOT> [NAME]`

`user add` creates a user and prints their first token (named after them). A user's tokens may
publish and yank only the packages the user owns; see
[Package owners](../publishing.md#package-owners).

`user link --github-id <N>` lets a GitHub account sign in as an existing user; see
[Accounts through GitHub](../publishing.md#accounts-through-github).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | add, list, remove or link |
| `<ROOT>` | The index directory |
| `[NAME]` | The user (add, remove, link) |

**Options:**

| Option | Description |
| --- | --- |
| `--github-id <N>` | The number of the user's GitHub account (link) |
| `--tokens <FILE>` | The tokens file (default: &lt;ROOT&gt;/.cx-registry/tokens.toml) |

### cx-registry team

Manage teams of users, which can own packages as `team:<name>`: `team add|list|remove`

**Usage:** `cx-registry team [OPTIONS] <ACTION> <ROOT> [NAME]`

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | add, list or remove |
| `<ROOT>` | The index directory |
| `[NAME]` | The team (add, remove) |

**Options:**

| Option | Description |
| --- | --- |
| `--member <USER>` | A member (add; repeatable, added to an existing team's) |

### cx-registry scope

Manage scopes, whose owners publish `<scope>/<name>` packages: `scope add|list|remove`

**Usage:** `cx-registry scope [OPTIONS] <ACTION> <ROOT> [SCOPE]`

A scope's owners may publish and yank every `<scope>/<name>` package; nobody else can publish a new
one. `add` with an existing scope adds owners, and `remove` without `--owner` removes the scope (its
packages stay published). See [Scoped packages](../publishing.md#scoped-packages).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | add, list or remove |
| `<ROOT>` | The index directory |
| `[SCOPE]` | The scope (add, remove) |

**Options:**

| Option | Description |
| --- | --- |
| `--owner <OWNER>` | A user, or `team:<name>` (repeatable; add: to a new or existing scope; remove: only this owner) |

### cx-registry trust

Say which CI identities may publish a package without a token: `trust add|list|remove`

**Usage:** `cx-registry trust [OPTIONS] <ACTION> <ROOT> [PACKAGE]`

See [Trusted publishing from CI](../publishing.md#trusted-publishing-from-ci).

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | add, list or remove |
| `<ROOT>` | The index directory |
| `[PACKAGE]` | The package (add, remove; list: only this one) |

**Options:**

| Option | Description |
| --- | --- |
| `--github <OWNER/REPO>` | The GitHub repository whose workflow may publish (add; remove: only its entry) |
| `--workflow <FILE>` | The workflow file in .github/workflows/, e.g. release.yml (add) |
| `--environment <NAME>` | The deployment environment the job must use (add) |
| `--audience <HOST>` | The audience identity tokens must name: the host of the registry's `api` (add) |
| `--issuer <URL>` | The OIDC issuer (default: GitHub Actions') |
| `--jwks <URL|FILE>` | Read the issuer's keys from here instead of its OpenID configuration |

### cx-registry owner

Show or change any package's owners, as the administrator: `owner list|add|remove`

**Usage:** `cx-registry owner [OPTIONS] <ACTION> <ROOT> <PACKAGE> [OWNER]`

Changes are logged in `.cx-registry/log.toml`.

**Arguments:**

| Argument | Description |
| --- | --- |
| `<ACTION>` | list, add or remove |
| `<ROOT>` | The index directory |
| `<PACKAGE>` | The package |
| `[OWNER]` | A user, or `team:<name>` (add, remove) |

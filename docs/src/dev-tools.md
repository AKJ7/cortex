# Formatting, linting and documentation {#dev-tools}

cx knows a package's sources, include paths and `compile_commands.json`, so
it runs clang-format, clang-tidy and Doxygen without any setup:

```console
$ cx fmt                 # format the package's files with clang-format
$ cx fmt --check         # CI: list files that need formatting, and fail if there are any
$ cx lint                # build, then run clang-tidy on every source file
$ cx lint --fix          # apply clang-tidy's fixes
$ cx doc [--open]        # API reference of the package and its dependencies, into target/doc/
$ cx check               # compile for errors only: no code generation, no linking
```

- **Which files:** only the package's own: `include/`, `src/`, `tests/`,
  `examples/`, `benches/`, and the files of `[[bin]]`-style targets. Never
  dependencies (except `cx doc`, which documents them as `cargo doc` does). In a [workspace](workspaces.md), every selected member (`-p`
  and `--workspace` work as for `cx build`).
- **The tools:** `clang-format` and `clang-tidy` come from `PATH`. If one
  is missing, cx downloads a pinned release the first time it's needed.
  `tools.clang-format` and `tools.clang-tidy` choose another copy (see
  [External tools](external-tools.md)). Doxygen works the same way
  (`tools.doxygen`), on Linux x86-64, macOS and Windows x64; elsewhere, install
  it yourself.

## Editors

clangd, the C/C++ extensions of VS Code and Neovim, CLion's clangd mode and
most other language servers find a project's flags in `compile_commands.json`,
in the source directory or one of its parents. cx writes that file into the
build tree (`target/<profile>/cx-ninja/`, or `target/<profile>/build/` with
the CMake backend), where they don't look, so after every
configure it also makes `compile_commands.json` at the project root point
there: a symbolic link, or a copy on Windows, where links need a privilege.
Open the project in the editor after the first `cx build` (or `cx check`)
and includes of dependencies resolve. Step-by-step setups for CLion and VS Code
are in [CLion and VS Code](ides.md), which also describes the
[VS Code extension](ides.md#the-cx-extension) for cx.

- **It follows the last build:** `cx build --release`, another profile or
  `--target` moves it to that build tree. It's written before compiling, so
  it's there when the build stops on a compile error.
- **Workspaces:** one file at the workspace root covers every member.
- **Your own file wins:** a `compile_commands.json` that cx didn't make (not a
  link into `target/`, nor a copy cx recorded) is left alone, with one
  warning.
- **Generated headers** (`[[generate]]` outputs, `export.h`) are found once a
  build has made them.
- **Elsewhere or nowhere:**

  ```toml
  # .cx/config.toml or ~/.config/cx/config.toml
  [build]
  compile-commands = "root"   # default
  # "none": keep it in the build tree only (cx removes its old link)
  # "<dir>": put it into that directory, relative to the project root
  ```

  `CX_BUILD_COMPILE_COMMANDS` overrides it for one command.
- **Not with Visual Studio:** multi-config generators write no
  `compile_commands.json`, so there's nothing to link. Ninja is used when
  it's installed (see [External tools](external-tools.md)).

`cx new` and `cx init` add `/compile_commands.json` to `.gitignore`, next to
`/target`.

## cx check

`cx check` compiles the package's library and binaries with `-fsyntax-only`
(MSVC: `/Zs`), using the exact flags of a build from `compile_commands.json`.
It finds the same errors and warnings as `cx build`, faster, and links
nothing. `--all-targets` also checks tests, examples and benches.

- **Before checking,** it builds what the sources need to exist: generated
  files of `[[generate]]` and C++20 module interfaces. Dependencies aren't
  compiled.
- **Incremental:** a file is checked again only when its flags or one of
  the files it includes changed (tracked with depfiles under
  `target/<profile>/check/`). Warnings of unchanged files are shown again.
  MSVC has no depfiles, so there every file is checked each time.
- **Output:** the same as a build, including `--message-format json`.
- **Limits:** needs a generator that writes `compile_commands.json` (Ninja or
  Makefiles, not Visual Studio). Headers that a plain CMake dependency
  generates while building aren't created.

## Unused dependencies

The repository's
[`examples/26-inspection-and-metadata`](https://github.com/AKJ7/cortex/tree/master/examples/26-inspection-and-metadata)
tries this section's commands, `cx expand` and `cx asm` on a small library.

```console
$ cx check --unused-deps
warning: dependency `spdlog` seems unused by `mylib`: none of its headers is included in its files
  help: remove it with `cx remove spdlog`, or keep it with
        `[package.metadata.cx] used-dependencies = ["spdlog"]`
```

`--unused-deps` (on `cx check`, `cx build` and `cx test`) reports the
dependencies none of the package's files include: `include/`, `src/`,
`tests/`, `examples/`, `benches/`, `fuzz/` and generated sources. A dependency
is used when any of its headers is included. The scan is textual, so an
include behind `#if CX_FEATURE_...` counts: it errs toward "used".

- **Never reported:** dependencies whose headers cx can't see, such as system,
  vcpkg, Conan and xmake packages, and libraries without headers (used only
  for linking). Build-dependencies are never linked, so they aren't checked.
- **Keeping one anyway:** list it in `[package.metadata.cx]
  used-dependencies`. A name there that isn't a dependency is an error.
- **Workspaces:** per member, with `-p` and `--workspace` as usual.

## Feature combinations

```console
$ cx check --each-feature                  # every feature on its own, plus none and all
$ cx check --feature-powerset --depth 2    # every combination of up to 2 features
error: 1 of 6 feature sets failed; to reproduce:
    cx check --no-default-features --features json
```

CI usually builds the default features and perhaps `--all-features`; a
combination in between that doesn't compile is found by a user. With
`--each-feature` or `--feature-powerset` (on `cx check`, `cx build` and `cx
test`), cx builds each set and reports the failing ones as the flags that
reproduce them; it builds every set, even after one failed.

- **The sets** come from `[features]` (except `default`) and optional
  dependencies. A feature that only enables other features is folded away,
  and two sets that turn on the same features (following what each enables)
  are built once. `--depth` limits the powerset; without it, every
  combination is built.
- **Build trees:** features change the generated CMake, so each set builds in
  its own `target/cx-features/<profile>-<hash>/`. `cx.lock` is the same for
  all of them: features never change resolution.
- **Skipping sets:** `[package.metadata.cx] skip-feature-sets = [["json"],
  ["json", "xml"]]` (each set as its features; `[]` is "none").
- **Workspaces:** per member, with `-p` and `--workspace`; the flags then
  include `-p <member>`.

## cx expand and cx asm

```console
$ cx expand src/parser.cpp                       # the preprocessed file, on stdout
$ cx asm src/parser.cpp parse_number --release   # one function's assembly, demangled
```

Both take the build's command for the file from `compile_commands.json` (as
`cx check` does, after preparing generated files), so the flags and defines,
`CX_FEATURE_*` included, are exactly the build's. The file can belong to the
package or to a dependency, built with that dependency's flags.

- **`cx expand`** prints the file after the preprocessor (`-E -P`, MSVC
  `/EP`); `--line-markers` keeps the `# <line> "<file>"` lines.
- **`cx asm`** compiles to assembly (`-S`, MSVC `/FA`, link-time optimization
  off) into `target/<profile>/asm/` and prints it without the assembler's
  bookkeeping (`.cfi_*`, `.loc`, debug sections). With `FILTER`, only the
  functions whose demangled name or symbol contains it; names are demangled
  everywhere (MSVC writes its own). `--intel`/`--att` pick the syntax on x86,
  `--source` interleaves the source lines (as `# file:line: text`).

## cx debug

```console
$ cx debug                          # the binary cx run runs, under the debugger
$ cx debug --test unit -- parser    # a test program, with its arguments
```

`cx debug` takes `cx run`'s target options (`--bin`, `--example`) and
`--test <NAME>`, builds, and starts the debugger with the program, its
arguments, and the directory `cx run` (or, for tests, `cx test`) uses.

- **Which debugger:** LLDB for Clang (and on macOS), the Visual Studio
  debugger (`devenv /debugexe`) for MSVC, GDB otherwise; if the chosen one of
  GDB and LLDB isn't installed, the other. `--debugger gdb|lldb|vs` picks one,
  and `--debugger <PATH>` runs that program, driven like LLDB if its name
  contains `lldb`, like GDB otherwise. Debuggers are found (`tools.gdb`,
  `tools.lldb`, `tools.devenv`), never downloaded.
- **Cross builds:** with a QEMU user-mode runner (`[target.<triple>] runner`),
  the program starts waiting for a debugger on `--gdb-port` (default 1234) and
  cx says how to attach; other runners are refused.

## cx watch

`cx watch` runs a cx command again whenever the package's files change:

```console
$ cx watch                         # cx check on every change
$ cx watch build
$ cx watch test parser             # any cx command and its arguments
$ cx watch run -- --port 8080      # restarts the program on each change
$ cx watch -x 'cx fmt' -x 'cx test'   # several commands, in order; stops at the first failure
```

- **What's watched:** `src/`, `include/`, `tests/`, `examples/`, `benches/`
  and `fuzz/`, `cx.toml`, `build.cmake` and `[[generate]]` inputs of the
  package (of every member in a workspace), and the root's `cx.lock`. Never
  `target/` or `.git/`.
- **How:** cx checks the files' modification times and sizes every 300 ms
  (no platform file-watching API, so it works the same everywhere; a few
  thousand files are cheap). Changes within 200 ms count as one.
- **A change during a run** stops it and starts again; for `run`, the program
  is stopped, with whatever it started. What a run writes itself (`cx.lock`)
  doesn't start another one.
- **The screen** is cleared before each run (`--no-clear` keeps it); after a
  run, cx prints how many files it watches, when the run ended (UTC) and
  whether it succeeded.
- **Ctrl-C** stops the running command and `cx watch`.
- The command comes last: everything after it is its own (`cx watch test
  --release`). Give `-x` options before it, or instead of it.

## cx fmt

- **Style:** the project's `.clang-format` (found as clang-format finds it,
  in the file's directory or a parent). Without one, LLVM style with 4-space
  indents, 120 columns and no one-line function bodies, which is how
  `cx new` writes its files.
- **`--check`:** changes nothing, prints the files whose formatting differs
  (one per line, on stdout) and exits non-zero if there are any.

## cx lint

- **A build first,** so that `compile_commands.json` exists and generated
  headers are current. `cx lint` takes the same options as `cx build`
  (`--profile`, `--features`, `-j`, ...).
- **In parallel:** one clang-tidy per translation unit, `-j` at a time. The
  findings are printed to stdout in file order.
- **Checks:** the project's `.clang-tidy` if there is one. Otherwise a
  conservative set: `bugprone-*` (without `easily-swappable-parameters` and
  `exception-escape`), `performance-*`, and `modernize-use-nullptr`,
  `-use-override`, `-use-emplace`, `-loop-convert` and
  `-redundant-void-arg`.
- **Only the package's headers** are reported (`--header-filter`).
- **Exit status:** non-zero when clang-tidy reports any warning or error, so
  it can gate CI.

## cx doc

Like `cargo doc`, `cx doc` documents your package **and every cx package it
depends on**, and links them to each other:

```console
$ cx doc                         # target/doc/<package>/ for the package and each dependency
$ cx doc --open                  # then open the package's page in the browser
$ cx doc --no-deps               # only the package (or the selected members)
$ cx doc --document-private-items  # also src/: private members, internal helpers
$ cx doc --features fast         # document what `fast` enables
```

```text
target/doc/
├── index.html          every documented package, yours first
├── app/index.html      your package
└── mathx/index.html    a dependency; `mathx::Vec` in app's pages links here
```

- **What is documented:** the public API by default, a library's
  `include/` with `README.md` as its main page. Everything in it is shown,
  documented or not, as rustdoc shows every `pub` item.
  `--document-private-items` adds `src/` and private members. A package with
  no `include/` (a binary) is documented from `src/`.
- **Dependencies:** the cx packages your package needs through
  `[dependencies]` (not dev- or build-dependencies), directly or not, for
  the platform you build for. Plain CMake, configure, SCons, system and
  vcpkg packages aren't documented. Doxygen's warnings are shown for your
  packages only.
- **Links between packages:** each package writes a Doxygen tag file
  (`target/doc/<name>/<name>.tag`), and its dependents read it. A name from a
  dependency links to that dependency's page.
- **Features and export macros** are defined as in the build:
  `CX_FEATURE_<PACKAGE>_<FEATURE>` for the enabled features (`--features`,
  `--all-features`, `--no-default-features` work as for `cx build`), and
  `<ID>_EXPORT` as empty. So `#ifdef`-ed declarations and exported functions
  read as built.
- **Up to date:** a package whose inputs, settings and dependencies' tag
  files didn't change isn't generated again; only regenerated packages print
  `Documenting`. A package that is regenerated starts from an empty
  directory.
- **The index:** `target/doc/index.html` lists every package documented so
  far, like rustdoc's crate list, so `cx doc -p a` then `cx doc -p b` keeps
  both. `--open` opens the package's own page, or the index when there are
  several (a workspace).
- **Configuration:** a package's own `Doxyfile` is included first; cx then
  sets only the output directory, the tag files and the defines above.
  Otherwise cx generates one from `cx.toml`: the package name, version and
  description, `///` comments as documentation.
- **Theme:** the generated configuration uses
  [doxygen-awesome-css](https://github.com/jothepro/doxygen-awesome-css)
  2.3.4, downloaded once into the cache and checked against its pinned
  SHA-256. Offline, or if the download fails, Doxygen's own style is used.
- **Doxygen** comes from `PATH`, or cx downloads its pinned release (see
  [External tools](external-tools.md)).

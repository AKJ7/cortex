<p align="center"><img src="docs/assets/banner.png" alt="cortex: the package manager and build tool for C and C++" width="864"></p>

<p align="center"><img src="docs/assets/demo.gif" alt="cx new, cx add nlohmann_json and cx run, from an empty cache"></p>

<p align="center"><sub>A real recording with an empty cache: nlohmann/json is fetched from GitHub and built in seconds
(<code>scripts/record-demo.py</code>).</sub></p>

`cx` is a package manager and build tool for C and C++ projects, in the spirit of
Cargo and uv. You describe a package in `cx.toml`. `cx` fetches and pins its
dependencies, and builds it: with a Ninja build it writes itself, or through a
generated CMake project where CMake is needed.

```console
$ cx new hello
     Created binary (application) `hello` package
$ cd hello
$ cx run
   Compiling hello v0.1.0 (/home/me/hello)
    Finished `debug` profile [unoptimized + debuginfo] in 1.08s
     Running `target/debug/hello`
Hello, world!
```

**Documentation:** [The cx Book](https://akj7.github.io/cortex/) (sources in
[docs/](docs/src/introduction.md), built with Doxygen: `cx doc --open`, or
`cmake --build build --target docs`).

## Feature overview

**Projects and builds**

- Packages described by one `cx.toml`; sources found by convention, no build
  files to write. cx writes the build itself (Ninja), or a CMake project
  where only CMake can build something.
- C and C++ (C++98 to C++26, C90 to C23), mixed in one package, each with its
  own standard and flags (`c-standard`, `c-flags`, `cxx-flags`), and libraries
  whose headers need an older standard than their sources
  (`interface-standard`).
- Binaries (`src/main.cpp`, `src/bin/`), static, shared or both kinds of
  libraries with generated export headers, examples, benchmarks and tests.
- Build profiles: `debug`, `release` and your own, with optimization level,
  debug info, LTO and sanitizers (ASan, UBSan, TSan, MSan, LSan).
- Warnings chosen once in `[lints]` for GCC, Clang and MSVC: a level,
  portable lints by name (`shadow = "deny"`), and warnings as errors with
  `--deny-warnings` or `CX_DENY_WARNINGS=1` in CI.
- Workspaces: several packages with one lockfile and one `target/`.
- Toolchains: choose compilers, require a minimum version, cross-compile with
  `--target` and run through an emulator.
- C++20 modules (`.cppm`, `.ixx`) and `import std`, with the standard
  library module built once and cached across projects. `cx check`, `cx expand`,
  `cx asm` and `cx semver-check` work with them.
- CUDA and HIP sources next to C++ ones, and SYCL code, behind features if
  you like; bare-metal firmware with linker scripts, `.bin`/`.hex` images and
  QEMU runners.
- The Ninja backend, the default: cx writes `build.ninja` itself and skips
  CMake's configure step, falling back to CMake only for what needs it
  (`build.backend`). A build with nothing to do takes about 10 ms
  ([Performance](docs/src/performance.md)). C++ module dependencies from the compilers' P1689 scans
  with `build.module-scan = "p1689"`.
- Code generation with `[[generate]]` commands, build scripts in C or C++
  (`build.cpp` with `<cx/build.h>`: generated sources, defines, libraries and
  pkg-config modules, decided when the package builds), or a `build.cmake`
  script.
- `[[resource]]` files (assets, fonts, test fixtures) copied next to the
  programs, installed into `share/<package>/`, and found at run time with the
  generated `resource_dir()`.
- Cargo-style features, including optional dependencies, `dep/feature`,
  `dep?/feature` and CMake options of plain CMake dependencies.

**Dependencies**

- Registry, git, local path, system (`find_package` or pkg-config), vcpkg,
  Conan and xmake dependencies; any CMake, Autotools (`configure`) or SCons
  project works as a git or path dependency. cx warns when Conan or xmake
  brings in a library the build also gets elsewhere, and a Conan or xmake
  dependency in your `cx.toml` can replace it for every package.
- Plain CMake projects can keep their `CMakeLists.txt` and get their
  dependencies from cx: `find_package()` is answered by `cx cmake-provider`,
  and `cx init --cmake-preset` writes a preset for IDEs.
- `[patch]` fixes a dependency without forking it: unified diffs applied to
  whatever version is resolved (recorded in `cx.lock`), or another source.
- Private dependencies by default (`public = true` for those in a library's
  interface), and platform-specific ones with `[target.'cfg(windows)'.dependencies]`.
- Version solving with PubGrub, one version per package, and failure reports
  that explain the conflict. `[resolver.constraints]` rules out versions of a
  transitive package, `[resolver.overrides]` replaces a requirement that's
  wrong, and `cx update <name> --precise <version>` picks one exactly.
- Resolving as of a date: `[resolver] exclude-newer` and `cooldown` leave out
  versions published after a date or too recently.
- `cx.lock` with versions, git commits and SHA-256 checksums; `--locked` for
  CI; `cx update` for some or all packages; `cx lock` to resolve without
  building, and to settle merge conflicts in `cx.lock` (also as a git merge
  driver).
- Registries over HTTPS, HTTP or a directory, with caching, conditional
  requests, retries and `--offline`. Tokens with `cx login`, from the OS
  keychain, or from a credential helper. Registry mirrors (Artifactory, a
  static copy) that leave `cx.lock` unchanged.
- Vendoring for builds with no network at all.

**Sharing**

- `cx package` (reproducible archives, verified by a build) and `cx publish`
  to static or API registries; `cx yank`. Both compare the public API with the
  last published version (`cx semver-check`) and refuse a version bump that's
  too small; `package.cx-version` keeps older cx versions away from packages
  they can't build.
- `cx-registry`, a small self-hosted registry server with publish tokens,
  users and teams, package owners (`cx owner`), an audit log, and trusted
  publishing from GitHub Actions without a stored token.
- `cx dist` packs a program's release archives (with checksums, a manifest,
  an SBOM and install scripts), `cx publish --binaries` puts them next to the
  package in a registry, and `cx x tool@1` runs a registry package's program
  without installing it (prebuilt when there is one).
- [A public index](docs/src/registries.md#the-public-index), used when no
  registry is configured, and `cx index` to maintain one like it: entries
  drafted from vcpkg ports and Conan recipes, a CMakeLists.txt for libraries
  without one, checks that build and link each package (several at once, in a
  container without a network), upstream's new releases, and a website.
- Ed25519-signed registry indexes, dependency-confusion protection,
  `cx audit` against advisory databases and a `[policy]` of allowed
  licenses, sources and packages, `cx verify`, and `cx sbom` (CycloneDX or
  SPDX).
- Reproducible builds (`reproducible = true` in a profile), checked by
  `cx verify --rebuild`.
- `cx install` / `cx uninstall` for binaries; `cx install --lib` exports a
  CMake package (and a pkg-config `.pc` file) so plain CMake, Meson or
  Makefile projects can use a cx library.

**Day to day**

- `cx fmt` and `cx lint` (clang-format, clang-tidy) on your own files, and
  `cx doc`, which documents your package and its dependencies with Doxygen,
  linked to each other, like `cargo doc`.
- Compiler caches (sccache, ccache) by default, and an opt-in cache of
  compiled dependencies shared between projects, and between machines
  through an artifact store.
- `cx check` for fast error checking, `cx cache gc` to keep the cache small.
- `cx test --coverage` (GCC or Clang; summary, HTML, lcov, Cobertura) and
  `cx fuzz` for libFuzzer targets in `fuzz/`.
- Test cases as tests of their own (GoogleTest, Catch2, doctest, or a
  two-option protocol for your own harness), and benchmark baselines
  (`cx bench --save-baseline`/`--baseline`, Google Benchmark, nanobench,
  Catch2) that fail CI on a slowdown beyond the noise.
- `cx expand` and `cx asm` show a file after the preprocessor or as
  assembly, with the build's exact flags; `cx debug` starts a program under
  GDB, LLDB or Visual Studio. `--unused-deps` finds dependencies nothing
  includes, and `--each-feature`/`--feature-powerset` build every feature
  combination.
- `cx new --template` starts a package from a template directory or git
  repository; `cx target add` sets up WebAssembly, Android and iOS builds.
- `cx watch` re-runs a command on every change; precompiled headers and unity
  builds from `cx.toml`; `cx build --timings` shows where a build's time goes.
- Tab completion for bash, zsh, fish and PowerShell, and man pages
  (`cx completions`), and a
  GitHub Action (`AKJ7/cortex/setup-cx`) that installs cx and caches its
  downloads.
- Single-file programs: `cx run hello.cpp` with dependencies declared in the
  file itself, and `#!/usr/bin/env -S cx run --script`.
- Tools from packages (`[build-dependencies]`) for code generators, built for
  the host when cross-compiling; resolution that avoids versions needing a
  newer language standard.
- A progress display, `--message-format json` for editors and CI, and
  `cx metadata` for IDEs; `cx generate` for any CMake-aware IDE.
- Configuration files for team and personal settings (`cx config`), with
  `[alias]` shortcuts; any `cx-<name>` program in `PATH` runs as `cx <name>`,
  and `[package.metadata]` holds other tools' settings.
- `cx tree --invert` and `cx why` explain why a package (or feature) is in
  the graph; `cx why --define/--flag/--toolchain/--source` which setting (file
  and line) adds a define or flag, or chose the compiler.
- cx finds CMake, Ninja, clang-format, clang-tidy, Doxygen, Python, SCons,
  Conan and xmake, or downloads pinned releases when they're missing
  (`cx tools`).
- Managed compilers: `[toolchain] compiler = "clang@22"` downloads the
  official LLVM release, so every machine builds with the same Clang
  (`cx toolchain`); managed GCC, cross compilers and musl targets for static
  Linux programs.
- Editors work out of the box: after a build, `compile_commands.json` at the
  project root points at the build's, for clangd and other language servers
  ([CLion and VS Code setup](docs/src/ides.md)).
- A VS Code extension, [vscode-cortex](https://github.com/AKJ7/vscode-cortex):
  building, tests, debugging, `cx check` on save and completion in `cx.toml`,
  without `tasks.json` or `launch.json`. It is a preview, not yet on the
  Marketplace.
- `cx search`, `cx info` and `cx outdated` to find packages and newer
  versions, and `cx upgrade` to raise the requirements in `cx.toml` to them.
- Linux, macOS and Windows: MSVC is found without a Developer Prompt, and
  `--target x86_64-w64-mingw32` builds Windows programs with MinGW-w64.
- [Agent skills](skills/README.md) that teach Claude Code to use cx, `cx mcp`
  (a Model Context Protocol server for coding agents), exit codes that say
  what failed, and `cx help --format json|markdown`.

## Examples

[examples/](examples) has small, complete cx projects, one feature each
(libraries and tests, C, workspaces, features, CMake and system dependencies,
code generation, profiles, shared libraries, platform-specific dependencies,
modules, dependencies from git, vcpkg and configure scripts, popular
libraries together, a CMake project migrated with `cx init --from`,
coverage and fuzzing, a single-file program, a registry mirror with a patched
dependency, pkg-config, aliases with an external command, test cases and
benchmark baselines, a dependency policy with a reproducible build, a project
template, a CMake project fed by `cx cmake-provider`, inspection commands and
`[package.metadata]`, Conan and xmake packages, `import std`, the Ninja
backend, firmware, a static musl program, `[lints]`, constraints, overrides,
`cx upgrade` and resolving as of a date, a build script in C++, resources
shipped with `cx dist`, scoped packages, a Windows program built with MinGW-w64,
`cx fetch` for offline builds, C and C++ with standards and flags of their own,
error messages with fixes, a team's registry, and an index of upstream libraries
with its drafts, overlays and checks). Each `cx.toml` starts with the commands to
try; [examples/README.md](examples/README.md) says what each one shows.

## Installing cx

```sh
curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh   # Linux, macOS
cx self update                                                                     # later: update in place
```

On Windows: `powershell -ExecutionPolicy Bypass -c "irm https://github.com/AKJ7/cortex/releases/latest/download/install.ps1 | iex"`.
Package managers: `brew install AKJ7/cx/cx`, `scoop install cx/cx` (bucket
`https://github.com/AKJ7/scoop-cx`), `winget install AKJ7.cx`,
`uv tool install cx-bin`, `paru -S cx-bin`, `nix run github:AKJ7/cortex`, or
the Docker image `ghcr.io/akj7/cx`.
See [Installation](docs/src/installation.md) for the options and what's checked.

## Building cx

You need CMake 3.28 or newer and a C++23 compiler (GCC 14+, Clang 19+, or
MSVC from Visual Studio 2022 on Windows). Clang 18 works only with libc++:
with libstdc++ it gets no `std::expected`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure   # unit + end-to-end tests
cmake --install build                        # installs `cx`
```

The first configure downloads and builds cx's dependencies: libcurl, and on
Linux and macOS mbedTLS, for HTTPS registries (Windows uses its own TLS). Both are pinned by SHA-256 in
[cmake/Dependencies.cmake](cmake/Dependencies.cmake). That needs network
access once, and takes a minute or two.

At runtime, `cx` needs:

- `cmake` 3.25 or newer
- `git`, for git dependencies

It unpacks archives itself, so it doesn't need `tar`.

With Ninja installed, cx writes and runs the Ninja build itself; without it,
CMake builds with its default generator.

cortex is also a cx package ([cx.toml](cx.toml)), so a built `cx` can build and
test itself: `cx build`, then `cx test`. The CMake build above stays the way to
build cx from scratch; both use the same sources, the same pinned
dependencies, and the version in `cx.toml`.

## Commands

| Command | What it does |
| --- | --- |
| `cx new <path> [--lib] [--c]` | Create a package in a new directory (`--template T` to start from a template) |
| `cx init [path] [--lib] [--c]` | Create a package in an existing directory (`--from CMakeLists.txt` drafts its cx.toml, `--cmake-preset` adds a preset for `cx cmake-provider`) |
| `cx build [-r] [--profile P] [-j N] [-F features]` | Build the package and its dependencies (`--examples`, `--all-targets` for more; `--timings` for a report of where the time went) |
| `cx check` | Check the sources for errors without generating code or linking |
| `cx expand <file>` / `cx asm <file> [filter]` | Print a file after the preprocessor, or the assembly of its functions, with the build's flags |
| `cx debug [--bin B \| --test T]` | Build, then start a program under GDB, LLDB or the Visual Studio debugger |
| `cx run [--bin B \| --example E] [-- args]` | Build, then run a binary or example |
| `cx run hello.cpp [-- args]` | Build and run a single-file program (dependencies in a `// /// cx` block) |
| `cx watch [command]` | Run `cx check` (or another command) again whenever a source file changes |
| `cx test [-r] [filter] [-- ctest args]` | Build, then run the tests in `tests/` (each test case on its own with `[test] framework`) |
| `cx test --coverage [--report html\|lcov\|cobertura]` | Run the tests with coverage instrumentation and report the package's coverage |
| `cx bench [-- args]` | Build the benchmarks in `benches/` (release profile) and run them (`--save-baseline`, `--baseline` to compare) |
| `cx fuzz list/run/reproduce/minimize` | Build and run the libFuzzer targets in `fuzz/` (Clang) |
| `cx add <name>[@req]` | Add a registry dependency (pins `^<newest>` if no requirement is given) |
| `cx add <name> --git URL [--tag T]` | Add a git dependency |
| `cx add <name> --path ../dir` | Add a local dependency |
| `cx add <name> --system [--package P]` | Add an installed package (found with `find_package`) |
| `cx add <name> --pkg-config M [--version R]` | Add an installed library found through its pkg-config module |
| `cx add <name> --vcpkg [--package P]` | Add a vcpkg port (cx runs `vcpkg install`) |
| `cx add <name> --conan REF` / `--xmake SPEC` | Add a Conan package (`openssl/3.3.2`) or an xmake-repo package (`"glfw 3.4"`) |
| `cx add <name> --features a,b [--optional]` | Enable features of the dependency, or make it optional |
| `cx remove <name>` | Remove a dependency |
| `cx lock [--check \| --merge]` | Resolve and write `cx.lock` without building; settle merge conflicts in it |
| `cx update [names...]` | Re-resolve everything, or just the named packages, to the newest allowed versions (`--resolution=lowest` for the oldest, `--precise V` for one exact version) |
| `cx upgrade [names...]` | Raise the requirements in `cx.toml` to the newest compatible releases (`--incompatible` across majors, `--dry-run`), then update `cx.lock` |
| `cx tree [--invert NAME]` | Show the dependency tree (or what depends on a package) |
| `cx why <name>` (or `<name>[feature]`) | Show the shortest path to a package or a feature, with each declaration |
| `cx why --define N` / `--flag F` / `--toolchain` / `--source FILE` | Show which setting adds a define or flag, or chose the compiler, with file and line |
| `cx search <text>` / `cx info <name>[@req]` | Find packages in the registry / show one's versions, features and dependencies |
| `cx outdated` | Show locked, compatible and latest versions of the registry dependencies |
| `cx generate` | Write the generated CMake project, for IDEs |
| `cx cmake-provider` | Fetch the dependencies of a CMake project with `build = "cmake"` and print its dependency provider |
| `cx clean` | Delete `target/` |
| `cx cache info/gc/clean` | Show or clean up cx's cache of downloads and builds |
| `cx package` | Build a reproducible `.tar.gz` of the package and check that it builds |
| `cx publish [--registry R \| --index DIR]` | Publish to a registry (static directory or HTTP API) |
| `cx yank <name>@<version> [--undo]` | Hide a published version from new resolutions |
| `cx owner list/add/remove <name> [owner]` | Manage who may publish a package on a `cx-registry` server |
| `cx login [--registry R]` / `cx logout` | Store or remove a registry token |
| `cx config get/set/unset/list` | Show or change settings in the configuration files |
| `cx vendor` | Copy every locked dependency's sources into `vendor/`, for offline builds |
| `cx audit` / `cx verify` | Check `cx.lock` against advisories and `[policy]` / re-download and re-check every locked package (`--rebuild`: build twice and compare) |
| `cx sbom [--format spdx]` | Write a software bill of materials (CycloneDX or SPDX JSON) |
| `cx semver-check` | Compare the public API with the last published version, and check the version bump |
| `cx index keygen/sign/search/pubkey` | Sign a static registry index (Ed25519), and write its `search.toml` |
| `cx index init/import/overlay/lint` | Start an index of upstream libraries, draft its entries, write a CMakeLists.txt for a library without one, and find mistakes |
| `cx index check [--jobs N] [--resume] [--isolated]` | Build and link an index's packages as a user would |
| `cx index bump/revise/archives/site` | Add upstream's new releases, repair a published entry, check the archives, and write the index's website |
| `cx fmt [--check]` / `cx lint` | clang-format and clang-tidy over the package's own files |
| `cx doc [--open] [--no-deps]` | API reference of the package and its dependencies (Doxygen), in `target/doc/` |
| `cx metadata` | The resolved graph, targets and build paths as JSON, for IDEs |
| `cx install [--lib]` / `cx uninstall` | Install binaries (and a library with a CMake package config) into `~/.local` |
| `cx dist [--target T \| --all-targets] [--sign KEY]` | Write release archives of the programs, with `SHA256SUMS`, a manifest and install scripts, into `target/dist/` |
| `cx x <name>[@req] [-- args]` | Run a registry package's program without installing it |
| `cx tools list/install` | Show or download the external tools cx runs |
| `cx toolchain list/install/remove` | Manage the compilers `toolchain.compiler = "clang@22"` downloads |
| `cx target list/add` | Set up WebAssembly, Android or iOS builds from the SDK found |
| `cx version [--short]` | Print the package's version (each member's in a workspace) |
| `cx self update` / `cx self version` | Update cx itself, or show which cx this is (`cx --version` prints cx's version) |
| `cx completions <shell>` | Print the Tab-completion script for bash, zsh, fish or PowerShell |
| `cx mcp` / `cx skills list/install` | Serve cx's commands to coding agents (Model Context Protocol) / install the agent skills |
| `cx <name>` / `cx --list` | Run an `[alias]` or a `cx-<name>` program / list commands, aliases and external commands |

Common options:

- **`-r`/`--release`:** builds with optimizations. `--profile <name>` picks a
  custom profile from `[profile.<name>]` (sanitizers, LTO, ...).
- **`-p <member>`, `--workspace`:** in a workspace, work on one member or on
  all of them.
- **`--message-format json`:** JSON lines on stdout (diagnostics, artifacts,
  the resolved graph) for editors and CI. On a terminal, builds show a
  progress bar instead of the build tool's output.
- **`--locked`:** makes the command fail if `cx.lock` would change, which is
  useful in CI.
- **`--offline`:** never uses the network. Cached registry data and existing
  git clones are used instead.
- **Features:** `-F/--features a,b`, `--no-default-features` and
  `--all-features` choose which of your package's features to build.

Output is colored when it goes to a terminal. Use `--color=always|never|auto`
to override that. cx also honors `NO_COLOR`, `CLICOLOR_FORCE`/`FORCE_COLOR`
and `TERM=dumb`, and passes the setting on to compiler diagnostics.

## Package layout

```
cx.toml
include/<name>/...       public headers (makes the package usable as a library)
src/main.cpp             the binary named after the package
src/bin/<name>.cpp       more binaries (or src/bin/<name>/main.cpp)
src/**.cpp               library sources
examples/<name>.cpp      examples (`cx run --example <name>`)
benches/<name>.cpp       benchmarks (`cx bench`)
fuzz/<name>.cpp          libFuzzer targets (`cx fuzz run <name>`)
tests/*.cpp              one test executable per file (or tests/<name>/main.cpp)
```

Build output goes to `target/<profile>/` (`debug`, `release`, or a custom
profile). `[lib] kind = "shared"` builds the library as a shared library.

## cx.toml

```toml
[package]
name = "hello"
version = "0.1.0"
language = "c++"      # "c" or "c++"
standard = 23         # C++: 98, 11 ... 26; C: 90, 99, 11, 17, 23

[dependencies]
spdlog = "^1.14"                                                  # from the registry
fmt    = { git = "https://github.com/fmtlib/fmt", tag = "11.1.4" }
mylib  = { path = "../mylib" }
zlib   = { system = "ZLIB", version = "1.2" }
gtk    = { system = true, pkg-config = "gtk4", version = ">=4.10" }
ssl    = { conan = "openssl/3.3.2", package = "OpenSSL" }          # installed by Conan 2
glfw   = { xmake = "glfw 3.4" }                                    # installed by xrepo

[dev-dependencies]     # only linked into tests
# ...

[features]
default = ["logging"]  # enabled unless --no-default-features
logging = ["spdlog/color"]

[build]
defines = ["MY_FLAG=1"]
flags = ["-fno-exceptions"]
link-libraries = ["m"]
include-dirs = ["third_party"]
warnings = true        # -Wall -Wextra -Wpedantic (/W4 on MSVC)

[profile.asan]         # cx test --profile asan
inherits = "debug"
sanitizers = ["address", "undefined"]

[patch.spdlog]         # fix a dependency in place: unified diffs, or `path`/`git`
files = ["patches/spdlog-fix.patch"]
```

Several packages can share one `cx.lock` and `target/` as a
[workspace](docs/src/workspaces.md): a root `cx.toml` with
`[workspace] members = ["core", "apps/*"]`.

Dependency keys:

- **`version`** (or a plain string): a registry requirement, written Cargo
  style: `"1.2"` and `"^1.2"` mean `>=1.2.0, <2.0.0`. `~`, `=`, comparisons
  and `*` also work. Add `registry = "name"` to use a registry other than the
  default.
- **`git`**, optionally with one of `tag`, `branch` or `rev`. `cx.lock` records
  the exact commit. Repositories are cached in `~/.cache/cx`; set `CX_HOME` to
  use another location.
- **`path`**: a directory relative to the manifest.
- **`system`**: `true`, or a `find_package()` name. You can add `version` and
  `components`; or, with `system = true`, `pkg-config = "<module>"` to find it
  with pkg-config instead (`version` is then a requirement like `"1.6"`).
- **`vcpkg`**: `true`, or a vcpkg port name; cx installs it with vcpkg and
  finds it like a system package (`package`, `version`, `components`).
- **`conan`**: a Conan reference (`"openssl/3.3.2"`, ranges as Conan writes
  them), or `true`; Conan 2 installs it, and cx finds it with
  `find_package()`. **`xmake`**: an xrepo spec (`"glfw 3.4"`), or `true`;
  linked as `<name>::<name>`. Their versions are pinned in `cx-conan.lock`
  and `cx-xmake.lock`, never in `cx.lock`.
- **`build-system`**, **`libs`**, **`include-dirs`**: for git and path
  sources built with `configure` or SCons, which libraries to link.
- **`targets`**: the CMake targets to link. Without it, cx tries
  `<name>::<name>` and then `<name>`.
- **`options`**: `["KEY=VALUE"]` cache settings applied before a plain CMake
  dependency is added.
- **`features`**, **`default-features`**, **`optional`**: which of the
  dependency's features to enable, whether to enable its `default` feature,
  and whether it's only included when one of your features enables it.

A git or path dependency can be another cx package (one with a `cx.toml`). In
that case, its own dependencies are resolved too. It can also be any CMake
project, which is added with `add_subdirectory`.

## Version resolution and registries

cx picks one version of every package with
[PubGrub](https://nex3.medium.com/pubgrub-2fb6470504f), the algorithm uv and Dart's pub
use. When no combination of versions works, it explains why:

```
error: failed to resolve dependencies

  Because every version of newapi depends on mathx ^2.0.0 and app depends on mathx ^1.0.0, every version of newapi is incompatible with app.
  So, because app depends on newapi, version solving failed.
```

- **Lockfile:** `cx.lock` records every resolved version, git commit and
  archive checksum. Later builds reuse the locked versions until you run
  `cx update`.
- **Overrides:** a `path` or `git` dependency in your own `cx.toml` overrides
  the registry version of that package everywhere in the graph. Use it to test
  a local fork. A Conan or xmake dependency with an exact version overrides
  the same way. `[patch.<name>]` changes a dependency without depending on it
  yourself: diffs applied to the resolved version, or another source
  ([Patching a dependency](docs/src/dependencies.md#patching-a-dependency)).
- **Constraints and overrides:** `[resolver.constraints]` narrows a
  package's versions wherever it's used without making it a dependency, and
  `[resolver.overrides]` replaces every dependent's requirement on it
  ([Constraints and overrides](docs/src/dependencies.md#constraints-and-overrides)).
- **Registries:** name them in `.cx/config.toml` (`[registries] default =
  "https://..."`) or with `CX_REGISTRY` and `CX_REGISTRY_<NAME>`. URLs can be
  `https://`, `http://`, `file://` or a plain path. Tokens for private
  registries are stored with `cx login`. A `mirror` downloads a registry from
  another URL while `cx.lock` keeps the registry's
  ([Mirrors](docs/src/registries.md#mirrors)). The index layout is described in
  [Registries](docs/src/registries.md#hosting-a-registry).
- **Caching:** index files are cached and revalidated with conditional
  requests. A build whose dependencies are all locked doesn't touch the
  network. If the registry is unreachable, cx uses its cache and warns.
- **TLS:** certificates are always verified. Set `SSL_CERT_FILE` to use a
  different CA bundle.

## Package features

Features work like Cargo's. A feature can enable:

- other features (`"std"`)
- optional dependencies (`"dep:json"`, or just `"json"`)
- features of dependencies (`"fmt/color"`)

Every enabled feature is visible to C and C++ code as a macro that includes the
package name:

```cpp
#ifdef CX_FEATURE_MYLIB_LOGGING   // feature `logging` of package `mylib`
```

The lockfile covers all features, so building with different `--features`
never changes `cx.lock`.

## Agent skills

[skills/](skills/README.md) contains Claude Code skills for working with cx:
setting up packages, managing dependencies, migrating from CMake, publishing,
CI, and troubleshooting. Copy them into `~/.claude/skills/` (or a project's
`.claude/skills/`) to use them.

## Status

Good to know:

- The [public index](https://github.com/AKJ7/cx-index) is young. A library it
  lacks can be proposed with a pull request, or used from git, vcpkg, Conan or
  xmake.
- The public advisory database for `cx audit` is still empty.
- Windows has seen the least use of the three platforms, though CI tests it
  like the others.

## License

Apache-2.0. See [LICENSE](LICENSE).

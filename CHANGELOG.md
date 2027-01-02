# Changelog

All notable changes to cx are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/). Each entry points to the chapter of
[The cx Book](docs/src/introduction.md) that documents it.

## [Unreleased]

## [1.8.0] - 2027-01-02

### Added

- **`cx index check` links what it checks.** It links every object of a library
  whose CMakeLists.txt is in the index's overlay, so a source file that is missing
  there is found before a user finds it; `--link-all` does that for every package,
  and `link-all = false` in an entry turns it off. Packages with dependencies are
  also linked next to them. See
  [Maintaining an index](docs/src/registries.md#maintaining-an-index-of-upstream-libraries).

- **Checking many packages.** `cx index check --jobs N` checks several at once,
  with a log file for each, and `--resume` skips those that passed and haven't
  changed.

- **`cx index check --isolated`** builds in a container without a network and
  without the machine's libraries (Linux, with Podman or Docker), which finds
  forgotten dependencies and builds that download something. New index
  repositories (`cx index init`) use it in their Linux job.

- **`cx index overlay`** writes the CMakeLists.txt of a library that has none:
  headers only, a list of sources, or upstream's project in a subdirectory. It
  also updates an entry's checksums after an edit. `cx index bump` names source
  files of a new release that an overlay doesn't list.

- **`cx index import` finishes more of a draft.** It finds the CMake targets, the
  header and an old CMake minimum in the sources, suggests the license, and
  imports missing dependencies with `--with-dependencies`.

### Fixed

- **Undefined references with two packages where one uses the other.** The Ninja
  backend put a static library that several CMake dependencies share before some
  of its users, so `sqlite3` next to `sqlitecpp`, or `freetype` next to
  `harfbuzz`, didn't link. See
  [Build backends](docs/src/toolchains.md#build-backends).

- **Two builds of one project at once** no longer break each other, for example
  a coding agent's and your own. The second one waits for the first
  (`Blocking waiting for another build in ...`). See
  [Several builds at once](docs/src/output.md#several-builds-at-once).

- **macOS: packages with several weak frameworks link.** The Ninja backend kept
  `-weak_framework` only for the first one of a CMake dependency such as `sdl3`, and the
  linker took the next name for a file.

- **`cx index check` and SDL 2 on Windows.** The test program's `main` has parameters, which
  SDL's header needs there.

- **Overlays on Windows.** `cx index init` writes a `.gitattributes` that keeps git from
  changing line endings, which made overlay files fail their checksum. See
  [Maintaining an index of upstream libraries](docs/src/registries.md#maintaining-an-index-of-upstream-libraries).

- **Workspaces on Windows, from any spelling of their path.** Started in `c:\ws` instead of `C:\ws`, as VS Code
  does, or through a short name such as `RUNNER~1`, cx said that the workspace's `members` doesn't list the
  package.

- **A relative path in `CMAKE_TOOLCHAIN_FILE`** works with CMake 4.5, which looked for the file in the wrong
  directory when it checked the compiler.

## [1.7.0] - 2026-12-29

### Added

- **A public index.** Without a configured registry, cx uses
  [cx-index](https://github.com/AKJ7/cx-index) at `https://akj7.github.io/cx-index`,
  and checks its signature. Anyone can propose a package with a pull request.
  `CX_REGISTRY` and `registries.default` still win. See
  [The public index](docs/src/registries.md#the-public-index).

- **Errors show the line they are about.** A mistake in `cx.toml`, `config.toml`,
  `cx.lock`, a template, a script's manifest, a patch or a file read by `cx init
  --from` is shown with the lines around it and marked, drawn by
  [miette](https://github.com/AKJ7/miette). Below it, `help:` says what to do, and
  `fix:` shows the corrected line where it is clear: missing quotes or commas,
  mistyped names, `[bin]` for `[[bin]]`, `"1.0"` for `"1.0.0"` and more. `NO_GRAPHICS=1` prints sentences for
  screen readers instead. Lines of `credentials.toml` are never shown. See
  [Errors in files](docs/src/output.md#errors-in-files).

- **C and C++ as separate languages.** `[build]` and profiles take `c-flags` and
  `cxx-flags` next to `flags`; `package.c-standard` is the standard of a C++
  package's C sources; and `package.interface-standard` says what a library's
  public headers need when that is older than what it compiles with, so a C++23
  library can be used by, and resolved for, a C++17 package. See
  [Languages and standards](docs/src/package-layout.md#languages-and-standards).

- **Modules in the developer tools.** `cx semver-check` compares what C++20
  modules export, with `import std` if they use it, so packages without headers
  are checked too. `cx check` works on modules in a fresh `target/` with the CMake
  backend. See
  [Modules in the developer tools](docs/src/modules.md#modules-in-the-developer-tools).

- **Maintaining an index of upstream libraries.** `cx index import` drafts entries
  from vcpkg ports and Conan recipes, `cx index check` builds them as a user
  would, `cx index bump` adds upstream's newest releases, and `cx index site`
  writes a website: a search, a page per package with its links, features and advisories,
  and with `--outside` also what Conan, vcpkg and xmake have, marked as not checked and with
  the `cx add` line for it. Entries can say where they build
  (`platforms`), and `cx add` warns on other machines. `cx index lint` finds what is
  missing or wrong in entries, and refuses changes to published versions; `cx index
  archives` finds upstream archives that changed or are gone, and an index can name an
  `archive-mirror` with copies of them. See
  [Maintaining an index of upstream libraries](docs/src/registries.md#maintaining-an-index-of-upstream-libraries).

- **Repairs to published entries.** An index entry can have a `revision`: when an
  option, a target or an overlay turns out to be wrong, `cx index revise` copies the
  entry, and the repair goes into the copy. `cx.lock` records the revision and keeps it
  until `cx update`. See
  [Repairing a published entry](docs/src/registries.md#repairing-a-published-entry).

- **Old copies of a signed index are refused.** `cx index sign` and `cx-registry` write
  `files.toml`, a signed list of every file, and cx checks each file against it, so a
  server can't hide a yanked version behind last month's files. `--valid-for 14d` makes
  the list expire, and `signed-list = true` refuses a registry without one, as cx does
  for the public index. `cx install`, `cx vendor` and `cx publish` now check a registry's
  signatures too. See [Old copies](docs/src/security.md#old-copies).

- **Test cases on firmware.** `cx test --target thumbv7m-none-eabi` lists and runs
  each test case on QEMU's emulated board, and `cx run --target ... -- ARGS`
  passes arguments to it, both through semihosting. The `embedded-cortex-m`
  template and `examples/30-firmware` come with a small test framework that needs
  no C++ library. A workspace's `cx.toml` can hold `[target.<...>.build]` for its
  members, and registry entries say whether a package is `freestanding`, so a
  hosted-only one is refused before it is downloaded. See
  [Tests on the board](docs/src/embedded.md#tests-on-the-board).

- **`cx-registry` for more users.** Requests are handled at the same time
  (`--threads`), so clients can publish together. `--quota` and
  `--max-uploads-per-hour` limit what each user stores and uploads. The server is
  also a website: the pages of `cx index site`, the published sources, and
  download counts. See
  [Web pages and download counts](docs/src/publishing.md#web-pages-and-download-counts).

- **An index as a repository.** `cx index init` starts the git repository of an
  index, with GitHub workflows that build what a pull request changes, propose
  upstream's new releases every night, and publish the signed index with its
  website. `cx index check --changed-since` and `cx index bump --all` are what they
  run. See
  [Maintaining an index of upstream libraries](docs/src/registries.md#maintaining-an-index-of-upstream-libraries).

- **`cx-registry` for the public.** `--storage s3://...` keeps the index in an S3
  object store. People can sign in with GitHub to make their own accounts and
  tokens and to claim the scopes of their name and organizations. And `cx index
  check --pending` is a worker that builds every published version and records
  where it builds. See
  [Accounts through GitHub](docs/src/publishing.md#accounts-through-github),
  [Object stores](docs/src/publishing.md#object-stores) and
  [Building what is published](docs/src/publishing.md#building-what-is-published).

- **Managed compilers for bare metal.** `cx target add thumbv7m-none-eabi` (and the
  other Cortex-M and RISC-V presets) uses a cross GCC managed by cx when PATH has
  none, once such a release is pinned. `toolchains/` builds and signs the
  project's GCC releases. See
  [Managed cross toolchains](docs/src/toolchains.md#managed-cross-toolchains).

- **Performance budgets.** `tests/perf.sh` times starting cx, builds with nothing
  or one file to do, and resolving. CI fails when a change makes one of them
  slower. The numbers, also compared with CMake, Ninja and Cargo, are in
  [Performance](docs/src/performance.md).

### Changed

- With GCC and the CMake backend, `import std` uses the module in cx's cache, as
  with Clang, instead of compiling it in every build directory (about 2.5 s less
  for a first build).
- A changed `CFLAGS`, `CXXFLAGS`, `CUDAFLAGS`, `HIPFLAGS` or `LDFLAGS` takes effect
  on the next build with the CMake backend, too, not only in a new `target/`. The
  standard library module of `import std` is built with `CXXFLAGS`.
- TOML errors about an invalid value or a duplicate key give the column where it
  starts, not where it ends.

### Fixed

- The Ninja backend ignored a `CMAKE_TOOLCHAIN_FILE` environment variable for the
  packages cx builds, while CMake applied it to the other dependencies. On Windows
  this mixed two C++ runtimes in one program, also in cx's own releases.
- With MSVC, the Ninja backend passed the compiler's flags to `link.exe` when a
  toolchain file or `CXXFLAGS` was set, and linked DLLs without `/dll`.
- The artifact cache's key with the Ninja backend includes the flags from
  `CFLAGS`, `CXXFLAGS` and toolchain files, so a library compiled with other
  flags is never reused.
- `cx check`, `cx expand` and `cx asm` failed on sources that may import modules
  when the CMake backend hadn't built them, and `cx expand` and `cx asm` always
  did with GCC. `cx check` with Clang no longer warns about an unused `-c`.
- Firmware libraries are no longer built with `-fPIC`, and the `embedded-cortex-m`
  template's `memory.x` puts `.got` into RAM: a library's global variables could
  be read through an uninitialized table. In a project made from the template,
  change `*(.data .data.*)` to `*(.data .data.*) *(.got .got.*)`.
- The artifact cache never reuses a hosted build of a library in a freestanding
  one.
- `cx debug` no longer starts QEMU's emulated boards with an option they don't
  have; it says that it can't debug through them.
- `cx why --source` on a C source of a C++ package no longer lists the package's
  C++ standard.
- `cx doc` with `CLANG_ASSISTED_PARSING = YES` in a package's `Doxyfile` works for
  packages with C++20 modules: the setting is off for them.  
- On phones and tablets, the website of an index shows its whole wall of cubes instead of the upper half
  ([Registries](docs/src/registries.md)).

## [1.6.0] - 2026-12-29

### Added

- **Scoped packages.** Packages can be named `<scope>/<name>`, such as
  `acme/zlib`, and only the scope's owners publish into it. `cx-registry scope
  add|list|remove` manages scopes. Names without a scope work as before. See
  [Scoped packages](docs/src/publishing.md#scoped-packages).
- **Publishing a workspace.** `cx publish --workspace` (or `-p A -p B`)
  publishes the members in dependency order: all of them are packaged, checked
  and built against each other before the first upload, and versions the
  registry already has are skipped. `cx package` takes the same options, and
  `package.publish = false` keeps a member out. See
  [Publishing a workspace](docs/src/publishing.md#publishing-a-workspace).
- **`links`.** `[lib] links = "z"` (or `links` on a dependency) says which
  native library a package provides, and two packages in one build that provide
  the same one are an error that names both. See
  [One copy of a native library](docs/src/dependencies.md#one-copy-of-a-native-library).
- **Limits for archives.** Packages that unpack to more than
  `archive.max-size`, `max-entries`, `max-ratio` or `max-path` allow are
  refused; nesting in TOML, SPDX expressions and conditions is limited too. See
  [Hostile archives](docs/src/security.md#hostile-archives).
- **Tests and named examples as `artifact` messages.** With
  `--message-format json`, `cx build --tests` reports where each test program
  is, and `cx build --example <name>` where the example is, so that editors
  can debug them. See [Build output and JSON](docs/src/output.md).
- **`cx fetch`** downloads and checks everything `cx.lock` names, for every
  platform or one `--target`, without building; `--tools` adds the compiler,
  CMake and Ninja. `cx build --offline` then works. See
  [Continuous integration](docs/src/ci.md).
- **MSVC without a Developer Prompt.** On Windows cx finds Visual Studio and
  the Windows SDK itself, and prefers MSVC to a `g++` in `PATH`. See
  [Windows](docs/src/toolchains.md#windows).
- **`toolchain.compiler = "clang-cl"`** (or `clang-cl@22`): a managed Clang
  that uses MSVC's headers and libraries.
- **`--target x86_64-w64-mingw32`** (also `i686` and `aarch64`) builds Windows
  programs with the MinGW-w64 in `PATH`, without a `[target.*]` section. See
  [MinGW-w64](docs/src/toolchains.md#windows-programs-with-mingw-w64).
- **`standard` in profiles.** `[profile.cxx23] standard = 23` builds the
  package (in a workspace, the members) with a newer standard than
  `package.standard`, on GCC, Clang and MSVC alike; lowering it is an error.
  `cx metadata` reports each package's `language` and `standard`. See
  [Profiles](docs/src/profiles.md#testing-another-standard).
- **Optional module units.** `[lib] modules = { files = ["modules/*.cppm"],
  required-features = ["module"] }` builds module units outside `src/` only
  when the feature is on, so a header-only package can offer `import name;`
  without requiring module support from every user. See
  [C++20 modules](docs/src/modules.md#optional-module-units).
- **Long help.** `cx <command> --help` and `cx help <command>` now explain
  the command (behavior, examples, related settings) and add details to its
  options; `-h` stays the short form. The man pages carry the same text, and
  `cx help --format json` has `description`, each option's `details` and each
  exit code's `meaning`. The book's
  [commands reference](docs/src/reference/commands.md) is now generated from
  the same command table, so all of them always agree.
- **`cx bench --release` and `--debug`.** `--release` is accepted as for
  `build`, `run` and `test` (it is already the default); `--debug` benchmarks
  the debug profile.
- **`semver-check-exclude`** in `[package.metadata.cx]` leaves headers out of
  `cx semver-check`. See
  [Leaving headers out](docs/src/publishing.md#leaving-headers-out).
- **`cx publish --dry-run` works without a registry,** and says which checks it
  skipped.

### Changed

- **`cx semver-check` compares the members of class templates.** Public and
  protected members of class templates and their partial specializations count
  by name and signature, so a release that passed before can now be refused
  for removing or changing one. See
  [API checks](docs/src/publishing.md#api-checks-cx-semver-check).
- **`cx package` and `cx publish` fail when the package's own headers don't
  compile** in the API check, instead of warning and publishing unchecked.

### Security

- **Archives could create symbolic links outside the destination** by making
  one link through another. Links below a link, and links that go up again after
  one, are refused now, as are names with a NUL byte.
- **Small archives could use up memory or disk:** a zip entry's claimed size was
  reserved in memory before reading it, and copies made for hard links weren't
  counted.
- **Deeply nested TOML, SPDX expressions and `cfg(...)` conditions** could
  overflow the stack.

### Fixed

- **A dependency's `license`** was ignored unless it was declared with
  `workspace = true`, so `cx sbom` and `[policy]` never saw it.
- **TOML numbers:** `+-5`, `--1.5` and `0x-5` are errors, and the lowest 64-bit
  integer is read.
- **SPDX expressions with two exceptions,** `(MIT WITH a) WITH b`, are errors.
- **Short `cx fuzz` runs** spent most of their time looking up function names
  for libFuzzer's log.
- **Windows: writing a file another thread or process has open** (the shared
  cache, a virus scanner) failed at once; cx now tries again for a second.
- **`cx info` and `cx search` with `--registry <name>`** suggested dependency
  lines without the registry, which would have looked in the default one.
- **clang-cl: reproducible builds** passed MSVC's `/pathmap`, which clang-cl
  rejects.
- **A MinGW DLL with the Ninja backend** was named and linked like a Linux
  shared library; such builds go to CMake now.
- **`cx semver-check` no longer reports a function that returns a lambda** as
  changed in every release: source locations aren't part of a type.
- **`cx semver-check` finds the headers of CMake dependencies** that keep them
  in other places than `include/`, such as GoogleTest, by asking CMake.
- **Several cx processes can share a cache.** Fetching the same git dependency
  or unpacking the same package at once made some of them fail; now one does
  it while the others wait, and `cx cache gc` waits too.
- **Windows: a changed `[[generate]]` output** (a header) only reached the sources
  that include it one build late.
- **Windows: `cx uninstall` left the files of a CMake-built package behind,**
  such as everything `cx install --lib` installs, and reinstalling left files the
  new version no longer has. Packages installed with an older cx need
  `cx install` once more before `cx uninstall` finds their files.
- **MSVC with the Ninja backend:** C++20 modules failed to build, and so did
  every source without a compiler cache such as `ccache`; packages with
  `precompiled-headers` failed in debug builds.
- **MSVC: debug builds no longer link incrementally.** After two builds within
  moments, the program could keep the old code of a changed library.
- **MSVC: `reproducible = true` maps paths.** The compiler ignored `/pathmap`,
  because it needs `/experimental:deterministic` too.
- **Windows: `[patch] files` in a git checkout.** Git's default settings give
  patch files CRLF line ends, so they didn't apply and changed `cx.lock`; those
  line ends no longer count.
- **Windows: `cx test --coverage` with GCC** failed with "unknown coverage back
  end".
- **Windows: `tools.<name>`** (and `CX_CMAKE` and the like) may name a program's
  path without `.exe`, and bash completion works in Git Bash.
- **MSVC: a CMake dependency's standard no longer overrides the package's.**
  A dependency that declares `cxx_std_17` added `-std:c++17` after the
  package's `-std:c++20` with the Ninja backend; every spelling (`-std=`,
  `-std:`, `/std:`) is now left out of dependencies' usage requirements.
- **`cx bench --help`** names `release` as the default profile, and so do
  `cx install`, `cx x` and `cx dist` (`[dist] profile` first) for theirs.
- **`--jobs`' help** names `build.jobs`, which it falls back to.
- **`uses: AKJ7/cortex/setup-cx@v1` resolves.** Each stable release moves the
  `v1` tag, as the docs and the action promise.
- **The book's search works,** and covers the pages' full text instead of
  only headings (`/` or Ctrl+K opens it). The sidebar's title no longer
  overlaps the search box, long chapter names wrap, the sidebar and outline
  keep their widths and can be collapsed, and pages link to the previous and next chapter.
- **The modules chapter asks for GCC 15,** and names what GCC 14 fails on.

## [1.5.0] - 2026-12-19

### Changed

- **`build.backend` defaults to `"auto"`.** cx writes the Ninja build itself
  (`target/<profile>/cx-ninja/`) for every build it can, which skips CMake's
  configure step; `"cmake"` keeps the old behavior. CMake still finds what
  only it knows (system, vcpkg, Conan, xmake, plain CMake, configure and SCons
  dependencies, toolchain files, CUDA and HIP toolkits) in a small project
  under `cx-ninja/cmake-deps/`, and builds packages with `build.cmake`,
  `cx install --lib` and CUDA's separable compilation.
  ([Build backends](docs/src/toolchains.md#build-backends))
- **Faster warm builds with the Ninja backend.** cx keeps what it asked the
  compiler in `cx-ninja/cx-compilers/` until the compiler changes, and runs
  no CMake build step for dependencies CMake only finds (system, pkg-config,
  vcpkg, Conan, xmake); the ones it builds run through the dependencies'
  own Ninja files, without `cmake --build`.
  ([Build backends](docs/src/toolchains.md#build-backends))

### Added

- **Build scripts in C and C++.** A `build.c` or `build.cpp` next to
  `cx.toml` is compiled for the build machine and run before the package
  builds, with an environment of its own (`CX_OUT_DIR`, the target's `cfg`
  values, the compilers, the enabled features, `PATH`; empty `HOME` and
  temporary directories). It reports sources, include directories, defines,
  libraries, pkg-config modules and what reruns it through a TOML result file,
  which the new `<cx/build.h>` writes for it. Both backends build the result,
  so unlike `build.cmake` such packages keep the Ninja backend. Stamps keep
  warm builds from compiling or running it again; `cx why --define` names
  the script, and `cx generate` runs it. Index entries mark such packages
  `build-script = true`. ([build.c and build.cpp](docs/src/build-scripts.md#buildc-and-buildcpp))
- **The Ninja backend builds almost everything.** It now also builds
  `[[generate]]` steps and their build-dependencies (for the host in cross
  builds), test cases (`[test] framework`), precompiled headers and unity
  builds, `[[resource]]` files, the coverage and fuzz profiles, firmware
  settings, `--target` builds (cx applies managed targets' and bare-metal
  presets' `cmake-defines` itself; CMake evaluates toolchain files), the
  artifact cache (keyed by cx) and the remote artifact store, every kind of
  dependency (CMake finds and builds the ones cx doesn't, probed through its
  file API), CUDA, HIP and SYCL code, module units with `lib.kind = "both"`,
  and MSVC on Windows from a Developer Command Prompt (also with ASan, LTO,
  reproducible output, precompiled headers and `import std`). Its compile
  commands match the CMake backend's, defines and include directories in the
  same order.
  ([Build backends](docs/src/toolchains.md#build-backends))
- **`build.module-scan = "p1689"`.** The Ninja backend can find C++ module
  dependencies with the compilers' P1689 scans (`clang-scan-deps`, GCC 14's
  `-fdeps-format`) and Ninja's dyndep step, so an `import` inside `#if` no
  longer counts and running `ninja` by hand after editing imports is enough;
  also `CX_MODULE_SCAN`. ([Scanning for modules](docs/src/modules.md#scanning-for-modules))

- **Resolving as of a date.** `[resolver] exclude-newer = "2026-11-01"` and
  `cooldown = "7d"` leave out versions published after a time or less than a
  while ago; `cx update --exclude-newer` and `--cooldown` set them for one
  run. Index entries record `published` (`cx publish` writes it for static
  indexes, `cx-registry` sets it on upload). Locked versions always win, so a
  cooldown never downgrades; failure reports say which version was excluded
  and why, and `cx outdated` shows a `Held back` column.
  ([Resolving as of a date](docs/src/dependencies.md#resolving-as-of-a-date))
- **`cx dist`.** Release archives of a package's programs in `target/dist/`:
  one per platform (`.tar.gz`, `.zip` for Windows targets, reproducible with
  `SOURCE_DATE_EPOCH`), `dist-manifest.toml` in the layout of cx's own
  `cx-release.toml`, `SHA256SUMS`, an optional signature (`--sign`), a
  CycloneDX SBOM and `install.sh`/`install.ps1`, configured in `[dist]`.
  `--all-targets` builds every `[dist] targets` entry cx has a toolchain for;
  `--manifest-only` describes archives collected from several machines.
  Programs sit at each archive's top; `[dist] strip` strips them and
  `[dist] manifest` renames the manifest. cx's own releases are now made
  with `cx dist` (same archive layout as before, so `cx self update` from
  older versions keeps working).
  ([Distributing programs](docs/src/distributing.md))
- **`cx x` and prebuilt binaries.** `cx x tool@1 -- args` runs a registry
  package's program without installing it, building it once in
  `<cache>/runs/` (cache kind `runs`). Index entries may list prebuilt
  archives (`[[version.binary]]`, published with `cx publish --binaries
  target/dist`, stored by the registry); `cx install` and `cx x` use the one
  for this machine when no features or profile are asked for, and `--build`
  compiles anyway. ([Running a tool without installing it](docs/src/installing.md#running-a-tool-without-installing-it))
- **Trusted publishing.** `cx-registry trust add <ROOT> <PACKAGE> --github
  OWNER/REPO --workflow FILE` lets a GitHub Actions workflow publish without
  a stored token: `cx publish` trades the job's OIDC identity token (with
  `id-token: write`) for a publish token that lasts 15 minutes and is never
  written to disk. The server checks the token's RS256 signature, issuer,
  audience, expiry, repository, workflow and environment. New credential
  provider `cx:trusted-publishing`; not yet on a Windows `cx-registry`.
  ([Trusted publishing from CI](docs/src/publishing.md#trusted-publishing-from-ci))
- **Man pages.** `cx completions man <DIR>` writes `cx.1` and a page for
  every command and subcommand (`cx-build.1`, `cx-cache-gc.1`, ...),
  generated from the command table like `--help` and the completion
  scripts. Release archives for Linux and macOS carry them in
  `share/man/man1/`, and `install.sh` installs them
  (`CX_INSTALL_MAN_DIR`). ([Man pages](docs/src/installation.md#man-pages))
- **Package managers.** Each stable release is packaged for Homebrew
  (`brew install AKJ7/cx/cx`), Scoop, winget (`AKJ7.cx`), PyPI
  (`uv tool install cx-bin`), the AUR (`cx-bin`), Nix
  (`nix run github:AKJ7/cortex`) and Docker (`ghcr.io/akj7/cx`, with CMake,
  Ninja and a managed Clang). Every package installs the release's own
  programs, unchanged. `cx self update` leaves such installs to their package
  manager and names its update command.
  ([Package managers](docs/src/installation.md#package-managers))
- **Resources.** `[[resource]]` entries (`files`, `to`, `targets`) copy files
  that programs read at run time next to them: again whenever one changes,
  without relinking. Dependencies' resources go into a directory of their
  own, `cx install` puts them in `<prefix>/share/<package>/`, `cx dist`
  archives keep them, and `cx package` always packs them. A generated
  `<package>/resources.hpp` (`.h` for C) has `resource_dir()`, which finds
  them relative to the running program (or `<PACKAGE>_RESOURCE_DIR`).
  On Windows, every program now gets copies of the DLLs it links.
  ([Resources](docs/src/package-layout.md#resources))
- **`cx why` for build settings.** `cx why --define NAME`, `--flag FLAG`,
  `--toolchain` and `--source FILE` say which setting adds a define or flag
  or chose the compilers, with its file and line, what passed it on (a
  profile's `inherits`, a feature's dependent) and what it overrode (`CXX`
  over a configuration file over cx.toml). `--source` also shows the compile
  command from `compile_commands.json`; `--message-format json` writes a
  `why-setting` message, and `cx mcp` offers it as `why_setting`.
  ([cx why](docs/src/reference/commands.md#build-settings))
- **Examples** 34 and 35: a build script in C++ (a generated table and
  header, a feature and an environment variable it reads, both backends), and
  resources shipped with `cx dist` (`resource_dir()`, a test fixture,
  `cx why --define`/`--source`); 33 also resolves as of a date
  (`cx update --exclude-newer`). ([examples](examples/README.md))

### Fixed

- **The Ninja backend works with samurai** (Alpine's `ninja`, which reports
  version 1.9). The generated `build.ninja` asks for Ninja 1.10 only when
  `build.module-scan = "p1689"` needs dyndep, else 1.7
  ([Build backends](docs/src/toolchains.md#build-backends)).
- **`--locked` accepts a `cx.lock` checked out with CRLF line endings**
  (git's `core.autocrlf`, the default on Windows), and cx no longer rewrites
  such a file when only its line endings differ.
  ([In CI](docs/src/lockfile.md#in-ci))
- **Plain CMake dependencies link on Windows with the Ninja backend.** cx
  read the link line CMake reported with POSIX quoting rules, which dropped
  the backslashes of paths such as `_deps\curl-build\lib\libcurl.lib`, and
  took system libraries such as `bcrypt.lib` for files in CMake's build tree.
  ([Build backends](docs/src/toolchains.md#build-backends))
- **The Ninja backend applies `CFLAGS`, `CXXFLAGS` and `LDFLAGS`** (and
  `CUDAFLAGS`, `HIPFLAGS`) as the CMake backend does: with one of them set,
  the compilers and every flag come from CMake, as with a toolchain file.
  Before, they were ignored, so `LDFLAGS=-static` built a dynamic program.
  ([Build backends](docs/src/toolchains.md#build-backends))
- **A file name without a directory works where cx writes a file**, such as
  `cx index keygen --out release.key`, which failed with "could not create
  directory ``".

## [1.4.0] - 2026-12-18

### Added

- **`import std` without CMake's experimental gate.** cx finds the standard
  library's module sources itself (libc++'s and libstdc++'s
  `*.modules.json`, MSVC's `std.ixx`), so `import-std = true` works with any
  CMake that builds modules. Clang's `std` module is built once per
  compiler, standard and BMI-relevant flags into `<cache>/std-modules/` and
  shared by every project (cache kind `std-modules`); GCC and MSVC build it
  in the build tree. Unsupported compilers get an error naming the ones that
  work. `cx new --modules` starts a project with a module and `import std;`.
  ([C++20 modules](docs/src/modules.md#import-std))
- **A Ninja backend.** `build.backend = "ninja"` (or `"auto"`, or
  `CX_BUILD_BACKEND`) builds a graph of cx packages by writing `build.ninja`
  directly, without CMake's configure step: the same targets, outputs,
  features, profiles, compile commands, `cx test`, `cx check` and
  `cx install`, with C++20 modules found from the sources and `import std`
  from the cached module. `"ninja"` names what it can't build; `"auto"`
  falls back to CMake. ([Build backends](docs/src/toolchains.md#build-backends))
- **Managed GCC, cross compilers and musl targets.** GCC releases, cross
  compilers (`cx toolchain install gcc@15 --target aarch64-linux-gnu`) and
  musl sysroots for Clang are supported as managed toolchains, checked
  against their SHA-256 and an Ed25519 signature before unpacking. `cx build
  --target x86_64-linux-musl` uses them without a `[target.*]` section, and
  musl programs link statically (`[target.<triple>] static`). No GCC release
  is pinned yet. ([Managed cross toolchains](docs/src/toolchains.md#managed-cross-toolchains))
- **Bare-metal targets.** `[target.'cfg(target_os = "none")'.build]` with
  `freestanding`, `linker-script` (also `{pkg:<dependency>}/memory.x`) and
  `binary-formats` (`bin`, `hex` images); `package.freestanding` for
  dependencies a freestanding build may use; text/data/bss sizes after the
  build and a `firmware-size` JSON message; `cx target add` presets for
  Cortex-M, RISC-V and ESP32 with QEMU runners; and the
  `embedded-cortex-m` template for `cx new`. ([Bare-metal targets](docs/src/embedded.md))

- **CUDA and HIP sources.** `.cu` and `.hip` files are sources like `.cpp`
  ones: cx enables the language, finds the toolkit (with an error that says
  what to set when it can't), links the runtime, and passes the C++ compiler
  as nvcc's host compiler. `[build.cuda]` and `[build.hip]` set the
  `architectures` (the root's), the `standard`, `separable-compilation` and
  `compiler = "clang"`; `required-features` keeps GPU code optional, so the
  CPU code builds without a toolkit. Index entries carry
  `languages = ["cuda"]`, `cx info` shows it, and `cx add` warns when no
  toolkit is found. GPU dependencies come from the artifact cache, keyed by
  the toolkit and the architectures; `cx check` checks `.cu` files too, and
  an installed toolkit or another `compiler` needs no `cx clean`.
  ([GPU code](docs/src/gpu.md))
- **SYCL.** `[build.sycl]` compiles and links a package with `-fsycl` (and
  the root's `targets` as `-fsycl-targets`), optionally behind
  `required-features`, with a clear error for compilers without SYCL.
  ([SYCL](docs/src/gpu.md#sycl))
- **`cx mcp`**: a Model Context Protocol server on stdio, whose tools
  (`build`, `check`, `test`, `run`, `fmt`, `add`, `remove`, `metadata`,
  `tree`, `why`, `info`, `search`, `help`) run cx and return its output with
  the exit code and its kind. ([Coding agents](docs/src/agents.md#mcp-server))
- **Exit codes that say what failed.** `2` usage, `3` invalid cx.toml or
  configuration, `4` resolution, `5` network or registry, `6` build, `7`
  tests, `8` `--locked` would change cx.lock, `9` audit findings, `1`
  anything else; with `--message-format json`, a final `exit` message with
  the code and its kind. ([Coding agents](docs/src/agents.md#exit-codes))
- **`cx help --format json|markdown`**: the reference of every command,
  option and exit code of the installed cx, or of one command, from the same
  table as `--help`. ([Coding agents](docs/src/agents.md))
- **`cx skills list|install`**: the Claude Code skills of `skills/` are
  compiled into cx, so `cx skills install` writes the ones that describe the
  installed version into `.claude/skills/` (or `~/.claude/skills/` with
  `--global`). ([Coding agents](docs/src/agents.md#agent-skills))
- **Usage notes for agents.** `cx info <name> --usage` prints the file
  `package.usage` names (packaged by `cx package`), else the `## Usage`
  section of the package's README. ([Coding agents](docs/src/agents.md#usage-notes))
- **`[lints]`: warnings in cx.toml, on every compiler.** A `level`
  (`none`, `default`, `strict`, `pedantic`), portable lints by name
  (`conversion = "deny"`, `shadow = "warn"`, `unused-parameter = "allow"`)
  mapped to GCC, Clang and MSVC flags, and `[lints.<compiler>] flags`.
  `default` is exactly the old warning set. `deny-warnings = true`,
  `--deny-warnings` (on `build`, `check`, `run` and `test`) or
  `CX_DENY_WARNINGS=1` make the package's warnings errors, through CMake's
  `COMPILE_WARNING_AS_ERROR`. Workspaces share `[workspace.lints]` with
  `[lints] workspace = true`. ([Warnings and lints](docs/src/profiles.md#warnings-and-lints))
- **`cx upgrade`** raises registry requirements in cx.toml to the newest
  compatible releases (`^10.1` to `^10.2.1`), or with `--incompatible` across
  major versions, keeping each operator and the file's comments, then updates
  cx.lock; cx.toml is restored if that doesn't resolve. `--dry-run` shows the
  changes. `cx update --upgrade` (with the same options) is the same.
  ([Upgrading requirements](docs/src/dependencies.md#upgrading-requirements))
- **`[resolver.constraints]` and `[resolver.overrides]`.** A constraint
  narrows a package's versions wherever it's used without making it a
  dependency; an override replaces every dependent's requirement on it.
  Failure reports name them, and `cx tree`/`cx why` mark overridden edges.
  ([Constraints and overrides](docs/src/dependencies.md#constraints-and-overrides))
- **`cx update <name> --precise <version>`** locks one package at exactly
  that version and keeps everything else. ([Updating](docs/src/lockfile.md#updating))
- **Examples** 28–33: `import std`, the Ninja backend, firmware with a board
  support package, a static musl program, `[lints]` in a workspace, and
  constraints, overrides, `--precise` and `cx upgrade` against a registry kept
  in the example. ([examples](examples/README.md))

### Changed

- **`cx update` takes options after the package names** (`cx update zlib
  --precise 1.3.1`), as `cx upgrade` does; only `--` ends the options.
- **Exit codes.** Scripts that check for a non-zero exit code keep working,
  but most errors no longer exit with `1` (see above), and a failed
  `cx test` exits with `7` instead of ctest's own `8`, adding
  `error: N tests failed`.

### Removed

- **`CX_CMAKE_IMPORT_STD_GATE`**: `import std` no longer uses CMake's
  experimental support.

### Fixed

- **`[build.sycl]` with a clang++ that can't link SYCL.** The `-fsycl` check
  now compiles and links a test program with the package's flags, so a
  compiler without the device linker (`spirv-link`) gets cx's error instead of
  a link failure.
- **The Ninja backend on Apple Silicon** passes `-arch arm64`, as CMake does,
  so both backends compile with the same flags.
- **The `embedded-cortex-m` template and example 30 on Apple Silicon.** Their
  start-up code is only compiled for freestanding builds, so the host build
  (`cx run` without `--target`) no longer tries to compile a Cortex-M vector
  table on an arm64 Mac.

## [1.3.0] - 2026-12-13

### Added

- **Conan and xmake dependencies.** `{ conan = "openssl/3.3.2" }` installs a
  package from ConanCenter or one of your Conan remotes (`remote`), found with
  `find_package()`; `{ xmake = "glfw 3.4" }` installs one from xmake-repo with
  `xrepo`, linked as `glfw::glfw`. `options` are the recipe's options or the
  package's configs; Conan's settings come from cx's platform, profile,
  standard and managed compiler. Versions are pinned in `cx-conan.lock` and
  `cx-xmake.lock`, never in `cx.lock`; stamps keep warm builds from running
  either tool, offline too. `cx add --conan`/`--xmake`, `conan.profile`,
  `conan.remotes` and `conan.home` settings, and pinned Conan 2 and xmake
  releases (`tools.conan`, `tools.xmake`; a Conan 1 in PATH is skipped).
  ([Dependencies](docs/src/dependencies.md#conan))
- **One copy of a library across Conan, xmake and cx's sources.** After
  installing, cx compares the packages in `cx-conan.lock` (transitive ones
  included) and `cx-xmake.lock` with the rest of the build and warns about a
  library that comes from two sources, such as a registry `zlib` next to the
  one Conan installs for `openssl`. The fix it suggests: a Conan or xmake
  dependency with an exact version in the root's cx.toml (`zlib = { conan =
  "zlib/1.3.1" }`) now replaces every other package's declaration of that
  name, like a `git` or `path` override; their ranges must still contain the
  version, and it stays out of `cx.lock`.
  ([Dependencies](docs/src/dependencies.md#conan))
- **cx dependencies in plain CMake projects: `cx cmake-provider`.** A CMake
  project adds a cx.toml with `build = "cmake"`; `find_package()` of its
  dependencies is then answered by cx through a CMake dependency provider,
  with the same targets as a cx build, while other names fall through to
  CMake. `cx init --cmake-preset` writes a `cx` preset for
  `CMakePresets.json`, so IDEs work unchanged; editing cx.toml re-runs cx on
  the next configure.
  ([Importing an existing project](docs/src/importing.md#keeping-your-cmakeliststxt))
- **`[package.metadata]` and `[workspace.metadata]`.** Tables for other tools,
  never warned about; `cx metadata` reports them and `cx package` keeps them.
  `[package.metadata.cx]` holds cx's own opt-outs.
  ([Aliases and external commands](docs/src/extending.md#settings-for-tools-packagemetadata))
- **Unused dependencies and feature combinations.** `--unused-deps` (on `cx
  check`, `cx build` and `cx test`) warns about dependencies none of the
  package's files include; `--each-feature` and `--feature-powerset [--depth
  N]` build every feature set in `target/cx-features/` and report the failing
  ones as the flags that reproduce them.
  ([Formatting, linting and documentation](docs/src/dev-tools.md#unused-dependencies))
- **`cx expand`, `cx asm` and `cx debug`.** The preprocessed file and the
  assembly (one function's, demangled, optionally with source lines) with the
  build's exact flags, and the program `cx run` or a test program under GDB,
  LLDB or the Visual Studio debugger.
  ([Formatting, linting and documentation](docs/src/dev-tools.md#cx-expand-and-cx-asm))

- **Test cases: `[test] framework`.** With `framework = "gtest"`, `"catch2"`,
  `"doctest"` or `"cx"` (a two-option protocol for home-grown harnesses:
  `--cx-list`, then a case's name), each case of a test program becomes a
  ctest test named `<program>/<case>`. `cx test <filter>`, `--exact`,
  `--list`, `--timeout`, fail-fast, the summary and the `test-started`/
  `test-finished` messages then work per case, and `--test <program>` runs a
  program's cases. Cases are listed when ctest runs, never during the build;
  `[test.programs.<name>]` sets one program's framework. cx's own unit tests
  use the `cx` protocol. ([Test cases](docs/src/testing.md#test-cases))
- **Benchmark baselines: `cx bench --save-baseline` / `--baseline`.** For
  benches written with Google Benchmark, nanobench or Catch2 (guessed from the
  dependencies, or `[[bench]] harness`), cx reads the framework's own results,
  stores them in `target/bench/<baseline>/`, and prints a comparison table.
  `--threshold 3%` fails on a larger slowdown; a change within the reported
  spread counts as noise and never fails. `--message-format json` adds
  `bench-result` messages.
  ([Benchmark baselines](docs/src/testing.md#benchmark-baselines))

- **Shell completions: `cx completions <shell>`.** Prints a Tab-completion
  script for bash, zsh, fish or PowerShell, generated from the command table,
  so every command, subcommand, option and fixed value (`--color`,
  `--message-format`, `cx cache gc --kind`...) is in it. Project values
  (binaries, examples, tests, features, profiles, members, dependencies,
  `cx.lock`'s packages, aliases and `cx-*` commands) come from a hidden
  `cx __complete`, which only reads cx.toml and cx.lock. Release archives
  carry the scripts in `completions/`.
  ([Installation](docs/src/installation.md#shell-completions))
- **`cx build --timings`.** Writes a self-contained HTML report to
  `target/cx-timings/`: cx's phases, each package's compile time, a timeline,
  how many jobs were busy, and the slowest steps, from Ninja's log.
  `--timings=json` adds a `timing-info` message per package with
  `--message-format json`; `--timings=trace` compiles the package with
  Clang's `-ftime-trace` and lists the headers and templates that cost the
  most. ([Build output](docs/src/output.md#build-timings))
- **A GitHub Action: `AKJ7/cortex/setup-cx`.** Installs cx (checked against
  `cx-release.toml`, `SHA256SUMS` and optionally release keys), caches its
  downloads keyed on every `cx.lock` and trims the cache with `cx cache gc`,
  and annotates cx's and the compilers' diagnostics. A new book chapter covers
  it and the same setup for GitLab and Azure.
  ([Continuous integration](docs/src/ci.md))

- **`cx lock`, and lockfile merge conflicts.** `cx lock` resolves and writes
  `cx.lock` without building; `cx lock --check` fails if it's out of date. A
  `cx.lock` with conflict markers now stops every command with a pointer to
  `cx lock`, which reads both sides (and the base, with `diff3` markers),
  prefers every version either side pinned (the newer one first, so a merge
  never downgrades) and solves again. `cx lock --merge %O %A %B` is a git
  merge driver that merges lockfiles entry by entry.
  ([The lockfile](docs/src/lockfile.md#merge-conflicts))

- **Project templates: `cx new --template`.** Starts a package from a
  directory, a git repository (`?dir=` for a subdirectory, `--tag`/`--branch`/
  `--rev`, cached for `--offline`) or a name from the new `[templates]`
  configuration table. A template's `cx-template.toml` declares placeholders
  (with prompts and defaults; `--define KEY=VALUE` sets them) and files to
  exclude; `{{name}}`, `{{id}}`, `{{authors}}` and `{{year}}` are built in.
  Templates never run code.
  ([Getting started](docs/src/getting-started.md#project-templates))

- **Dependency policy: `[policy]` in cx.toml.** `cx audit` now also checks
  the dependencies against the root's allowed SPDX `licenses` (with `OR`,
  `AND`, `WITH` and `+` understood), packages without a license
  (`unlicensed = "deny" | "warn" | "allow"`), allowed `sources` (globs over
  cx.lock source ids) and `deny`ed packages (`openssl@<3`). Each violation
  shows its path from the root and the `[[policy.exception]]` to add if it's
  intended; dev- and build-dependencies are labeled (`dev = false` skips
  them). `cx audit --policy-only` skips the advisories, and without an
  advisory database only the policy is checked.
  ([Security](docs/src/security.md#dependency-policy))

- **Reproducible builds: `reproducible = true` in a profile.** Maps the
  project to `.` and cx's cache to `/cx` in compiled output, builds with
  `SOURCE_DATE_EPOCH` (the environment's, the last commit's, or 0), warns
  about `__DATE__`/`__TIME__` in the package, makes archives and build ids
  deterministic (MSVC: `/Brepro`, `/pathmap`), and writes
  `target/<profile>/cx-outputs.sha256`. `cx verify --rebuild` builds a copy
  at another path and lists every output that differs.
  ([Profiles](docs/src/profiles.md#reproducible-builds))

- **Target presets: `cx target list` and `cx target add`.** Write
  `[target.<triple>]` to `.cx/config.toml` for `wasm32-unknown-emscripten`
  (run with Node), `wasm32-wasip1` (wasmtime), `aarch64-linux-android` and
  `x86_64-linux-android` (`--api`; a built-in runner pushes programs with
  `adb` and passes their exit code through), and `aarch64-apple-ios[-sim]`,
  from the SDK found through `EMSDK`, `WASI_SDK_PATH`, `ANDROID_NDK_HOME` or
  `xcrun`. `[target.*]` gets `cmake-defines` for more `-D` values, and
  `cx run` finds `.js`/`.wasm` programs.
  ([Toolchains](docs/src/toolchains.md#target-presets-webassembly-android-and-ios))

- **Examples `22-test-cases-and-baselines` to `27-conan-xmake`:** test cases
  through the `cx` protocol and a bench baseline; a dependency policy with an
  exception and a reproducible release build; a `cx new --template`
  template; a CMake project fed by `cx cmake-provider`; `[package.metadata]`,
  feature-set checks, `cx expand` and `cx asm`; and Conan and xmake packages
  (needs the network). ([examples/README.md](examples/README.md))

### Changed

- **Subcommands have their own help.** `cx cache`, `config`, `fuzz`,
  `index`, `owner`, `self`, `tools` and `toolchain` list their subcommands
  in `--help`, and `cx cache gc --help` (or `cx help cache gc`) shows that
  subcommand's arguments and only the options it takes. An option given to
  the wrong subcommand (`cx cache info --max-age 1d`) or a missing argument
  (`cx config get`) is now an error from the parser. See
  [Commands](docs/src/reference/commands.md).

### Fixed

- `cx-registry <command> --help` and its argument errors named the program
  `cx` instead of `cx-registry`.
- `cx tools install`'s help, its unknown-tool error and its shell
  completions now list `conan` and `xmake`, which it already installed.
- Examples 06 and 16 follow cx's default style again, so `cx fmt --check`
  passes in them.

## [1.2.0] - 2026-12-06

### Added

- **Minimum cx version.** `package.cx-version = "1.2"` names the oldest cx
  that can build a package. An older cx stops with `` `app` needs cx 1.2 or
  newer (this is cx 1.1.0) `` before reading anything else, instead of
  warning about keys it doesn't know. Index entries carry it, and resolution
  avoids versions that need a newer cx like those that need a newer standard
  (`[resolver] incompatible-cx-versions = "fallback" | "deny" | "allow"`).
  `cx new` writes it; `cx publish` fills it in from the newest key the
  manifest uses, and `cx package` warns when it is too low.
  ([cx.toml](docs/src/reference/manifest.md#minimum-cx-version))
- **Code coverage: `cx test --coverage`.** Builds with the new built-in
  `coverage` profile (Clang's source-based coverage or GCC's `--coverage`),
  runs the tests, merges every program's results and prints a summary of the
  package's own code (`--include-deps` for everything). `--report html`,
  `lcov` or `cobertura` (`--output`), written by cx itself; `cx run
  --coverage` for programs tested by scripts. `llvm-profdata`, `llvm-cov` and
  `gcov` are found next to the compiler first, so they match it
  (`tools.llvm-cov` and friends choose others).
  ([Coverage and fuzzing](docs/src/testing.md#coverage))
- **Fuzz targets: `cx fuzz`.** Each file in `fuzz/` is a libFuzzer target
  (`[[fuzz]]` for others or `required-features`). `cx fuzz run NAME [--time
  SECS]` builds them with the new `fuzz` profile (Clang, ASan and UBSan,
  every package instrumented) and fuzzes, seeded from `fuzz/corpus/NAME/`;
  crashes go to `target/fuzz/artifacts/NAME/` with the `cx fuzz reproduce`
  command to replay them. `cx fuzz list`, `minimize`, and `run --all --time
  60` for CI. ([Coverage and fuzzing](docs/src/testing.md#fuzzing))
- **`cx sbom`:** a software bill of materials as CycloneDX 1.6 or SPDX 2.3
  JSON, from the resolution after the feature pass (`--target`,
  `--include-dev`, `--with-vulnerabilities`): versions, licenses, package
  URLs, checksums, commits and dependencies, with system packages marked as
  provided by the environment. Deterministic, with a timestamp only from
  `SOURCE_DATE_EPOCH`. Dependencies take a `license` key for plain CMake
  sources. ([Security](docs/src/security.md#software-bill-of-materials))
- **Precompiled headers and unity builds.** `[build] precompiled-headers =
  ["<vector>", "src/pch.hpp"]` precompiles headers for the package's own
  targets (programs and tests reuse the library's), and `unity = true` in
  `[build]` or a profile (with `unity-batch-size`) turns on CMake's unity
  builds, e.g. only for a CI profile. `cx check` works without the PCH
  being built. ([Build caches](docs/src/build-cache.md#precompiled-headers-and-unity-builds))
- **Single-file programs.** `cx run hello.cpp` builds and runs a C or C++
  file with a manifest embedded between `// /// cx` and `// ///` lines
  (dependencies, features, build settings), cached in `<cache>/scripts/`, with
  diagnostics pointing at the file. `#!/usr/bin/env -S cx run --script` makes
  it executable; `cx add/remove --script` edit the embedded manifest, and
  `cx update --script` writes `<file>.lock`. ([Single-file programs](docs/src/scripts.md))
- **`cx watch`** runs `cx check` (or any cx command, or several with `-x`)
  whenever the package's sources, headers or manifests change, cancelling a
  run that a change overtakes; `cx watch run` restarts the program.
  ([Formatting, linting and documentation](docs/src/dev-tools.md#cx-watch))
- **Examples `17-coverage-fuzzing` and `18-single-file`:** a Roman-numeral
  library with `cx test --coverage` and a libFuzzer target with seed inputs,
  and a word-counting script with its manifest inside and a path dependency.
  `08-profiles` gained precompiled headers and a unity-build `ci` profile, and
  `02-library` a `cx-version`. ([examples/README.md](examples/README.md))
- **API checks before publishing: `cx semver-check`.** Clang's AST of the
  public headers is compared with the newest older version in the registry:
  removed or changed functions, types, variables and enumerators, lost default
  arguments, and class layout (ABI, counted for shared libraries, which are
  also compared with `abidiff` when it is installed). `cx package` and `cx
  publish` refuse a version bump that's too small (`--no-semver-check` skips
  it). ([Publishing](docs/src/publishing.md#api-checks-cx-semver-check))
- **External commands and aliases.** `cx foo` runs a `cx-foo` program from
  `PATH`, `cx install`'s `bin` directory or `<CX_HOME>/bin` (never the
  current directory), with `CX`, `CX_HOME`, `CX_TERM_COLOR` and `CX_OFFLINE`
  set and its exit code passed through. `[alias]` in config.toml (`br =
  "build --release"`, or a list) shortens commands; aliases can't replace
  built-in commands or name other aliases. `cx --list` shows all of them,
  `cx help foo` runs `cx-foo --help`, and a mistyped command gets a "did you
  mean". ([Aliases and external commands](docs/src/extending.md))
- **Registry mirrors.** `[registries.<name>] mirror = "..."` (or
  `CX_REGISTRY_MIRROR`) downloads the index and archives from another URL,
  such as an Artifactory or a static copy, while `cx.lock` and the cache keep
  the registry's own URL. No fallback to the registry when the mirror is
  down, signatures and checksums are checked as always, and the mirror gets
  only its own `mirror-credential-provider` token.
  ([Registries](docs/src/registries.md#mirrors))
- **pkg-config dependencies.** `{ system = true, pkg-config = "gtk4", version
  = ">=4.10" }` finds a library through its `.pc` file, with the version range
  checked; `--target` uses the sysroot's `.pc` files. `cx install --lib` also
  writes `lib/pkgconfig/<name>.pc` (relative paths, `Requires` from the
  library's pkg-config dependencies), and `cx init --from` turns
  `pkg_check_modules(... IMPORTED_TARGET ...)` into such dependencies. cx
  finds `pkg-config` or `pkgconf` (`tools.pkg-config`) and never downloads it.
  ([Dependencies](docs/src/dependencies.md#pkg-config))
- **Patching dependencies: `[patch.<name>]`.** `files = ["fix.patch"]` applies
  unified diffs (from `git diff` or `diff -u`) to whatever version is
  resolved, exactly or with an offset but never with fuzz, in a patched copy
  under `<cache>/patched/`; `cx.lock` records each patch's SHA-256, so
  `--locked` notices an edited patch. `path` or `git` replace a dependency's
  source without making it one of yours. A patch that doesn't apply names the
  file, hunk and line. Only the root's `[patch]` counts, and `cx package`
  leaves it out. ([Dependencies](docs/src/dependencies.md#patching-a-dependency))
- **Package owners on `cx-registry`.** `cx-registry user add`, `team add` and
  `token add --user` give tokens to users; a user may then publish and yank
  only the packages they own, and the first publish makes them the owner.
  `cx owner list|add|remove <NAME> [OWNER]` (owners are users or
  `team:<name>`) works through `GET/PUT/DELETE /api/v1/packages/<name>/owners`,
  never removes the last owner, and `cx-registry owner` lets the administrator
  change anything. Every publish, yank and owner change goes to
  `.cx-registry/log.toml`. Tokens without a user work as before.
  ([Publishing](docs/src/publishing.md#package-owners))
- **Examples `19-mirror-and-patch`, `20-pkg-config` and
  `21-aliases-and-commands`:** a registry dependency read from a mirror
  directory and fixed with `[patch]`, zlib through pkg-config with the `.pc`
  file `cx install --lib` writes, and project aliases with a `cx-stats`
  external command. ([examples/README.md](examples/README.md))

### Changed

- **`cx version` prints the package's version**, like `uv version`
  (`mylib 1.2.0`; one line per member in a workspace; `--short` for the
  number only). cx's own version is `cx --version` / `-V`, or `cx self
  version`. See [Commands](docs/src/reference/commands.md#cx-version).

## [1.1.0] - 2026-11-29

### Added

- **Managed compilers.** `[toolchain] compiler = "clang@22"` (or
  `"clang@22.1.8"`, `"clang"`) makes cx download the official LLVM release
  into `<cache>/toolchains/` on first build, checked against its pinned
  SHA-256 before unpacking, and build with it: the same compiler on every
  machine. cx pins Clang 20.1.8, 21.1.8, 22.1.8 and 23.1.5 for Linux
  (x86-64, AArch64; glibc 2.35+), macOS (Apple silicon) and Windows (x64,
  Arm64), and unpacks only what a C/C++ toolchain uses. `"msvc"` finds
  Visual Studio with `vswhere`; `"system"` is the default. `CC`/`CXX` and the
  configuration files win as for `cc`/`cxx`; `--offline` and `--locked`
  never download one. `cx toolchain list/install/remove`, a `compiler` line
  in `cx tools list`, a `toolchains` kind in `cx cache`, and `cx fmt`/`cx
  lint` use the release's clang-format and clang-tidy.
  ([Managed compilers](docs/src/toolchains.md#managed-compilers))
- **.tar.xz archives** are read by cx itself (a streaming LZMA2 decoder that
  decodes multi-block files on several threads), and the downloads behind
  them are streamed to disk.
- **`cx why` and `cx tree --invert`.** `cx why zlib` prints the shortest path
  from the root to a package, one line per edge with the declaration that
  made it (`zlib = "^1.2", [dependencies] of png v1.6.43`); `cx why
  'fmt[color]'` also says which feature or declaration turned the feature on.
  A package that is only in cx.lock for other platforms says so.
  `cx tree --invert NAME` shows everything that depends on a package,
  `--depth N` limits either tree, and `-e features` shows which features each
  edge enables. ([Commands](docs/src/reference/commands.md#cx-why))
- **A better `cx test`.** `cx test parser` runs the tests whose name contains
  `parser` (`--exact`, `--test NAME`; inside a workspace member, by stem),
  `--list` prints them, and a final `Finished` line counts passed, failed and
  timed-out tests by name. It stops at the first failure unless
  `--no-fail-fast`. `--timeout SECS` (or `[test] timeout` in cx.toml),
  `--junit FILE`, and `test-started`/`test-finished` JSON messages.
  ([Commands](docs/src/reference/commands.md#cx-test))
- **Editors find the build's flags.** After every configure, cx links
  `compile_commands.json` into the project root (a copy on Windows), so
  clangd and other language servers resolve dependencies' headers without
  setup. It follows the last profile or `--target` built, and a file cx
  didn't write is left alone, with one warning. `build.compile-commands`
  (`CX_BUILD_COMPILE_COMMANDS`): `"root"` (default), `"none"` or a directory.
  `cx new` and `cx init` add `/compile_commands.json` to `.gitignore`.
  ([Editors](docs/src/dev-tools.md#editors))
- **Index entries can point at upstream releases** (for a seed index of
  existing libraries): `url` (instead of `dl`), `strip-prefix`, `options`
  (CMake options, under the dependent's own) and `[version.overlay]` (files
  laid over the sources, such as a `cx.toml`, each with its checksum). Zip
  archives work as well as `.tar.gz`. ([Upstream archives and overlays](docs/src/registries.md#upstream-archives-and-overlays))
- **`cx search`, `cx info` and `cx outdated`.** `cx search` finds packages
  by name and description and prints lines to paste into `cx.toml`;
  `cx info NAME[@REQ]` shows a package's versions, features and
  dependencies; `cx outdated` shows locked, compatible and latest versions of
  the registry dependencies without changing `cx.lock` (`--depth`, workspace
  members). All three take `--message-format json`.
  ([Commands](docs/src/reference/commands.md#cx-search))
- **Searchable registries:** index entries carry `description` and `license`;
  static registries get a `search.toml`, kept current by `cx publish --index`,
  `cx yank --index` and `cx-registry`, and written by the new
  `cx index search`; `cx-registry` answers `GET /api/v1/search`.
  ([Search](docs/src/registries.md#search))

### Changed

- **`cx test` stops at the first failed test program** (ctest's
  `--stop-on-failure`); `--no-fail-fast` runs them all as before.
  ([Commands](docs/src/reference/commands.md#cx-test))

### Fixed

- **`[toolchain]` and `[target.*]` in a workspace's root cx.toml** were
  ignored; they apply to every member now. ([Workspaces](docs/src/workspaces.md))
- **`cx config set build.artifact-keys`** works: the keys are given
  comma-separated or as a TOML list. `cx config get` and `unset` accept the
  key too. ([Configuration](docs/src/configuration.md))

## [1.0.0] - 2026-11-28

The first release.

### Added

- **`cx init --from`: import an existing build.** `--from CMakeLists.txt`
  and/or `--from vcpkg.json` draft the cx.toml: package, standard,
  `find_package`/FetchContent/CPM/vendored and vcpkg dependencies with their
  link targets (platform- and test-only ones in their sections), defines,
  flags and `[[bin]]`s. Nothing is evaluated; what can't be translated is
  printed and listed at the end of the cx.toml. `--dry-run` prints it instead.
  ([Importing an existing project](docs/src/importing.md))
- **Example `15-popular-libraries`:** fmt, spdlog and nlohmann/json from git
  (spdlog built against that fmt), Catch2 as a dev-dependency, Asio from vcpkg
  and Qt 6 from the system, the last two behind the features `net` and `gui`.
- **Example `16-migrate-cmake`:** a CMake project with a vendored CMake
  library, next to the cx.toml `cx init --from CMakeLists.txt` drafted from
  it; the end-to-end tests check that the importer still drafts it.
- **The cx Book works on phones.** A new style (`docs/theme/`): a readable text
  column, code blocks that scroll sideways instead of breaking lines, tables
  that scroll on their own, and below 768px a top bar whose buttons open the
  chapters and the search box as a drawer. Light and dark schemes follow the
  system.

- **`cx doc` works like `cargo doc`.** It documents the package and every cx
  package it depends on into `target/doc/<name>/`, linked to each other
  through Doxygen tag files, with `target/doc/index.html` listing them all.
  The public API (`include/`) by default; `--document-private-items` adds
  `src/`. `--no-deps`, `--features`, `--locked`; fresh packages are not
  generated again. ([Formatting, linting and documentation](docs/src/dev-tools.md#cx-doc))
- **Doxygen is a managed tool:** `tools.doxygen` / `CX_DOXYGEN`, downloaded
  (1.18.0) when it isn't in PATH on Linux x86-64, macOS and Windows x64, and
  by `cx tools install`. ([External tools](docs/src/external-tools.md))

- **Examples, as in Cargo:** `cx run --example` and `cx run --bin` without a
  name list what's available; `cx build --example <NAME>` (repeatable) builds
  just those examples. ([Commands](docs/src/reference/commands.md#cx-run))
- **`package.authors` as in uv:** `authors = [{ name = "...", email = "..." }]`,
  with a name, an email or both, checked when the manifest is read
  (`"Name <email>"` strings still work). `cx new`/`cx init` fill it in from git
  (`--author-from auto|git|none`), and `cx metadata` reports it. ([cx.toml](docs/src/reference/manifest.md#authors))

- **Examples of foreign dependencies:** `12-cmake-dependencies` (fmt and
  doctest from git), `13-vcpkg-dependencies` (fmt and zlib from vcpkg) and
  `14-configure-dependencies` (an Autotools project).
- **`examples/`**: eleven small cx projects, one feature each, from a
  single binary to workspaces, features, CMake interop, code generation,
  shared libraries, platform-specific dependencies and modules. The
  end-to-end tests build and run all of them. ([examples/README.md](examples/README.md))
- **Releases and `cx self update`.** Tagging `v<version>` builds cx and
  cx-registry for Linux (static, x86-64 and aarch64), macOS (Intel and Apple
  silicon) and Windows, and publishes them with `cx-release.toml` (checksums,
  signed once `CX_RELEASE_SIGNING_KEY` is set), `SHA256SUMS`, build
  provenance and install scripts (`install.sh`, `install.ps1`).
  `cx self update [VERSION]` replaces the running cx after checking the
  checksum, the signature and that the new cx runs; `cx self version` shows
  which cx this is. `cx index sign` also signs a single file. A static Linux
  cx finds the system's CA certificates where the distribution keeps them.
  ([Installation](docs/src/installation.md#updating-cx))
- **Dependencies with other build systems.** `{ vcpkg = true }` installs a
  vcpkg port (`vcpkg install` in manifest mode, once per set of ports and
  triplet) and finds it with `find_package()`. Git and path dependencies with
  a `configure` script (or `configure.ac`) or an `SConstruct` are built at
  build time and linked as `<name>::<name>`; `build-system`, `libs` and
  `include-dirs` say how. `cx add --vcpkg/--build-system/--lib`. New tools:
  `tools.python` and `tools.scons` (downloaded when missing), `tools.vcpkg`,
  `tools.make` and `tools.autoreconf` (found only). ([Dependencies](docs/src/dependencies.md#projects-built-with-configure-or-scons))

- **`cx cache info|gc|clean` and `cx clean --gc`.** cx records when it uses
  each cache entry (`<cache>/last-use.toml`); `gc` removes what wasn't used
  for `--max-age` (default 90 days) or beyond `--max-size`, keeping what the
  project's cx.lock needs. `cache.auto-gc` / `CX_CACHE_AUTO_GC` cleans up
  automatically, at most once a day. ([Build caches](docs/src/build-cache.md#cleaning-up-the-cache))
- **Compressed package archives.** `cx package` compresses with cx's own
  deterministic deflate encoder (about as small as `gzip -6`); archives stay
  reproducible. ([Publishing](docs/src/publishing.md))
- **`cx check`**: syntax-only compiles (`-fsyntax-only`, MSVC `/Zs`) with a
  build's exact flags, incremental through depfiles, with the same
  diagnostics and JSON output as `cx build`. ([Formatting, linting and docs](docs/src/dev-tools.md#cx-check))
- **Language-standard-aware resolution.** Index entries record each version's
  `language` and `standard`; versions that need a newer standard than the
  package uses are avoided (`[resolver] incompatible-standards = "fallback"`,
  the default), refused (`"deny"`) or ignored (`"allow"`); `max-standard`
  raises the limit. ([Dependencies](docs/src/dependencies.md#language-standards))
- **Build-dependencies.** `[build-dependencies]` are cx packages whose
  binaries `[[generate]]` commands run as `{bin:<package>/<binary>}`. They are
  locked like other dependencies, never linked, and built for the host when
  cross-compiling (`target/host/<profile>/`). `cx add --build`.
  ([Code generation and build scripts](docs/src/build-scripts.md#tools-from-packages-build-dependencies))
- **A shared artifact store.** `build.artifact-store` (a URL or directory)
  shares the artifact cache: missing compiled dependencies are downloaded
  after configuring, and with `build.artifact-store-write` new ones are
  uploaded. Entries carry SHA-256 checksums of their files and can be
  Ed25519-signed (`build.artifact-keys`, `build.artifact-signing-key`).
  ([Build caches](docs/src/build-cache.md#a-shared-artifact-store))

- **Public and private dependencies.** `public = true` on a dependency makes
  it part of a library's interface; others are linked privately, so users of
  the library don't get their headers. A dependency without `public` that the
  package's `include/` headers include stays public, with a warning to say
  so. `cx add --public` writes the key.
  ([Dependencies](docs/src/dependencies.md#public-and-private-dependencies))
- **Platform-specific dependencies.** `[target.'cfg(...)'.dependencies]`
  (and `.dev-dependencies`, or a triple instead of `cfg(...)`) with `unix`,
  `windows`, `target_os`, `target_arch`, `target_env`, `target_vendor`,
  `target_family`, `all`, `any` and `not`. They are chosen for the
  `--target` triple or the host; `cx.lock` covers every platform. Index
  entries carry them as `target = "cfg(...)"`. `cx add --platform` and
  `cx tree --target`.
  ([Dependencies](docs/src/dependencies.md#platform-specific-dependencies))
- **Credential providers.** `[registries.<name>] credential-provider` and
  `[registry] global-credential-providers`: `cx:token` (credentials.toml),
  `cx:keychain` (macOS keychain, Windows Credential Manager, Secret
  Service), `cx:token-from-stdout <COMMAND>`, or a helper program speaking a
  small stdin protocol. Providers run only when a request needs a token.
  `cx login`/`cx logout` use the registry's first provider.
  ([Configuration](docs/src/configuration.md#credential-providers))
- **`cx-registry`**, a small registry server installed next to `cx`:
  `init`, `serve` (static index files with ETags, plus the publish and yank
  API, with every upload checked against its `cx.toml` and index files signed
  again) and `token add|list|remove` (stored as SHA-256 hashes, with scopes
  and package globs). ([Publishing](docs/src/publishing.md#running-a-registry-cx-registry))
- A registry's `api` in `config.toml` may be relative to the index URL.

- **Managed external tools.** CMake, Ninja, clang-format and clang-tidy no
  longer have to be installed. cx uses the ones in `PATH`, and downloads a
  pinned release of any that's missing (or, for CMake, older than 3.25),
  checked by SHA-256, into `<cache>/tools/`. On Windows, Ninja isn't
  downloaded automatically. `tools.<name>` in config.toml (or `CX_CMAKE`,
  `CX_NINJA`, `CX_CLANG_FORMAT`, `CX_CLANG_TIDY`) picks `"auto"`,
  `"system"`, `"managed"` or a program. `tools.mirror` / `CX_TOOLS_MIRROR`
  downloads from a mirror. `cx tools list` shows what cx runs, and
  `cx tools install` downloads ahead of time.
  ([External tools](docs/src/external-tools.md))

- **cortex is a cx package.** The repository's `cx.toml` lets a built `cx`
  build and test itself (`cx build`, `cx test`). The CMake build is unchanged
  and stays the way to bootstrap cx. Both builds use the same pinned
  dependencies (through `cmake/deps/`) and read the version from `cx.toml`.
  ([Installation](docs/src/installation.md#building-cx-with-cx))
- CI builds cortex with the `cx` it just built, on Linux and macOS.
- **Agent skills** in `skills/` teach Claude Code to use cx: project setup,
  dependencies, migrating from CMake, publishing, CI and troubleshooting.
  ([skills/README.md](skills/README.md))
- The README lists cx's features.
- **Toolchains and cross-compilation.** `[toolchain]` (`cc`, `cxx`,
  `min-version`) and `[target.<triple>]` (`cmake-toolchain-file`, `sysroot`,
  `runner`, `cc`, `cxx`), in `cx.toml` or the configuration files. Use
  `--target <triple>` on `build`, `run`, `test`, `bench`, `lint`, `metadata`
  and `clean`; output goes to `target/<triple>/<profile>/`, and `run`/`test`
  go through the runner. `CC`/`CXX` win over both.
  ([Toolchains](docs/src/toolchains.md))
- **Compiler caches.** `build.compiler-cache` (`auto` by default: sccache or
  ccache when installed) sets the compiler launcher. `CX_COMPILER_CACHE`
  overrides it. ([Build caches](docs/src/build-cache.md))
- **An artifact cache for dependencies** (opt-in, with `build.artifact-cache`
  or `CX_ARTIFACT_CACHE=1`). Compiled registry and git cx packages are stored
  once, keyed by a SHA-256 of their sources, features, compiler and flags, and
  imported instead of rebuilt.
- **`cx install` and `cx uninstall`.** Install a package's binaries into
  `~/.local` (or `--root`, `CX_INSTALL_ROOT`) from the current directory,
  `--path`, `--git` or the registry (`NAME@REQ`). `--lib` also installs the
  library, its headers, its bundled cx dependencies and a CMake package
  config, so plain CMake projects can `find_package()` a cx library.
  ([Installing and CMake export](docs/src/installing.md))
- **Code generation.** `[[generate]]` runs commands at build time, with
  `inputs` and `outputs`. Generated sources join the library, and generated
  headers are on the include path. A `build.cmake` next to `cx.toml` is
  included after the package's targets, with documented `CX_*` variables.
  Registry entries mark such packages with `build-script = true`, and cx
  points them out once. ([Code generation](docs/src/build-scripts.md))
- **C++20 modules.** `.cppm`/`.ixx` files in `src/` are module units of the
  library, which dependents can `import`. `import-std = true` turns on
  `import std;` where CMake supports it. ([C++20 modules](docs/src/modules.md))


- A test can span several files: each `tests/<name>/main.cpp` directory is one
  test program, built from every source in it. Subdirectories without a
  `main.*` still only hold helpers. ([Package layout](docs/src/package-layout.md))

- **Signed registry indexes.** List a registry's trusted Ed25519 keys with
  `[registries.<name>] index = "..."` and `keys = ["ed25519:..."]`. Every index
  file then needs a valid `<file>.sig`; a missing or bad signature is an error.
  Signatures are checked before anything is parsed, cached copies included.
  The index's `config.toml` can list additional keys for key rotation.
  ([Security](docs/src/security.md))
- `cx index keygen`, `cx index sign` and `cx index pubkey` to sign a static
  registry, and `--sign-key` on `cx publish` and `cx yank` to re-sign what
  they change.
- `cx audit` checks `cx.lock` against an advisory database: a git repository or
  directory of TOML advisories, set with `--db`, `audit.database` or
  `CX_AUDIT_DB`. It exits non-zero on vulnerabilities, and on informational
  advisories with `--deny warnings`.
- `cx verify` downloads every locked registry archive again, without the cache,
  and checks it against `cx.lock` and the index. It also checks that locked git
  commits exist and locked tags haven't moved.
- `cx vendor [--dir DIR]` copies the sources of every locked registry and git
  dependency into a directory. With `[source] vendor = "vendor"` (or
  `CX_VENDOR`), builds use only those sources: no network, no cache and no
  registry configuration, and `cx.lock` stays the same. Edited vendored files
  are detected. ([Vendoring](docs/src/vendoring.md))
- `"dep?/feature"` feature items enable a dependency's feature only if the
  dependency is enabled anyway. ([Features](docs/src/features.md))
- `"dep/KEY=VALUE"` feature items set CMake options of plain CMake
  dependencies. Two features setting different values for the same key are an
  error.
- `cx fmt [--check]` (clang-format), `cx lint [--fix]` (clang-tidy, in
  parallel, after a build) and `cx doc [--open]` (Doxygen with the
  doxygen-awesome-css theme). Each uses the project's `.clang-format`,
  `.clang-tidy` or `Doxyfile` when there is one.
  ([Formatting, linting and docs](docs/src/dev-tools.md))
- `--message-format json` on `build`, `run`, `test`, `bench`, `tree` and
  `generate` writes one JSON object per line to stdout: `resolved`,
  `compiler-message`, `artifact`, `build-finished` and `generated`, each with
  `"format_version": 1`. ([Build output and JSON](docs/src/output.md))
- `cx metadata` prints the resolved packages, their targets, and the build and
  `compile_commands.json` paths as one JSON document, for IDEs.
- Configuration keys `source.vendor`, `audit.database` and
  `registries.<name>.keys`, and environment variables `CX_VENDOR` and
  `CX_AUDIT_DB`.
- New dependency: Monocypher 4.0.2, for Ed25519, pinned by SHA-256.


- **Configuration files.** `~/.config/cx/config.toml` for personal defaults and
  `.cx/config.toml` for a project, with keys `registries.<name>`,
  `net.offline`, `net.retries`, `build.jobs` and `term.color`. The order of
  precedence is flags, then environment variables, then the project file, then
  the user file. ([Configuration](docs/src/configuration.md))
- `cx config get/set/unset/list`; `list` shows where each value comes from.
- `cx login` and `cx logout` store registry tokens in
  `~/.config/cx/credentials.toml` (mode `0600`, refused if other users can read
  it). `CX_TOKEN` and `CX_TOKEN_<NAME>` also work. Tokens are only sent to the
  registry's own host, and never printed.
- Failed HTTP requests (connection errors, 5xx, 429) are retried `net.retries`
  times (default 2).
- **Profiles.** `[profile.<name>]` with `inherits`, `opt-level`, `debug`,
  `lto`, `sanitizers`, `defines`, `flags` and `link-flags`, selected with
  `--profile`. Each profile builds into `target/<profile>/`. Sanitizers and LTO
  apply to every package. ([Profiles](docs/src/profiles.md))
- **More targets.** Binaries in `src/bin/`, examples in `examples/` and
  benchmarks in `benches/`. `[[bin]]`, `[[example]]` and `[[bench]]` with
  `required-features`, and `package.default-run`.
  ([Package layout](docs/src/package-layout.md))
- `cx run --bin` and `--example`, `cx build --examples/--benches/--all-targets`,
  and `cx bench`.
- `[lib] kind = "shared"` or `"both"`. Every compiled library gets a generated
  `<name>/export.hpp` with an `<ID>_EXPORT` macro, and binaries find the shared
  library next to themselves.
- **Publishing.** `cx package` builds a reproducible archive and checks that it
  builds. `cx publish` publishes into a static index directory (`--index`) or
  through a registry's HTTP API (`api` in the index's `config.toml`).
  `cx yank [--undo]` hides a version from new resolutions.
  `package.include` and `package.exclude` adjust the packaged files.
  ([Publishing](docs/src/publishing.md))
- **Workspaces.** `[workspace]` with `members`, `exclude` and
  `[workspace.dependencies]` (used as `name = { workspace = true }`), and
  virtual workspaces. Members share one `cx.lock` and one `target/`. `-p` and
  `--workspace` choose members. ([Workspaces](docs/src/workspaces.md))
- **Windows and MSVC support** (new, so far only tested in CI): a
  `CreateProcessW` process layer, Windows paths for the cache and
  configuration, and Schannel for TLS. Visual Studio's multi-config generators
  are supported.
- A CI workflow: Linux with GCC and Clang, macOS, and Windows with MSVC.


- `cx new`, `cx init`, `cx build`, `cx run`, `cx test`, `cx clean`, `cx add`,
  `cx remove`, `cx update`, `cx tree` and `cx generate`.
- `cx.toml` with `[package]`, `[dependencies]`, `[dev-dependencies]`,
  `[features]` and `[build]`; the package layout is found by convention.
- Registry, git, path and system dependencies. Git and path dependencies can
  be cx packages or plain CMake projects.
- Version solving with PubGrub, with readable failure reports, and `cx.lock`
  v2 with commits and checksums.
- Registries over HTTPS, HTTP or a local directory, with an on-disk cache,
  conditional requests, parallel downloads, checksum verification and
  `--offline`.
- Cargo-style features, including optional dependencies and dependency
  features. Builds get `CX_FEATURE_<PACKAGE>_<FEATURE>` definitions.
- Colored, Cargo-style status output, controlled with `--color`, `NO_COLOR` and
  `CLICOLOR_FORCE`.

### Changed

- **Git dependencies are fetched shallowly.** cx fetches only the commit the
  tag, branch or default branch points at (`--depth 1`), then a locked commit
  by itself if the branch has moved on: adding nlohmann/json at a tag takes
  about 3 s and 10 MB instead of 90 s and 350 MB. Short revs still fetch
  everything. Caches made by older versions keep working.
  ([Dependencies](docs/src/dependencies.md#git))
- **cx no longer needs `tar`.** Registry packages, artifact-store entries,
  `cx package`'s verification, uploads to `cx-registry`, `cx self update` and
  the downloaded tools are unpacked by cx's own .tar.gz reader (ustar, pax and
  GNU archives). It refuses entries and symbolic links that would point outside
  the destination, and `cx-registry` caps how large an upload may unpack.
  ([Installation](docs/src/installation.md))
- **cx is licensed under the Apache License 2.0** instead of GPL-3.0
  (`LICENSE`, `package.license = "Apache-2.0"`).
- **The cx Book is built with Doxygen instead of mdBook.** The `Doxyfile` at
  the root builds it with `cx doc` (`target/doc/cx/`), the CMake `docs`
  target (`build/docs/html/`) or `doxygen Doxyfile`; CI uses the CMake
  target with the Doxygen release cx pins. The chapter order moved from
  `SUMMARY.md` to `@subpage` lines in `introduction.md`, and broken links
  now fail the build.
- **`cx doc` writes `target/doc/<package>/index.html`** (before: `target/doc/index.html`
  for a single package, which is now the list of documented packages).
- The artifact cache's key no longer changes when CMake configures again
  (`CMAKE_CXX_STANDARD_LIBRARY` is only set on the first configure), so
  reconfiguring no longer misses the cache. The key now also covers the
  compiler's target and library architecture.
- **A library's dependencies are private by default** (see above). Code that
  used the headers of a dependency's dependency without declaring it must now
  declare it, or the dependency must say `public = true`.

- `cx test` runs the `ctest` next to the `cmake` cx uses, not the one in
  `PATH`.
- CMake 4.4 and newer get `-Wno-unused-cli` instead of the deprecated
  `--no-warn-unused-cli`, which made them warn on every configure.
- The version is written only in `cx.toml`. The CMake build reads it from
  there and fails if `[build] defines` passes a different `CX_VERSION`.
  `src/cx/version.hpp` is a plain header now, not generated by
  `configure_file`.
- The unit tests are built with the same warning flags as the rest of cx.
- Changing the compiler or toolchain file now starts the build directory's
  CMake cache over. Before, CMake reset it on its own and lost the other
  configure settings.
- Public include directories in the generated CMake are wrapped in
  `$<BUILD_INTERFACE:...>`, so exported targets are relocatable.


- On a terminal, builds show a progress bar instead of the build tool's raw
  output. Diagnostics still appear as they arrive, and warnings are summarized
  per package at the end. Output is unchanged with `--verbose`, with
  `--quiet`, when stderr isn't a terminal, or with `TERM=dumb`.
- `--locked` now fails with a clear message when a locked package would come
  from a different source (dependency confusion), instead of only reporting
  that `cx.lock` needs to change.


- With several binaries, `cx run` needs `--bin` or `package.default-run`, and
  says so.
- Registries can be configured in the configuration files as well as with
  `CX_REGISTRY` / `CX_REGISTRY_<NAME>`. The environment variables still win.
- Every compiled library now gets a generated export header. Static libraries
  define `<ID>_STATIC_DEFINE`.

### Fixed

- **Tests, examples and benches of a shared library on Windows** find its
  `.dll`: `cx test` puts `target/<profile>/` first in the tests' `PATH`, and
  examples and benches get a copy of the DLL in their directory. Before, they
  couldn't start, and Windows waited on an error dialog, so `cx test` hung. cx now also starts
  programs with Windows' error dialogs off, so a missing DLL or a crash fails
  right away. ([Package layout](docs/src/package-layout.md))
- **C++20 modules with a compiler CMake can't scan** (AppleClang, or Clang
  without `clang-scan-deps`) now fail at configure with a message saying
  what to install, instead of with CMake's error or `...-NOTFOUND: not found`
  in the middle of the build. ([C++20 modules](docs/src/modules.md))
- **`--message-format json` paths on Windows:** `compiler-message` `file`
  values from MSVC use `/` like every other path cx reports, instead of
  MSVC's `\`. ([Build output and JSON](docs/src/output.md))
- **`cx new` no longer takes git's guessed identity as the author.** Without
  `user.name`/`user.email` (or `GIT_AUTHOR_NAME`/`GIT_AUTHOR_EMAIL`), git
  makes one up from the login and host name (`runner@Mac-1234.local` on
  macOS); `--author-from auto` now leaves `authors` out and `git` fails.
  ([Getting started](docs/src/getting-started.md))
- **macOS build:** `process_posix.cpp` calls `sigemptyset` and friends
  unqualified (macOS defines them as macros), and creates pipes without
  `pipe2()`, which macOS lacks: `pipe()` plus `FD_CLOEXEC`, under a lock shared
  with spawning so no child inherits a half-made pipe. The deprecation of
  `posix_spawn_file_actions_addchdir_np` in macOS 26 no longer warns.
- **MSVC build:** headers and sources include every standard header they use
  (`version_set.hpp` used `std::optional` without `<optional>`, which only
  GCC's and Clang's libraries happened to provide).
- **MSVC build:** file times go through `fs::unix_seconds`, because MSVC's
  `file_clock` has `to_utc()` but no `to_sys()` (`cx cache` and `cx clean --gc`
  didn't compile on Windows). The `to_utc()` path is only compiled where the
  library has `utc_clock`, which libc++ (macOS) doesn't.
- **The Linux Clang CI job** builds with `clang-20` from Ubuntu's archive.
  With Clang 18, the runner's default, libstdc++ declares no `std::expected`,
  and nothing compiled. Configuring with such a compiler now stops with an
  error that says which compilers work. Building cx needs Clang 19 or newer
  (Clang 18 only with libc++).

[Unreleased]: https://github.com/AKJ7/cortex/compare/v1.8.0...HEAD
[1.8.0]: https://github.com/AKJ7/cortex/compare/v1.7.0...v1.8.0
[1.7.0]: https://github.com/AKJ7/cortex/compare/v1.6.0...v1.7.0
[1.6.0]: https://github.com/AKJ7/cortex/compare/v1.5.0...v1.6.0
[1.5.0]: https://github.com/AKJ7/cortex/compare/v1.4.0...v1.5.0
[1.4.0]: https://github.com/AKJ7/cortex/compare/v1.3.0...v1.4.0
[1.3.0]: https://github.com/AKJ7/cortex/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/AKJ7/cortex/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/AKJ7/cortex/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/AKJ7/cortex/releases/tag/v1.0.0

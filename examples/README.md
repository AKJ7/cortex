# cx examples

Small, complete cx projects, one feature each. Each `cx.toml` starts with the
commands to try (18 is a single file and 24 a template: their commands are at
the top of `top-words.cpp` and `cx-template.toml`). 01–11, 14, 16–26 and 28–44 build
offline: their dependencies are path dependencies inside their own directory,
come from the system, or (19, 33, 36, 38) from a registry mirror
kept in the example; 41–44 start a server on your machine. 12,
13, 15 and 27 fetch real libraries, so their first build needs the network.

```sh
cd examples/01-hello
cx run
```

| Example | What it shows |
| --- | --- |
| [01-hello](01-hello) | The smallest package: one binary, `cx run`, passing arguments |
| [02-library](02-library) | A library with `include/`, tests (`cx test`), an example (`cx run --example`) and a benchmark (`cx bench`); `cx-version`, and `cx watch`, `cx sbom` and `cx semver-check` to try |
| [03-c-project](03-c-project) | A C package (`language = "c"`): library, binary and tests |
| [04-workspace](04-workspace) | A virtual workspace with two members, `[workspace.dependencies]` and `-p` |
| [05-features](05-features) | `[features]`, a default feature, an optional dependency (`dep:`), `--features` and `--no-default-features` |
| [06-cmake-interop](06-cmake-interop) | A plain CMake project as a dependency (`targets`, `options`, a feature that sets a CMake option) and a system dependency (`Threads`) |
| [07-codegen](07-codegen) | `[[generate]]` with a tool built from a `[build-dependencies]` package |
| [08-profiles](08-profiles) | `[build]` defines and precompiled headers, `[profile.release]` LTO, a sanitizer profile, a custom profile and a unity-build profile (`ci`) |
| [09-shared-library](09-shared-library) | `[lib] kind = "shared"` with the generated export header |
| [10-platform-deps](10-platform-deps) | `[target.'cfg(unix)'.dependencies]` and `cfg(windows)`, and `cx tree --target` |
| [11-modules](11-modules) | C++20 modules (`.cppm`), imported by the binary, and `cx check`, `cx expand` and `cx asm` with them. Needs Ninja |
| [12-cmake-dependencies](12-cmake-dependencies) | Plain CMake projects from git: fmt as a dependency and doctest as a dev-dependency, with `targets` and `options`. Needs the network |
| [13-vcpkg-dependencies](13-vcpkg-dependencies) | vcpkg ports (fmt, zlib), installed by cx through vcpkg and found with `find_package`. Needs vcpkg and the network |
| [14-configure-dependencies](14-configure-dependencies) | An Autotools project (`configure.ac`, `Makefile.am`) built with `autoreconf`, `configure` and `make`. Needs Autoconf, Automake and make |
| [15-popular-libraries](15-popular-libraries) | fmt, spdlog (sharing that fmt) and nlohmann/json from git, Catch2 as a dev-dependency, and optional Asio (vcpkg, feature `net`) and Qt 6 (installed, feature `gui`). Needs the network |
| [16-migrate-cmake](16-migrate-cmake) | A CMake project moved to cx: its `CMakeLists.txt` (with a vendored CMake library) next to the `cx.toml` that `cx init --from CMakeLists.txt` drafted from it. Both builds work |
| [17-coverage-fuzzing](17-coverage-fuzzing) | `cx test --coverage` (a summary, or HTML, lcov or Cobertura reports) and a libFuzzer target in `fuzz/` with seed inputs (`cx fuzz run`, Clang only) |
| [18-single-file](18-single-file) | A single-file program: `cx run top-words.cpp`, its manifest in a comment block, a path dependency next to it, and a `#!` line |
| [19-mirror-and-patch](19-mirror-and-patch) | A registry dependency downloaded from a mirror (`[registries.demo] mirror` in `.cx/config.toml`, a static index in `mirror/`), with its bug fixed by `[patch.textstats] files` |
| [20-pkg-config](20-pkg-config) | zlib found through pkg-config (`pkg-config = "zlib"` with a version range), and the `.pc` file `cx install --lib` writes. Needs pkg-config and zlib |
| [21-aliases-and-commands](21-aliases-and-commands) | `[alias]` in `.cx/config.toml`, an external command (`tools/cx-stats`, run as `cx stats`), `cx --list` and `cx version` |
| [22-test-cases-and-baselines](22-test-cases-and-baselines) | `[test] framework = "cx"`: each case of a test program is a test of its own (`cx test --list`, filters); a bench with `harness = "nanobench"` and `cx bench --save-baseline`/`--baseline --threshold` |
| [23-policy-and-reproducible](23-policy-and-reproducible) | `[policy]` (licenses, sources, `deny`, an exception for a GPL dev-dependency) checked by `cx audit --policy-only`, and `reproducible = true` with `cx verify --rebuild` |
| [24-project-template](24-project-template) | A template for `cx new --template`: `cx-template.toml` with placeholders, `{{name}}`/`{{id}}` in file names and contents, a CI file whose `${{ ... }}` stays |
| [25-cmake-provider](25-cmake-provider) | A CMake project that keeps its `CMakeLists.txt`: `build = "cmake"`, `cmake --preset cx`, and `find_package()` answered by `cx cmake-provider` |
| [26-inspection-and-metadata](26-inspection-and-metadata) | `[package.metadata]`, `--unused-deps`, `--each-feature`/`--feature-powerset` with `skip-feature-sets`, `cx expand`, `cx asm`, `cx build --timings` and `cx debug` |
| [27-conan-xmake](27-conan-xmake) | zlib from Conan and xxhash from xmake-repo (`xrepo`), pinned in `cx-conan.lock` and `cx-xmake.lock`. Needs the network |
| [28-import-std](28-import-std) | `import std;` in a module library and its program, with the standard library module built once by cx and shared through its cache, and the developer tools that work with it. Needs Clang 18+/GCC 15+ and Ninja |
| [29-ninja-backend](29-ninja-backend) | `build.backend = "auto"`: a library, a program, a test and a feature built by Ninja without CMake's configure step (`cx build -v` says which backend builds) |
| [30-firmware](30-firmware) | A Cortex-M3 program with a board support package (path dependency) that ships `memory.x` and the start-up code: `freestanding`, `linker-script = "{pkg:...}"`, `binary-formats`, `cx target add thumbv7m-none-eabi` and QEMU |
| [31-static-musl](31-static-musl) | A C program linked statically against musl for `--target x86_64-linux-musl` (static by default; `static = false`), with `musl-gcc` |
| [32-lints](32-lints) | `[workspace.lints]` (a level, lints by name, `[workspace.lints.gcc]` flags) used with `[lints] workspace = true`, a member with its own `pedantic` `[lints]` and `deny-warnings`, and `cx build --deny-warnings` |
| [33-upgrade-and-resolver](33-upgrade-and-resolver) | `[resolver.overrides]` settling a conflict, `[resolver.constraints]` ruling out a buggy transitive release, `cx update --precise`, `cx update --exclude-newer` (resolving as of a date) and `cx upgrade` (`--dry-run`, `--incompatible`), with a registry kept in the example as in 19 |
| [34-build-script](34-build-script) | A build script in C++ (`build.cpp` with `<cx/build.h>`): a source generated from a data file, a header with the target and features, a feature and an environment variable it reads, `rerun-if-changed`, and `cx why --define` naming the script. Both backends |
| [35-resources-and-dist](35-resources-and-dist) | `[[resource]]` files found with the generated `resource_dir()` (one only for a test), `cx why --define`/`--source`, and `cx dist`: a release archive with the program and its files, `SHA256SUMS`, a manifest and `install.sh` |
| [36-scoped-packages](36-scoped-packages) | `"acme/text"` from a registry next to an unrelated package `text`, a feature of a scoped dependency (`"acme/text/title"`), and an optional scoped path dependency (`dep:acme/frame`) |
| [37-windows-programs](37-windows-programs) | One program for Linux, macOS and Windows with a source file per platform, its `.exe` built with MinGW-w64 (`--target x86_64-w64-mingw32`, no `cc`/`cxx` needed) and run through Wine (`runner`), and how to choose MSVC or clang-cl on Windows |
| [38-fetch-offline](38-fetch-offline) | `cx fetch`, then `cx run --offline`: a dependency only Windows builds is fetched too, `--target` leaves it out, and a `Dockerfile` keeps the downloads in a layer of their own |
| [39-c-and-cpp](39-c-and-cpp) | A C++17 program and a C++23 library with old C code in it: `c-standard`, `interface-standard`, `c-flags` and `cxx-flags` in the package and in a profile, and `cx why --flag`/`--source` to see which source gets what |
| [40-readable-errors](40-readable-errors) | What cx says about mistakes in `cx.toml`: the line, `help:` and `fix:`, for a version, missing quotes, `[bin]`, two sources and a mistyped feature (`mistakes/`), and `NO_GRAPHICS=1` |
| [41-library-index](41-library-index) | An index of upstream libraries: `cx index init`, `import` (from a vcpkg port), `check`, `bump` to upstream's next release and `site`, and a program that uses the library |
| [42-team-registry](42-team-registry) | `cx-registry` with a user's token, a quota and package owners, a workspace published to it with `cx publish --workspace` (a member with `publish = false` stays out), and `cx x` running the published program |
| [43-index-drafts](43-index-drafts) | What `cx index import` finds in the sources when a port says little: targets, a CMake minimum that is too old, a license to confirm, and missing dependencies (`--with-dependencies`); `cx index check --link-all`, and a program that lists two libraries of which one uses the other |
| [44-index-overlays](44-index-overlays) | Libraries without a CMake project: `cx index overlay` (`--header-only`, `--sources`), a forgotten source file that `cx index check` finds, `--jobs`, `--resume` and `--isolated`, and a `cx index bump` to a release with a new source file |

- **Where things go:** each example gets its own `target/` and `cx.lock`
  when you build it. The repository ignores both.
- **Tested:** `tests/e2e.sh` builds and runs every example that works
  offline (14 only where Autotools is installed; 17's coverage and fuzzing
  only where gcov or Clang's libFuzzer is; 20 only where pkg-config finds zlib;
  21's external command not on Windows; 28 where the compiler can build the
  `std` module; 29 with the Ninja backend where Ninja is installed; 30 for the
  host, and on QEMU only by hand; 31's musl build only where `musl-gcc` is; 34
  with both backends; 37's `.exe` only where MinGW-w64 is, and never through
  Wine; 38 without its `Dockerfile`; 41–44 on free ports, 44 without `--isolated`), so they stay in step with cx. For 16 it also checks that `cx init --from` still drafts its `cx.toml`, and for 24 it creates a package from the template. 12, 13, 15 and 27 can't be part of an offline test.
- **More:** [The cx Book](../docs/src/introduction.md) documents every key used here;
  [the manifest reference](../docs/src/reference/manifest.md) lists them all.

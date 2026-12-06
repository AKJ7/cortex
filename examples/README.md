# cx examples

Small, complete cx projects, one feature each. Each `cx.toml` starts with the
commands to try (18 is a single file: its commands are at its top). 01–11,
14 and 16–21 build offline: their dependencies are path
dependencies inside their own directory, come from the system, or (19) from a
registry mirror kept in the example. 12, 13 and 15 fetch real libraries, so
their first build needs the network.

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
| [11-modules](11-modules) | C++20 modules (`.cppm`), imported by the binary. Needs Ninja |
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

- **Where things go:** each example gets its own `target/` and `cx.lock`
  when you build it. The repository ignores both.
- **Tested:** `tests/e2e.sh` builds and runs every example that works
  offline (14 only where Autotools is installed; 17's coverage and fuzzing
  only where gcov or Clang's libFuzzer is; 20 only where pkg-config finds zlib;
  21's external command not on Windows), so they stay in step with cx. For 16 it also checks that `cx init --from` still drafts its `cx.toml`. 12, 13 and 15 can't be part of an offline test.
- **More:** [The cx Book](../docs/src/introduction.md) documents every key used here;
  [the manifest reference](../docs/src/reference/manifest.md) lists them all.

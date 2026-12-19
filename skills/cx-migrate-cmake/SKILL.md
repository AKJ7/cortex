---
name: cx-migrate-cmake
description: Convert an existing CMake (or Make/Meson-style) C/C++ project into a cx package with a cx.toml, mapping its targets, sources, include directories, compile options, find_package and FetchContent/ExternalProject dependencies, tests and generated code onto cx's conventions. Use this whenever the user wants to "move to cx", "add a cx.toml", replace a CMakeLists.txt with cx, make a library consumable by cx, or keep a CMake build working alongside cx, even if they only paste a CMakeLists.txt and ask how it would look in cx.
---

# Migrating a CMake project to cx

The goal is a `cx.toml` (plus, at most, a few moved files) that builds the same
targets. cx generates its own CMake, so the migration is mostly *translation*:
read what the CMakeLists.txt does, then express it with cx's conventions and
keys. Keep the old CMake build until the cx build matches; the two can live
side by side, because cx writes only to `target/`.

## Step 0: let cx draft it

`cx init --from` reads a CMakeLists.txt (following `add_subdirectory`) and a
vcpkg.json, and drafts the cx.toml: package, standard, `find_package` /
FetchContent / CPM / vendored dependencies with their link targets, defines,
flags, `[[bin]]`s, platform and test-only dependencies. It evaluates nothing;
what it can't translate it prints and lists at the end of the cx.toml with
file and line.

```sh
cx init --from CMakeLists.txt --from vcpkg.json --dry-run   # look first; writes nothing
cx init --from CMakeLists.txt --from vcpkg.json             # never replaces an existing cx.toml
```

Start from that draft, then use the steps below for its notes: sources
outside `src/`/`tests/`, several libraries, `configure_file`, custom
commands, conditions, and `# TODO` lines for vcpkg ports whose
`find_package` name and targets cx doesn't know.

## Step 1: inventory the CMake project

Read every CMakeLists.txt (and included `.cmake` files) and write down:

- **Targets:** each `add_library` / `add_executable`, with its sources,
  `STATIC`/`SHARED`/`INTERFACE`, and the public include directories.
- **Settings:** `target_compile_definitions`, `target_compile_options`,
  `target_link_options`, `CMAKE_CXX_STANDARD` / `cxx_std_*`, warnings (they
  become `[lints]`: a `level` and portable names such as `shadow = "warn"`,
  with `-Werror` as `deny-warnings`; not `[build] flags`).
- **Dependencies:** `find_package(...)` (with components), `FetchContent` /
  `ExternalProject` / `add_subdirectory(third_party/...)`, plain
  `target_link_libraries(... m pthread)`.
- **Tests:** `add_test`, the test framework (Catch2, GoogleTest, doctest).
- **Generated code:** `configure_file`, `add_custom_command`, protobuf, Qt
  moc, version headers.
- **Options:** `option(...)` toggles that change what's built.

## Step 2: map it onto cx

| CMake | cx |
| --- | --- |
| one library + public headers | `include/<name>/` headers, sources anywhere in `src/` |
| `add_executable(name main.cpp)` | `src/main.cpp` (named after the package) or `src/bin/<name>.cpp` / `src/bin/<name>/main.cpp` |
| executable with sources elsewhere | `[[bin]] name = "x"  path = "tools/x/main.cpp"` (a `main.*` takes its whole directory) |
| `add_library(... SHARED)` | `[lib] kind = "shared"`; mark exports with the generated `<name>/export.hpp` macro |
| `INTERFACE` (header-only) | just `include/`, no library sources |
| `CMAKE_CXX_STANDARD 20` | `[package] standard = 20` |
| `target_compile_definitions` | `[build] defines = [...]` |
| `target_compile_options` | `[build] flags = [...]` (GCC/Clang flags break MSVC; use profiles for build-type-specific ones) |
| `target_link_libraries(x m)` | `[build] link-libraries = ["m"]` |
| extra include dirs | `[build] include-dirs = ["third_party/x"]` |
| `find_package(ZLIB 1.2 REQUIRED)` | `cx add ZLIB --system --version 1.2` |
| `find_package(Boost COMPONENTS fs)` | `cx add boost --system --package Boost --component fs --target Boost::fs` |
| `pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk4>=4.10)` | `cx add gtk4 --pkg-config gtk4 --version ">=4.10"` (`cx init --from` does this; drop `find_package(PkgConfig)`) |
| FetchContent of a git repo | `cx add <name> --git <url> --tag <tag>` (or the registry, if it's there) |
| `add_subdirectory(third_party/x)` | `cx add x --path third_party/x` (`--option KEY=VALUE` for its `set(... CACHE)` options) |
| `option(WITH_FOO ...)` | a feature: `[features] foo = [...]`; code checks `CX_FEATURE_<PKG>_FOO` |
| Debug/Release flag tweaks | `[profile.release]` / custom profiles with `inherits` |
| `configure_file` / `add_custom_command` | `[[generate]]` with `command`, `inputs`, `outputs`; a `build.cpp` build script for checks (`check_include_file`, `check_symbol_exists`) and generated config headers; `build.cmake` as a last resort |
| `add_test(NAME t COMMAND t)` | one file per test in `tests/`, or `tests/<suite>/main.cpp` for a multi-file suite |
| test framework from FetchContent | a `--dev` dependency |

Several libraries in one CMake project usually become a **workspace**: one
directory (and cx.toml) per library, a root `cx.toml` with
`[workspace] members = [...]`, and path dependencies between members.

## Step 3: move files, then write cx.toml

1. `cx init --from CMakeLists.txt` in the project root (step 0), or plain
   `cx init` (it never overwrites files; delete the sample `src/main.cpp` it
   may add if you don't want it).
2. Move public headers under `include/<name>/` if they aren't already, and fix
   `#include` paths (`#include <name/header.hpp>`). This is the one change
   users of the library notice, so mention it.
3. Fill in `cx.toml` from the table, adding dependencies with `cx add` so
   they resolve and lock immediately.
4. `cx build`, then `cx test`. Compare the produced targets with the old
   build (`cx metadata` lists cx's targets and sources).

## Step 4: decide about the old build

- **Keep CMake for good, take cx's dependencies:** a cx.toml with
  `build = "cmake"` and only `[dependencies]`; `cx init --cmake-preset`
  writes it with a `cx` preset, then `cmake --preset cx` (or
  `-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=$(cx cmake-provider)`). Its
  `find_package(fmt)` is answered by cx (`fmt::fmt`); other names use CMake's
  own search. `cx build` refuses such a package; IDEs open it as a CMake
  project.
- **Keep both** while others still use CMake: leave the CMakeLists.txt in
  place. cx ignores it for a cx package (it uses cx.toml), and CMake users
  are unaffected.
- **Let plain CMake projects consume the cx version:** `cx install --lib`
  installs the library with `<name>Config.cmake`, so they can
  `find_package(<name> CONFIG)` and link `<name>::<name>`; Meson, autotools and
  Makefile users get `lib/pkgconfig/<name>.pc`.
- **Drop CMake** once nothing needs it.

## Things that don't translate directly

- Per-source compile flags and complex generator expressions: use a
  `build.cmake` (it gets `CX_LIB_TARGET` and can call any target_* command
  on it). Use only the documented `CX_*` variables.
- Several unrelated libraries in one package: split into workspace members.
- Platform-specific sources: guard code with `#ifdef _WIN32` etc.
  Platform-specific dependencies go in `[target.'cfg(windows)'.dependencies]`
  (`cx init --from` does this for `if(WIN32)` and the like); cx has no
  per-platform build settings.
- Install rules and packaging: `cx install` / `cx package` replace them.

Tell the user what you changed (moved headers, new feature names replacing
`option()`s) and what you couldn't map, rather than silently dropping it.

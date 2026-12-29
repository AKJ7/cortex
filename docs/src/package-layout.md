# Package layout {#package-layout}

cx finds your sources by convention, so `cx.toml` doesn't list files:

```
cx.toml
include/<name>/...        public headers (makes the package usable as a library)
src/main.cpp              the binary named after the package
src/bin/<name>.cpp        one more binary per file
src/bin/<name>/main.cpp   one binary per directory, built from every source in it
src/**.cpp                everything else: library sources
src/**.cppm, src/**.ixx   C++20 module interface units of the library (see C++20 modules)
src/**.cu, src/**.hip     CUDA and HIP sources, wherever C++ sources may be (see GPU code)
examples/<name>.cpp       examples (also examples/<name>/main.cpp)
benches/<name>.cpp        benchmarks (also benches/<name>/main.cpp)
fuzz/<name>.cpp           libFuzzer targets (also fuzz/<name>/main.cpp); fuzz/corpus/ holds their inputs
tests/*.cpp               one test program per file
tests/<name>/main.cpp     one test program per directory, built from every source in it
```

- **Binaries and the library:**
  - A `src/main.{c,cpp,cc,cxx}` directly in `src/` is a binary named after
    the package. Each file in `src/bin/`, and each directory in `src/bin/`
    with a `main.cpp`, is another binary.
  - Everything else in `src/`, searched recursively, plus `include/`, forms
    the package's **library**.
  - When there is a library, the binaries, examples, benchmarks and tests all
    link it.
- **Header-only libraries:** a package with `include/` but no library sources
  is header-only.
- **GPU sources:** `.cu` (CUDA) and `.hip` (HIP) files count like `.cpp`
  files, and are compiled by the GPU toolkit; see [GPU code](gpu.md).
- **Examples and benchmarks:** each top-level file in `examples/` or
  `benches/` is one program, and so is each subdirectory with a `main.cpp`.
  Other subdirectories can hold shared helpers. They are only built when you
  ask (`cx build --examples` or `--example <NAME>`, `cx run --example <NAME>`, `cx bench`), and they can
  use `[dev-dependencies]`.
- **Tests:** each top-level file in `tests/` is its own test program, and so
  is each subdirectory with a `main.cpp` (for a test suite spread over several
  files). Other subdirectories of `tests/` can hold shared helpers.
- **Fuzz targets:** each top-level file in `fuzz/` (and each subdirectory
  with a `main.cpp`, except `fuzz/corpus/`) is a libFuzzer target. They only
  exist in builds with the `fuzz` profile; see
  [Coverage and fuzzing](testing.md#fuzzing).
- **Include paths:** `include/` is public, so dependents see it. `src/` is
  private, so your own sources and tests can include internal headers.
- **Languages:** C and C++ files can be mixed in one package; see
  [Languages and standards](#languages-and-standards).
- **Names:** binary, example and benchmark names follow the rules for package
  names. Two targets of the same kind with the same name are an error.

`[[generate]]` entries, a build script (`build.c` or `build.cpp` next to
`cx.toml`) and a `build.cmake` add generated code and settings; see
[Code generation and build scripts](build-scripts.md).

## Languages and standards

A package can hold C and C++ sources. `language` and `standard` describe the
package; the C sources of a C++ package have their own keys:

```toml
[package]
name = "codec"
standard = 23            # the C++ sources
c-standard = 11          # the C sources; default: the compiler's
interface-standard = 17  # what the headers in include/ need

[build]
flags = ["-ffast-math"]           # every source
c-flags = ["-Wstrict-prototypes"] # C sources
cxx-flags = ["-fno-rtti"]         # C++ sources
```

- **`c-flags` and `cxx-flags`** work like `flags`, for one language. Profiles
  take them too ([Profiles](profiles.md#settings)). Flags that must not reach
  the other language's compiler (`-fno-rtti`, `-Wstrict-prototypes`) belong
  there.
- **`interface-standard`** is for libraries that use a newer standard inside
  than their public headers need. The library compiles with `standard`, and
  packages that use it only have to provide `interface-standard`. Its index
  entry records it, so that
  [resolution](dependencies.md#language-standards) offers the library to
  packages with an older standard, and `cx semver-check` compiles the headers
  with it. It can't be newer than `standard`, nor differ from it in packages
  with C++20 modules or `import-std`: importers read a module with the
  standard it was compiled with.
- **Pure C packages** set `language = "c"` and `standard`; `c-standard` is only
  for C++ packages.

`cx why --source src/rle.c` lists the standard and flags one source gets, and
which key sets each.
[`examples/39-c-and-cpp`](https://github.com/AKJ7/cortex/tree/master/examples/39-c-and-cpp)
is a C++17 program with a C++23 library that contains older C code.

## Targets the conventions can't express

`[[bin]]`, `[[example]]`, `[[bench]]` and `[[fuzz]]` in `cx.toml` add targets from other
places, or set options on the ones cx found:

```toml
[[bin]]
name = "mytool"
path = "tools/mytool/main.cpp"   # a main.* brings the rest of its directory along
required-features = ["cli"]

[[bin]]
name = "small"                   # found in src/bin/small.cpp; only adds the requirement
required-features = ["cli"]
```

A target with `required-features` is skipped, with a note, unless all of them
are enabled (for example with `--features cli`).

## Running binaries

`cx run` runs the package's only binary. With several, pick one with
`--bin <name>`, or set a default:

```toml
[package]
name = "tools"
default-run = "mytool"
```

## Resources

Files a program reads at run time (shaders, fonts, config templates,
translation catalogs, test fixtures) are `[[resource]]` entries:

```toml
[[resource]]
files = ["assets/**"]          # globs, relative to the package root
to = "assets"                  # relative to the program's directory (default ".")

[[resource]]
files = ["config/default.toml"]
targets = ["bin:editor"]       # only next to this program (default: every program of the package)
```

- **Where a file goes:** to `to`, followed by its path below the glob's
  directory (the part before the first wildcard). `assets/**` with
  `to = "assets"` puts `assets/fonts/mono.ttf` at `assets/fonts/mono.ttf`;
  `config/default.toml` with the default `to` puts it at `default.toml`. A
  path without wildcards must exist; a glob may match nothing (files that a
  later step creates).
- **`targets`:** `bin:<name>`, `example:<name>`, `bench:<name>` or
  `test:<name>`, as `cx build` names the programs. Without it, every program
  of the package (binaries, examples, benches and tests) gets the files.
  Two entries that put different files at one place for the same program are
  an error.
- **`cx build`** copies the files next to the programs: `target/<profile>/`
  for binaries, `examples/` and `benches/` below it, and the build tree for
  tests. A changed file is copied again on the next build without relinking
  anything; only files that differ are copied.
- **Dependencies' resources** go into a directory named after the dependency
  next to the root's programs (`target/debug/icu-data/...`), so a library can
  ship its data files. A workspace member's go next to the programs of the
  members that use it.
- **`cx install`** installs the resources of the installed binaries into
  `<prefix>/share/<package>/` (a dependency's into `share/<dependency>/`), and
  [`cx dist`](distributing.md) puts that `share/` next to the programs at the
  archive's top.
- **`cx package`** always packs the resource files, even when
  `package.exclude` matches them, and warns about a glob that matches
  nothing.

Programs find the files through a generated header,
`<name>/resources.hpp` (`resources.h` in a C package), which every package
with resources gets:

```cpp
#include <mygame/resources.hpp>

std::ifstream in{mygame::resource_dir() / "assets" / "levels.txt"};
```

`resource_dir()` returns, in order: `$<ID>_RESOURCE_DIR` when it's set (for
`my-game`: `MY_GAME_RESOURCE_DIR`, for packagers who move the data);
`<program dir>/../share/<package>` after `cx install`;
`<program dir>/share/<package>` in a `cx dist` archive; and otherwise the
program's directory in a build (a dependency's own directory below it). Every
place is relative to the running program, so builds and installs move freely.
In C, `size_t mygame_resource_dir(char* out, size_t size)` writes the
directory into `out` and returns its length (0 if the program's directory
can't be found or `out` is too small).

Both build backends copy them the same way: the Ninja backend writes one copy
step per file, which never relinks a program.

## Shared libraries

The library is static by default. `[lib] kind` changes that for the root
package:

```toml
[lib]
kind = "shared"   # "static" (default), "shared", or "both"
```

- **Exports:** symbols of a shared library are hidden unless marked. cx
  generates `<name>/export.hpp` (`export.h` for C) for every compiled
  library, with an `<ID>_EXPORT` macro (for `my-lib`: `MY_LIB_EXPORT`).
  Mark the public API with it; in a static build the macro is empty.

  ```cpp
  #include <mylib/export.hpp>
  MYLIB_EXPORT int add(int a, int b);
  ```

- **Where it goes:** `target/<profile>/libmylib.so` (`.dylib` on macOS, a
  `.dll` and its import library on Windows). Binaries find it next to
  themselves (`$ORIGIN` / `@loader_path`), so `target/<profile>/` can be
  moved. Windows has no RPATH: every program gets a copy of the `.dll` files
  it links (shared members, and imported libraries such as vcpkg's) next to
  it after linking, and `cx test` puts `target/<profile>/` first in the
  tests' `PATH` (tests stay in the build tree).
- **`both`:** builds the static and the shared library. The package's own
  binaries use the shared one.
- **Dependencies** are always built as static libraries.

## Build output

| Path | Contents |
| --- | --- |
| `target/<profile>/` | binaries and the library (`target/debug/`, `target/release/`, or a [custom profile](profiles.md)) |
| `target/<profile>/examples/`, `target/<profile>/benches/` | examples and benchmarks |
| `target/<profile>/cx-ninja/` | the build tree cx writes itself (the default [build backend](toolchains.md#build-backends)) |
| `target/<profile>/build/` | the CMake build tree (the CMake backend) |
| `target/cx/CMakeLists.txt` | the CMake project cx generates; don't edit it |

`cx generate` writes the generated project and prints its path. You can point
an IDE at it. `compile_commands.json` is in the build tree, and cx links it
into the project root for editors (see [Editors](dev-tools.md#editors)).

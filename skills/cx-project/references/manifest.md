# cx.toml reference

Every section and key cx understands. cx warns about unknown keys and fails on
keys with the wrong type, so a typo shows up as `warning: unused manifest key`.

## Contents

- [package](#package)
- [dependencies and dev-dependencies](#dependencies)
- [features](#features)
- [build](#build)
- [lib, bin, example, bench](#targets)
- [profile](#profiles)
- [toolchain and target](#toolchains)
- [generate, build.cpp and build.cmake](#generated-code)
- [resource](#resources)
- [workspace](#workspaces)

## package

```toml
[package]
name = "hello"            # required: letters, digits, - and _, starting with a letter
version = "0.1.0"         # semver; default 0.1.0
language = "c++"          # "c" or "c++"; default "c++"
standard = 23             # C++: 98 11 14 17 20 23 26 (default 23). C: 90 99 11 17 23 (default 17)
interface-standard = 17   # what the public headers need, when older than `standard` (not with modules or import-std)
c-standard = 11           # the C sources of a C++ package
description = "..."       # required by `cx publish`
license = "MIT"           # required by `cx publish`
usage = "AGENTS.md"       # usage notes for coding agents (`cx info --usage`); default: README's ## Usage
authors = [{ name = "Ada Lovelace", email = "ada@example.com" }]  # as in uv; name and/or email
default-run = "tool"      # the binary `cx run` runs when there are several
import-std = false        # `import std;` (C++23; cx builds the module, see the modules notes below)
include = ["data/**"]     # extra files for `cx package`
exclude = ["tests/big/**"] # files `cx package` leaves out
publish = true            # false: `cx publish` never publishes it (cx 1.6)
```

`standard` also accepts strings like `"c++20"` or `"c17"`.

## dependencies

`[dependencies]` are linked into the library and binaries; `[dev-dependencies]`
only into tests, examples and benches (and can't be optional).

```toml
[dependencies]
fmt    = "^11"                                                   # registry
spdlog = { version = "^1.14", registry = "internal" }            # another registry
json   = { git = "https://github.com/nlohmann/json", tag = "v3.11.3", targets = ["nlohmann_json::nlohmann_json"] }
mylib  = { path = "../mylib" }                                   # relative to this cx.toml
zlib   = { system = "ZLIB", version = "1.2" }                    # find_package(ZLIB 1.2)
boost  = { system = true, package = "Boost", components = ["filesystem"] }
plain  = { path = "third_party/plain", options = ["PLAIN_TESTS=OFF"] }
opt    = { version = "^2", optional = true, features = ["x"], default-features = false }
shared = { workspace = true, features = ["extra"] }              # from [workspace.dependencies]
```

| Key | Applies to | Meaning |
| --- | --- | --- |
| `version` | registry | requirement, Cargo syntax: `"1.2"` = `"^1.2"` = `>=1.2.0, <2.0.0`; also `~`, `=`, `>=`, `*` |
| `registry` | registry | a registry other than the default |
| `git`, `tag` / `branch` / `rev` | git | at most one ref; default is the remote's default branch |
| `path` | path | directory relative to this cx.toml |
| `version` | git, path | the exact version a *plain CMake* source provides (not allowed for cx packages) |
| `system`, `package`, `version`, `components` | system | `find_package()` name (`true` = the dependency name), minimum version, components |
| `targets` | all | CMake targets to link; default guess: `<name>::<name>`, then `<name>` |
| `options` | plain CMake | `KEY=VALUE` cache variables set before `add_subdirectory` |
| `optional` | all but dev | only included when a feature enables it |
| `features`, `default-features` | registry, git, path | features of the dependency |
| `links` | all | the native library it provides (`"z"`), when its own cx.toml has no `[lib] links`; two providers of one are an error (cx 1.6) |
| `workspace` | members | `true`: the declaration from `[workspace.dependencies]` |

A git or path dependency with a `cx.toml` is a cx package (its dependencies are
resolved too, and the dependency name must match its package name). One with
only a `CMakeLists.txt` is added with `add_subdirectory`.

## features

```toml
[features]
default = ["std"]          # on unless --no-default-features
std = []
json = ["dep:json"]        # an optional dependency ("json" alone works too)
pretty = ["fmt/color"]     # a feature of a dependency (turns an optional fmt on)
serde = ["fmt?/serde"]     # only if fmt is enabled anyway
fast = ["plain/PLAIN_FAST=ON"]  # a CMake option of a plain CMake dependency
```

Code sees `CX_FEATURE_<PACKAGE>_<FEATURE>=1` (upper case, `-`/`+` → `_`).
`cx.lock` covers all features, so `--features` never changes it.

## build

```toml
[build]
defines = ["MY_FLAG=1"]
flags = ["-ffast-math"]              # compiler flags, C and C++ (careful: not portable to MSVC)
c-flags = ["-Wstrict-prototypes"]    # C sources only
cxx-flags = ["-fno-rtti"]            # C++ sources only
link-flags = ["-Wl,--as-needed"]
link-libraries = ["m", "pthread"]
include-dirs = ["third_party"]       # relative to the package
warnings = true                      # -Wall -Wextra -Wpedantic (/W4 on MSVC), this package only

[build.cuda]                         # .cu sources
architectures = ["80", "90"]         # root only; also "native", "all", "all-major"; default: the compiler's
standard = 20                        # default: package.standard, at most 20
separable-compilation = false        # relocatable device code
compiler = "nvcc"                    # or "clang" (root only)
required-features = ["cuda"]         # build the .cu files only with these features

[build.hip]                          # .hip sources: architectures (gfx names), standard, required-features
architectures = ["gfx90a"]

[build.sycl]                         # SYCL code: -fsycl on the package's targets (needs icpx or a SYCL clang++)
targets = ["spir64"]                 # -fsycl-targets; root only
required-features = ["sycl"]
```

## targets

```toml
[lib]
kind = "static"            # "static" (default), "shared" or "both"

[[bin]]                    # also [[example]] and [[bench]]
name = "tool"
path = "tools/tool.cpp"    # optional for targets found by convention
required-features = ["cli"]
```

A `[[bin]]` without `path` adds settings to a binary found in `src/bin/`.
Duplicate names are an error.

```toml
[[bench]]
name = "parse"
harness = "google-benchmark"   # or "nanobench", "catch2", "none"; default: guessed from dependencies

[test]
timeout = 120              # seconds per test (a program, or a case)
framework = "gtest"        # "gtest", "catch2", "doctest", "cx" or "none" (default): each case is a test

[test.programs.smoke]      # one program's own framework (not [[test]]: it would clash with [test])
framework = "none"
```

## profiles

```toml
[profile.release]          # changes a built-in profile
lto = true

[profile.asan]
inherits = "debug"         # required for custom profiles
sanitizers = ["address", "undefined"]   # also "thread", "memory", "leak"
opt-level = 1              # 0..3, "s", "z"
debug = true               # debug info
defines = ["ASAN=1"]
flags = []                 # also c-flags, cxx-flags
link-flags = []
```

`opt-level`, `debug`, `defines`, `flags`, `c-flags`, `cxx-flags`, `link-flags` apply to your own
package; `sanitizers` and `lto` to every package. Output: `target/<profile>/`.

## toolchains

```toml
[toolchain]                # also allowed in .cx/config.toml, which wins per field
cc = "clang-19"
cxx = "clang++-19"
min-version = "18"

[target.aarch64-linux-gnu]
cmake-toolchain-file = "cmake/aarch64.cmake"
sysroot = "/opt/sysroots/aarch64"
runner = "qemu-aarch64 -L /opt/sysroots/aarch64"   # used by cx run, cx test, cx bench
cxx = "aarch64-linux-gnu-g++"
cmake-defines = { CMAKE_SYSTEM_PROCESSOR = "aarch64" }   # more -D values (strings, numbers, booleans)
```

`CC`/`CXX` in the environment win. `--target <triple>` builds into
`target/<triple>/<profile>/`.

## generated code

```toml
[[generate]]
command = ["protoc", "--cpp_out={out}", "proto/api.proto"]  # {out}, {root}; runs in the package dir
inputs = ["proto/*.proto"]          # globs; changes re-run it
outputs = ["api.pb.h", "api.pb.cc"] # relative to {out}; .c/.cc/.cpp become library sources
```

Outputs go to `target/cx/gen/<package>/`, which is on the include path.

A build script `build.cpp` (or `build.c`) next to cx.toml is compiled with the
host compiler and run before the build, in a clean environment (`CX_OUT_DIR`,
`CX_PACKAGE_NAME`, `CX_PROFILE`, `CX_TARGET_OS`/`ARCH`/`ENV`/`FAMILY`,
`CX_CC`/`CX_CXX`, `CX_FEATURE_<NAME>`, `PATH`). It reports through
`<cx/build.h>`, which writes the TOML result file (`CX_RESULT_FILE`):

```cpp
#include <cx/build.h>
#include <string>
int main() {
    cx_write_out("gen/version.cpp", "int build_number() { return 42; }\n"); // only if changed
    cx_add_out_source("gen/version.cpp");        // sources: inside the package or CX_OUT_DIR
    cx_add_out_include_dir("");                   // passed on to users
    if (cx_feature("zlib")) { cx_pkg_config("zlib"); cx_add_define("HAVE_ZLIB=1"); }
    if (std::string{cx_target_os()} == "linux") cx_link_library("rt");
    cx_rerun_if_changed("version.txt");           // else: any package file reruns it
    cx_rerun_if_env_changed("MYLIB_ROOT");        // cx passes this variable through
}
```

It can't add dependencies or arbitrary flags, and links only the standard
library. Both backends build its result.

A `build.cmake` next to cx.toml is included after the package's targets with
`CX_PACKAGE_NAME`, `CX_PACKAGE_DIR`, `CX_LIB_TARGET`, `CX_GEN_DIR`,
`CX_FEATURES` and `CX_FEATURE_<NAME>`; use only those. It needs the CMake
backend.

## resources

```toml
[[resource]]
files = ["assets/**"]     # globs relative to the package; a path without wildcards must exist
to = "assets"             # below the program's directory; default "."
targets = ["bin:editor"]  # bin:/example:/bench:/test:<name>; default: every program of the package
```

A file lands at `to` + its path below the glob's directory (`assets/**` →
below `assets/`). `cx build` copies them next to the programs (tests: in the
build tree), a dependency's below `<dependency>/`; `cx install` into
`<prefix>/share/<package>/`. `<package>/resources.hpp` (`.h` in C) has
`<id>::resource_dir()` (C: `<id>_resource_dir(char*, size_t)`), which checks
`<ID>_RESOURCE_DIR`, then the install and `cx dist` layouts, then the program's
directory. Not with the Ninja backend; never artifact-cached.

## Modules

`.cppm`, `.ixx`, `.mpp`, `.cxxm`, `.c++m` in `src/` are module units of the
library (C++20+, Ninja generator). `import-std = true` (C++23+) works with any
CMake ≥ 3.28: cx builds the `std` module itself, with Clang 18+ (libc++),
Clang 19+ or GCC 15+ (libstdc++ 15+), or MSVC 19.35+, and caches Clang's and GCC's in
`<cache>/std-modules/`. `cx new <name> --modules` starts such a project.

## Build backends

`[build] backend` (or `CX_BUILD_BACKEND`) is `"auto"` by default: cx writes the
Ninja build itself into `target/<profile>/cx-ninja/` (no CMake configure step)
and uses CMake only for packages with `build.cmake`, `cx install --lib`, CUDA
`separable-compilation`, fuzzing without Clang, and MSVC with sanitizers other
than ASan or coverage. System, pkg-config, vcpkg, Conan, xmake, plain CMake,
configure and SCons dependencies, toolchain files and presets, and CUDA/HIP
toolkits are still found by CMake, in a small project under
`cx-ninja/cmake-deps/`. `"cmake"` always builds with CMake
(`target/<profile>/build/`); `"ninja"` fails naming what it can't build.
`[build] module-scan = "p1689"` (or `CX_MODULE_SCAN`) makes the Ninja backend
scan modules with the compilers (`clang-scan-deps`, GCC 14+, MSVC) instead of
reading `import` lines.

## Firmware

```toml
[package]
freestanding = true                    # usable by freestanding builds

[target.'cfg(target_os = "none")'.build]
freestanding = true                    # -ffreestanding, no exceptions/RTTI, -nostartfiles
linker-script = "memory.x"             # or "{pkg:<dependency>}/memory.x"
binary-formats = ["elf", "bin", "hex"]

[target.x86_64-linux-musl]
static = true                          # the default for musl targets
```

`cx target add thumbv7m-none-eabi` (also thumbv6m/v7em(hf)/v8m.main(hf),
riscv32imac/riscv64gc-unknown-none-elf, xtensa-esp32-none-elf) writes the cross
compilers, CPU flags and a QEMU runner. `cx new blinky --template
embedded-cortex-m` starts a Cortex-M program.

## workspaces

```toml
[workspace]
members = ["core", "cli", "plugins/*"]   # globs: * one level, ** any
exclude = ["plugins/experimental"]

[workspace.dependencies]
fmt = "^11.1"                 # can't be optional here
```

A root without `[package]` is a virtual workspace (only `[workspace]`,
`[profile.*]`, `[toolchain]`, `[target.*]`). Profiles count only at the root.

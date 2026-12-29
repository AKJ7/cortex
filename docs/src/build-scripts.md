# Code generation and build scripts {#build-scripts}

Many projects generate code or decide something while they build: protobuf
stubs, parsers, embedded resources, version headers, a probe for a system
library. cx supports this in three ways:

- **Generators** (`[[generate]]`): a fixed command per set of files, for the
  common cases.
- **A build script in C or C++** (`build.c`, `build.cpp`): a program cx
  compiles and runs before building the package, which reports sources,
  defines and libraries back. Works with both build backends.
- **`build.cmake`:** CMake code, for what needs CMake itself (`find_package`
  of a complex SDK). It ties the package to the CMake backend.

## Generators

```toml
[[generate]]
command = ["protoc", "--cpp_out={out}", "proto/api.proto"]
inputs = ["proto/api.proto"]
outputs = ["api.pb.h", "api.pb.cc"]

[[generate]]
command = ["tools/embed.sh", "assets/logo.png", "{out}/logo.hpp"]
inputs = ["assets/**", "tools/embed.sh"]
outputs = ["logo.hpp"]
```

| Key | Meaning |
| --- | --- |
| `command` | the program and its arguments. `{out}` is the output directory, `{root}` the package directory. It runs in the package directory, never through a shell |
| `inputs` | files it reads, as globs relative to the package. When one changes, the generator runs again; otherwise it doesn't |
| `outputs` | files it writes, relative to `{out}` |

- **Where outputs go:** `target/cx/gen/<package>/`, which is added to the
  include path. A library's generated headers are part of its public
  interface, so dependents see them too.
- **Generated sources:** `.c`, `.cc`, `.cpp` and `.cxx` outputs become sources
  of the package's library. A package can consist of nothing but generated
  code.
- **The tool:** a program looked up in `PATH`, or a file of the package
  (`tools/embed.sh`). A tool that isn't there fails when CMake configures,
  naming the generator and the tool. Windows can't run a script as a program:
  for a package that builds there too, name the interpreter
  (`["python", "tools/embed.py", ...]`) or use a build-dependency's program.
- **Packaging:** `cx package` includes the generator inputs and a tool file
  of the package.

### Tools from packages: build-dependencies

A generator can run a binary built from a cx package instead of one in
`PATH`, so the tool's version is pinned in `cx.lock` like everything else:

```toml
[build-dependencies]
embedder = "^1.2"                              # a cx package with a binary

[[generate]]
command = ["{bin:embedder/embed}", "assets/logo.png", "{out}/logo.hpp"]
inputs = ["assets/logo.png"]
outputs = ["logo.hpp"]
```

- **`{bin:<package>/<binary>}`** names one of the build-dependency's binaries
  (`src/main.*` is the binary named after the package). It can appear in any
  argument. The binary is built before the generator runs, never as part of
  the default build, and never linked into anything.
- **Resolution:** build-dependencies are solved together with the other
  dependencies (one version per package) and recorded in `cx.lock`. A package
  that is both a library you link and a tool is declared once, in
  `[dependencies]`. Index entries mark them `build = true`.
- **Cross-compiling:** with `--target`, the tools are built for the host
  first, in `target/host/<profile>/`, with the host compiler, and the target
  build runs those.
- `cx add NAME --build` adds one, and `cx tree` lists them under
  `[build-dependencies]`. They can't be optional, public or system packages.

## build.c and build.cpp

A `build.c`, `build.cc`, `build.cpp` or `build.cxx` next to `cx.toml` is the
package's build script. Before the build, cx compiles it for the build machine
(with the host compiler, also with `--target`), runs it in the package
directory, and reads what it reports. Nothing in it is CMake, so the
[Ninja backend](toolchains.md#build-backends) builds such packages too.

```cpp
// build.cpp
#include <cx/build.h>
#include <string>

int main() {
    // A source and a header written into CX_OUT_DIR.
    std::string version = "int build_number() { return 42; }
";
    cx_write_out("gen/version.cpp", version.c_str());
    cx_add_out_source("gen/version.cpp");
    cx_write_out("include/mylib_config.h", "#define MYLIB_HAS_SIMD 1
");
    cx_add_out_include_dir("include");

    // Decided per target and feature.
    if (std::string{cx_target_os()} == "linux") {
        cx_link_library("rt");
    }
    if (cx_feature("compression")) {
        cx_pkg_config("zlib");
        cx_add_define("MYLIB_COMPRESSION=1");
    }
    cx_rerun_if_changed("version.txt");
    return 0;
}
```

### What the script gets

It runs with an environment of its own: these variables, `PATH` and the locale
(`LANG`, `LC_*`), and nothing else of cx's environment.

| Variable | Value |
| --- | --- |
| `CX_OUT_DIR` | a directory for its files, kept between runs: `target/<profile>/cx-build-scripts/<package>/out/` |
| `CX_RESULT_FILE` | where it writes its result (below) |
| `CX_MANIFEST_DIR` | the package directory (also the working directory) |
| `CX_PACKAGE_NAME`, `CX_PACKAGE_VERSION` | the package's name and version |
| `CX_PROFILE` | the profile, e.g. `debug` |
| `CX_TARGET` | the `--target` triple (not set for the host) |
| `CX_TARGET_OS`, `CX_TARGET_ARCH`, `CX_TARGET_ENV`, `CX_TARGET_FAMILY`, `CX_TARGET_VENDOR` | the target's `cfg` values, as in [platform-specific dependencies](dependencies.md) |
| `CX_CC`, `CX_CXX` | the compilers the package is built with (for the target) |
| `CX_FEATURES` | the package's enabled features, comma-separated |
| `CX_FEATURE_<NAME>` | `1` for each enabled feature (upper case, `-` and `+` become `_`) |
| `HOME`, `TMPDIR` (Windows: `USERPROFILE`, `TMP`, `TEMP`) | empty directories of its own, emptied before each run |

A variable the script names in `rerun-if-env-changed` is passed to it too,
from cx's environment: when a run names one it wasn't given, cx runs it again
at once with it.

### The result file

The script writes TOML to `CX_RESULT_FILE`; `cx/build.h` does that for it.
Every key is optional, and a script that writes nothing adds nothing.

| Key | `cx/build.h` | Meaning |
| --- | --- | --- |
| `sources` | `cx_add_source`, `cx_add_out_source` | C, C++, CUDA or HIP files compiled into the package's library |
| `include-dirs` | `cx_add_include_dir`, `cx_add_out_include_dir` | include directories, passed on to the package's users like `[build] include-dirs` |
| `defines` | `cx_add_define` | `NAME` or `NAME=VALUE` for the package's own sources, like `[build] defines` |
| `link-libraries` | `cx_link_library` | libraries by name (`m`, `z`), like `[build] link-libraries` |
| `pkg-config` | `cx_pkg_config` | modules (`zlib`, `libpng >= 1.6`) that cx looks up with pkg-config and applies: include directories and libraries passed on, defines and other flags for the package's own sources |
| `rerun-if-changed` | `cx_rerun_if_changed` | files or directories whose change reruns the script |
| `rerun-if-env-changed` | `cx_rerun_if_env_changed` | variables whose change reruns the script |
| `warnings` | `cx_warning` | messages cx prints as warnings after the script ran |

```toml
sources = ["/home/me/mylib/target/debug/cx-build-scripts/mylib/out/gen/version.cpp"]
include-dirs = ["/home/me/mylib/target/debug/cx-build-scripts/mylib/out/include"]
defines = ["MYLIB_COMPRESSION=1"]
pkg-config = ["zlib"]
rerun-if-changed = ["version.txt"]
```

- **Paths** are relative to the package directory unless absolute, and must
  lie inside the package or `CX_OUT_DIR`. A script that wants to add
  something elsewhere copies it into `CX_OUT_DIR` first.
- **No dependencies, no other flags:** a script can't add cx dependencies or
  arbitrary compiler flags; what it reports is the same in both backends and
  on every compiler.

`cx/build.h` is plain C (it works in C and C++ scripts) and also has
`cx_env(name)` (`""` when unset), `cx_feature(name)`, `cx_target_os()`,
`cx_target_arch()`, `cx_target_env()`, `cx_target_family()` and
`cx_write_out(path, text)`, which creates directories below `CX_OUT_DIR` and
writes only when the text changed, so a rerun doesn't rebuild what didn't
change. The result is written when the script returns from `main` (or calls
`exit`).

### When it runs

- **Compiled** with the host's C or C++ compiler in the package's language
  standard (C++17 for a C++ script of a C package, C11 for the other way
  round), and again when the script or a header it includes changes.
- **Run** before the build is generated, dependencies' scripts first, and
  again only when the program, the package's `cx.toml`, one of the variables
  above, or a `rerun-if-changed` file or `rerun-if-env-changed` variable
  changes. Without `rerun-if-changed`, any file of the package (outside
  `target/`) counts. Each profile and `--target` has its own run.
- **A failing script** (a non-zero exit code) stops the build with its
  output, as a build error (exit code 6). `-v` shows its output when it
  succeeds too.
- **Which settings came from it:** `cx why --define NAME` names the script
  and its result file, from what the script reported in the last build of
  that profile.

The script can only use the standard library and `cx/build.h`: it isn't linked
against the package's dependencies or `[build-dependencies]`. To run a tool
from a package, use a [generator](#generators).

## build.cmake

For anything the generators and a build script can't express, a package can have a
`build.cmake` next to its `cx.toml`. It's plain CMake, included after the
package's targets are defined, with these variables:

| Variable | Value |
| --- | --- |
| `CX_PACKAGE_NAME` | the package name |
| `CX_PACKAGE_DIR` | its directory |
| `CX_LIB_TARGET` | its library target (empty if it has none) |
| `CX_GEN_DIR` | `target/cx/gen/<package>/`, for generated files |
| `CX_FEATURES` | the enabled features |
| `CX_FEATURE_<NAME>` | `ON` for each enabled feature (upper case, `-` and `+` become `_`) |

```cmake
# build.cmake
find_package(BISON REQUIRED)
bison_target(parser grammar.y "${CX_GEN_DIR}/parser.cpp")
target_sources(${CX_LIB_TARGET} PRIVATE ${BISON_parser_OUTPUTS})
if(CX_FEATURE_FAST)
  target_compile_definitions(${CX_LIB_TARGET} PRIVATE FAST_PARSER=1)
endif()
```

These variables are the whole contract. A script that uses cx's internal
target names or other variables of the generated project may break with any
cx release.

## Dependencies with build scripts

Generators, build scripts and `build.cmake` run code that comes with the
package. For dependencies from registries and git:

- **The index says so:** a published package with generators, a build script
  or a `build.cmake` has `build-script = true` in its index entry (and a build
  script makes `cx-version` at least 1.5.0).
- **cx points it out once:** the first build that uses such a dependency (per
  version) prints a note naming it.
- **They're never taken from the artifact cache**, since their output isn't
  determined by their sources alone (see [Build caches](build-cache.md)).
- **Only the environment is limited:** a build script sees none of cx's
  other variables and gets empty `HOME` and temporary directories, but it can
  still read and write files and use the network as your user. Review a
  dependency's script as you would its code.

Generators are package-local: they can't use the outputs of a dependency's
generators.

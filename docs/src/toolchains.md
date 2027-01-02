# Toolchains and cross-compilation {#toolchains}

By default cx builds with whatever compiler CMake finds. `[toolchain]` picks
the compilers, and `[target.<triple>]` describes another platform to build
for.

## Choosing compilers

```toml
# cx.toml, or .cx/config.toml / ~/.config/cx/config.toml
[toolchain]
cc = "clang-19"
cxx = "clang++-19"
min-version = "18"   # fail early, with a clear message, if the compiler is older
```

- **Precedence:** the `CC` and `CXX` environment variables win, then the
  configuration files, then `cx.toml`. So a project can pin compilers for the
  team, and anyone can override them for one build.
- **Lookup:** compilers are looked up in `PATH`. One that isn't there is an
  error that names the setting it came from.
- **`min-version`:** checked when CMake configures, against the C++ compiler
  (or the C compiler in a C-only project).
- **Changing compilers:** when the compiler or toolchain file changes, cx
  starts the build directory's CMake cache over, so the switch takes effect
  right away.

## Managed compilers

`compiler` names a compiler family and version instead of a program, and cx
downloads it, as `rustup` does for Rust. Everyone on the team, and CI, then
builds with the same compiler:

```toml
[toolchain]
compiler = "clang@22"        # or "clang@22.1.8", "clang" (the newest), "clang-cl@22", "msvc", "system" (the default)
```

```console
$ cx build
 Downloading clang v22.1.8
   Unpacking clang v22.1.8
   Installed clang v22.1.8 in `~/.cache/cx/toolchains/clang-22.1.8-linux-x86_64`
   Compiling app v0.1.0 (/home/me/app)
$ cx toolchain list                  # installed and available releases
$ cx toolchain install clang@22      # download now (without COMPILER: the project's)
$ cx toolchain remove clang@22.1.8
```

- **Which release:** the version is a prefix (`22` matches 22.1.8, `22.1`
  matches 22.1.x). cx uses the newest *installed* release that matches;
  only when none is installed does it download the newest one it pins.
  `cx toolchain install clang@22` fetches the newest pinned 22.x even when
  an older one is installed.
- **Clang:** the official LLVM release archives, for Linux (x86-64,
  AArch64), macOS (Apple silicon) and Windows (x64, Arm64). cx pins Clang
  20.1.8, 21.1.8, 22.1.8 and 23.1.5; a new cx release pins newer ones. The
  Linux builds need glibc 2.35 or newer (Ubuntu 22.04, Debian 12, RHEL 10),
  which cx checks before downloading. On macOS, the SDK still comes from
  Xcode's Command Line Tools; on Windows, the libraries and Windows SDK from
  Visual Studio, which cx [finds itself](#windows).
- **clang-cl (Windows):** `clang-cl@22` is the same release through its
  MSVC-compatible driver: it takes MSVC's flags and uses its headers and
  libraries. CMake builds it (the [Ninja backend](#build-backends) knows only
  `cl` on Windows), and [`import std`](modules.md#import-std) needs MSVC.
- **GCC:** GCC publishes no binaries, so the cx project builds its own
  (native compilers, cross compilers and musl sysroots, see
  [Managed cross toolchains](#managed-cross-toolchains)) and signs them.
  No such release is pinned yet: until one is, `compiler = "gcc@15"` says
  so, and you install GCC yourself and keep `compiler = "system"`, with
  `CC`/`CXX` or `cc`/`cxx`.
- **MSVC:** never downloaded (its license forbids it). `compiler = "msvc"`
  is an error where Visual Studio with the C++ tools isn't installed, and on
  other platforms than Windows. See [Windows](#windows).
- **What's unpacked:** an LLVM archive is 1.5 to 2 GB and unpacks to about
  10 GB, almost all of it LLVM's own developer tools. cx keeps the compilers,
  `lld`, the `llvm-*` binutils, the sanitizers' symbolizer, the coverage
  tools, `clang-format`, `clang-tidy`, `clangd`, `clang-scan-deps`, Clang's
  headers and runtimes, and libc++ with its module sources (for
  [`import std`](modules.md#import-std)), about 1.5 GB. The download is
  checked against the pinned SHA-256 before anything is unpacked, and the
  compiler must run (`clang++ --version`) before it counts as installed.
- **Signatures:** the toolchains the cx project builds itself (GCC, sysroots)
  must also carry an Ed25519 signature by one of the keys built into cx,
  checked before unpacking, like a release of cx. An unsigned or wrongly
  signed archive is never installed. Upstream LLVM releases are checked
  against their pinned SHA-256 only.
- **Precedence:** as for the other fields: `CC`/`CXX` win, then the
  configuration files, then `cx.toml`. A file that sets `compiler` replaces
  the `cc`/`cxx` of the files below it; one that sets only `cc` replaces only
  the C compiler. `compiler` can't be set together with `cc` or `cxx` in the
  same file. `compiler = "system"` in `~/.config/cx/config.toml` turns a
  project's managed compiler off for you.
- **Offline and `--locked`:** `--offline` and `--locked` never download a
  compiler; without the release installed, they fail with the `cx toolchain
  install` command to run. `tools.mirror` works for compilers too:
  `<mirror>/clang/<version>/<archive file name>`, also a local directory.
- **`cx fmt` and `cx lint`** prefer the release's `clang-format` and
  `clang-tidy` (while `tools.clang-format`/`tools.clang-tidy` are `"auto"`),
  so formatting and linting match the compiler. `cx tools list` shows the
  compiler next to the other tools, with where it came from.
- **Disk:** releases live in `<cache>/toolchains/`. `cx cache` lists them as
  the `toolchains` kind, and `cx cache gc` removes the ones not used for 90
  days (or with `--max-size`); `cx toolchain remove` removes one now.
- **Reproducibility:** `cx.lock` doesn't record the compiler (it is
  platform-independent); the version in `compiler` is the pin. The artifact
  cache's keys include the compiler, so a team on the same managed release
  shares hits.

## Windows

`compiler = "system"`, the default, means MSVC when Visual Studio (or its
Build Tools) is installed, else `clang-cl`, MinGW's `g++` or `clang++` from
`PATH`, in this order.

- **No Developer Prompt needed:** cx finds the newest Visual Studio with
  `vswhere` and works out what `vcvarsall.bat` would set (`PATH`, `INCLUDE`,
  `LIB`, ...) from its directories: the installation's default MSVC version
  and the newest Windows SDK, for the machine's own architecture. The
  programs cx starts inherit it. Visual Studio's own CMake and Ninja are used
  when there are no others in `PATH`.
- **A Developer Prompt wins:** in one, cx changes nothing, so you can still
  choose another toolset or SDK with `vcvarsall.bat`'s arguments.
- **`CC` and `CXX`** win as everywhere. With `g++` or `gcc` in both, cx
  doesn't look for Visual Studio.
- **When something is missing** (the C++ workload, a Windows SDK),
  `compiler = "msvc"` says what to install; the default goes on with the
  next compiler.

## Cross-compiling

```toml
[target.aarch64-linux-gnu]
cmake-toolchain-file = "cmake/aarch64.cmake"           # relative to cx.toml (or to the config file's project)
sysroot = "/opt/sysroots/aarch64"
runner = "qemu-aarch64 -L /opt/sysroots/aarch64"         # a string or a list
cxx = "aarch64-linux-gnu-g++"                            # optional: overrides [toolchain] for this target
cmake-defines = { CMAKE_SYSTEM_PROCESSOR = "aarch64" }   # optional: more -D values for CMake
```

```console
$ cx build --target aarch64-linux-gnu     # output in target/aarch64-linux-gnu/debug/
$ cx run   --target aarch64-linux-gnu     # runs the program through the runner
$ cx test  --target aarch64-linux-gnu     # ctest runs the tests through the runner
```

| Key | Becomes |
| --- | --- |
| `cmake-toolchain-file` | `CMAKE_TOOLCHAIN_FILE` |
| `sysroot` | `CMAKE_SYSROOT` |
| `runner` | the prefix of `cx run` and `cx bench`, and `CMAKE_CROSSCOMPILING_EMULATOR` for `cx test` |
| `cc`, `cxx` | `CMAKE_C_COMPILER`, `CMAKE_CXX_COMPILER` |
| `cmake-defines` | `-D<KEY>=<VALUE>` for each entry (strings, numbers, or booleans as `ON`/`OFF`) |

- **Output:** with `--target`, everything goes to `target/<triple>/<profile>/`
  instead of `target/<profile>/`, so native and cross builds don't overwrite
  each other. `cx clean --target <triple>` removes only that target's output.
- **Unknown targets:** `--target x` without a `[target.x]` section is an error
  that lists the known targets (except the
  [managed cross targets](#managed-cross-toolchains) and
  [MinGW-w64](#windows-programs-with-mingw-w64)).
- **Static programs:** `static = true` in `[target.<triple>]` links
  executables with `-static`. It is the default for musl targets
  (`*-linux-musl`); `static = false` turns it off.
- **Where to put it:** `[target.*]` works in `cx.toml` and in the
  configuration files; fields in the configuration files win.
- **`cx.lock`** doesn't depend on the target. Dependencies that only exist for
  some platforms aren't supported yet.

A `[target.*]` without `cc`/`cxx` still uses the managed compiler, which
suits Clang, a cross compiler by design, given a sysroot.

## Managed cross toolchains

For a few Linux targets, cx downloads the cross toolchain itself, so
cross-compiling needs no distribution packages and no `[target.*]` section:

```toml
[toolchain]
compiler = "gcc@15"
```

```console
$ cx build --target x86_64-linux-musl          # a static program that runs on any x86-64 Linux
$ cx build --target aarch64-linux-gnu
$ cx toolchain install gcc@15 --target aarch64-linux-gnu
$ cx toolchain install --sysroot x86_64-linux-musl   # for Clang
```

- **Targets:** `x86_64-linux-musl` and `aarch64-linux-musl` (GCC or Clang),
  `x86_64-linux-gnu`, `aarch64-linux-gnu`, `armv7-linux-gnueabihf` and
  `riscv64-linux-gnu` (GCC).
- **GCC:** a cross GCC release for the target, in
  `<cache>/toolchains/gcc-<version>-<target>-<platform>/`, with programs
  named `bin/<target>-gcc`.
- **Clang (musl targets):** the managed Clang with the target's musl sysroot
  (`<cache>/toolchains/sysroot-<target>-<version>-any/`), `--target=<triple>`
  and LLVM's `lld`.
- **musl programs are static** unless `static = false`;
  `examples/31-static-musl` builds one with `musl-gcc`.
- **Only without compilers of your own:** a `[target.<triple>]` section with
  `cc`, `cxx` or `cmake-toolchain-file` uses those instead. Without a
  managed `compiler`, a managed target is an error that says what to set.
- **Bare metal:** `arm-none-eabi` and `riscv64-unknown-elf` GCC with newlib, which
  [`cx target add`](embedded.md#presets) downloads when PATH has no such
  compiler. `cx cache gc` keeps a release that a configuration file uses.
- **Releases** are built by the cx project from source (in a container with
  an old glibc, so they run on systems with glibc 2.31 and newer), signed, and
  pinned like the LLVM releases. The scripts are in cx's repository
  (`toolchains/`), and the archives can be rebuilt byte for byte. None is pinned
  yet; `cx toolchain list` shows what this cx can download.

## Windows programs with MinGW-w64

```console
$ sudo apt install g++-mingw-w64-x86-64      # or mingw-w64 from Homebrew, llvm-mingw, ...
$ cx build --target x86_64-w64-mingw32       # target/x86_64-w64-mingw32/debug/app.exe
```

`x86_64-w64-mingw32`, `i686-w64-mingw32` and `aarch64-w64-mingw32` need no
`[target.*]` section: cx uses `<triple>-gcc` and `<triple>-g++` from `PATH`
(or `<triple>-clang`, as llvm-mingw names them), and says what to install when
they are missing.

- **Static by default:** programs link libstdc++, libgcc and winpthreads
  statically, so one `.exe` runs on its own. `static = false` turns it off;
  then ship those DLLs with it.
- **Running them:** `[target.x86_64-w64-mingw32] runner = "wine"` lets
  `cx run` and `cx test` work on Linux and macOS.
- **Your own compilers:** `cc` and `cxx` (or a toolchain file) in
  `[target.x86_64-w64-mingw32]` replace all of this.
- **DLLs** (`lib.kind = "shared"` or `"both"`) are built by the CMake
  backend.
- **`std::print`:** with GCC 14 and newer it needs `[build] link-flags =
  ["-lstdc++exp"]` on Windows; GCC 13 has no `<print>`.
- **Example:** [`examples/37-windows-programs`](https://github.com/AKJ7/cortex/tree/master/examples/37-windows-programs).

## Build backends

cx can build in two ways: it generates CMake and lets CMake generate the
Ninja build, or it writes the Ninja build itself, which skips CMake's
configure step (seconds on a first build). By default it writes the Ninja
build whenever it can:

```toml
# cx.toml, .cx/config.toml or ~/.config/cx/config.toml (or CX_BUILD_BACKEND)
[build]
backend = "auto"     # "auto" (the default), "ninja" or "cmake"
```

- **`auto`** uses the Ninja backend when it can and CMake otherwise; `-v`
  says which one builds, and why CMake does.
- **`ninja`** writes `target/<profile>/cx-ninja/build.ninja` and runs Ninja,
  and fails with the first reason a build can't use it, so CI can require it.
  Like CMake, it asks the compiler what it is (kind, version, standard
  library) once and keeps the answer in `cx-ninja/cx-compilers/` until the
  compiler's program changes (another path, size or modification time);
  `cx clean` makes it ask again, for example after installing another
  standard library that Clang picks up.
- **`cmake`** always uses CMake (its build tree is `target/<profile>/build/`).
- **The same build:** targets, outputs in `target/<profile>/`, features,
  profiles (opt-level, debug info, defines, flags, sanitizers, LTO,
  reproducible output, coverage and fuzzing), warnings, export headers,
  shared libraries, `compile_commands.json`, `cx check`, `cx test` (ctest
  still runs the tests, from the list cx writes, and lists [test
  cases](testing.md) when it runs), `cx install`, C++20 modules and
  [`import std`](modules.md#import-std), `[[generate]]` steps and the
  build-dependencies whose programs they run (for the host in a `--target`
  build), precompiled headers, unity builds,
  [`[[resource]]`](package-layout.md#resources) files, firmware settings,
  [GPU code](gpu.md) and the [artifact cache](build-cache.md). The compile
  commands are the ones the CMake backend makes CMake write, flag for flag
  (defines and include directories in the same order), and the files CMake
  generates (`cmake_pch.hxx`, `Unity/unity_0_cxx.cxx`) have the same names and
  contents below `cx-ninja/CMakeFiles/<target>.dir/`. Both backends work from
  one build plan, so they decide every target, setting and link the same way.
- **What CMake still provides:** dependencies cx doesn't build itself
  (system, pkg-config, vcpkg, Conan, xmake, plain CMake, configure and SCons),
  toolchain files (also one in the `CMAKE_TOOLCHAIN_FILE` environment variable)
  and `cmake-defines` cx can't apply itself (the Android, iOS
  and WebAssembly presets), the `CFLAGS`, `CXXFLAGS`, `CUDAFLAGS`, `HIPFLAGS`
  and `LDFLAGS` environment variables (which reach every package, with either
  backend; a changed value configures and compiles again), the CUDA and HIP toolkits, and
  the GPU runtimes.
  cx writes a small CMake project in `cx-ninja/cmake-deps/` that adds them as
  the CMake backend would (same options, features and global settings),
  reads what CMake made of them through its file API (include directories,
  defines, flags, link lines; the compilers and flags of a toolchain), and
  Ninja builds the dependencies CMake builds (plain CMake, configure, SCons)
  in that project before anything uses them. Found packages (system,
  pkg-config, vcpkg, Conan, xmake) need no build step: once configured, a
  build with only those has nothing for CMake to build. Their sources are in `compile_commands.json` too. Such builds need CMake;
  managed cross targets (`gcc@15` with `--target aarch64-linux-gnu`, Clang
  with musl sysroots) and the bare-metal presets don't: cx applies their
  `cmake-defines` itself.
- **Link order:** a static library comes after everything that uses it, also when
  several dependencies share it. So `sqlite3` and `sqlitecpp`, which uses it, can
  both be in `[dependencies]`, in any order.
- **What only CMake builds** (`auto` falls back): packages with a
  `build.cmake` script or `build = "cmake"`, `cx install --lib` (CMake's
  package files), CUDA's `separable-compilation`, fuzzing with a compiler
  other than Clang, C++20 modules with a compiler that can't build them
  (AppleClang, GCC before 14, Clang before 16), and with MSVC sanitizers
  other than AddressSanitizer and coverage, which CMake reports with what to
  use instead.
- **Compilers:** GCC and Clang on Linux and macOS, MSVC (`cl`) on Windows,
  found as CMake would (`CC`/`CXX`, the toolchain, else `cc`/`c++` in PATH),
  and Ninja from PATH or cx's managed one. MSVC needs its developer
  environment, which cx sets up itself (see [Windows](#windows));
  cx writes cl's rules (`/showIncludes`), `lib` and `link`, names libraries
  `<name>.lib` and DLLs `<name>.dll` with their import libraries, and copies a
  program's DLLs next to it. A `[[generate]]` program is found in PATH when
  cx writes the build.
- **Example:** `examples/29-ninja-backend` sets `backend = "auto"`.
- **Modules** are found by reading the sources' `module` and `import`
  declarations whenever cx writes the build, so an `import` inside `#if` is
  read as if the condition held. With `build.module-scan = "p1689"` the
  compilers scan the sources instead (Clang's `clang-scan-deps`, GCC 14's
  `-fdeps-format=p1689r5`, MSVC's `/scanDependencies`) and Ninja's dyndep
  step adds the module dependencies while it builds: exact, and running
  `ninja` by hand after editing imports is enough. See [C++20
  modules](modules.md#scanning-for-modules). Header units aren't supported.

## Target presets: WebAssembly, Android, iOS and bare metal

For the common platforms, cx writes the `[target.*]` section for you, from
the SDK it finds on your machine:

```console
$ cx target list                                  # the presets, and whether their SDK was found
$ cx target add wasm32-unknown-emscripten         # writes [target.wasm32-unknown-emscripten] to .cx/config.toml
$ cx target add aarch64-linux-android --api 26
$ cx build --target wasm32-wasip1
$ cx test --target wasm32-unknown-emscripten      # runs the tests under Node.js
```

| Preset | SDK found through | Runner |
| --- | --- | --- |
| `wasm32-unknown-emscripten` | `EMSDK`, `em-config`, or `emcc` in PATH | `node` |
| `wasm32-wasip1` | `WASI_SDK_PATH` | `wasmtime` |
| `aarch64-linux-android`, `x86_64-linux-android` | `ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT` | cx's own, through `adb` |
| `aarch64-apple-ios` | `xcrun` (Xcode) | none: devices need code signing |
| `aarch64-apple-ios-sim` | `xcrun` (Xcode) | `xcrun simctl spawn booted` |
| `thumbv6m-none-eabi`, `thumbv7m-none-eabi`, `thumbv7em-none-eabi(hf)`, `thumbv8m.main-none-eabi(hf)` | `arm-none-eabi-gcc` in PATH | QEMU (`qemu-system-arm`) with semihosting |
| `riscv32imac-unknown-none-elf`, `riscv64gc-unknown-none-elf` | `riscv64-unknown-elf-gcc` in PATH | QEMU (`qemu-system-riscv32`/`64`) with semihosting |
| `xtensa-esp32-none-elf` | `xtensa-esp32-elf-gcc` (ESP-IDF) in PATH | none: set your flashing tool |

The bare-metal presets are described in [Bare-metal targets](embedded.md).

- **A starting point, not a hidden mode:** `cx target add` writes the keys a
  user would write by hand (`cmake-toolchain-file` or `cc`/`cxx`, `runner`,
  `cmake-defines`) into the project's `.cx/config.toml`, with a comment
  naming the SDK. Edit them as you like; `cx target add` never replaces an
  existing `[target.<triple>]`.
- **Android:** the NDK's `android.toolchain.cmake`, with `ANDROID_ABI`
  (`arm64-v8a` or `x86_64`) and `ANDROID_PLATFORM` (`--api`, default 24).
  The runner is built into cx (`cx __run-android`): it pushes the program to
  `/data/local/tmp/cx/` on the device or emulator `adb` sees, runs it with
  its arguments, passes its exit code through, and removes it.
- **iOS:** `CMAKE_SYSTEM_NAME=iOS`, the SDK (`iphoneos` or
  `iphonesimulator`), `arm64`, and `CMAKE_OSX_DEPLOYMENT_TARGET` (`--api`,
  default 15.0). The simulator needs a booted device
  (`xcrun simctl boot <device>`).
- **WebAssembly programs** are `<name>.js` (Emscripten, run by Node) or
  `<name>.wasm` (WASI); `cx run` finds them.
- **Without the SDK**, `cx target add` fails with the environment variable
  to set. cx only finds SDKs and runners; it never downloads them.
- **Dependencies:** nothing changes in resolution. `cx.lock` stays
  platform-independent, `[target.'cfg(target_os = "android")'.dependencies]`
  works as before, and vcpkg ports use the `arm64-android`, `x64-android`
  and `wasm32-emscripten` triplets (set `VCPKG_DEFAULT_TRIPLET` for the
  others).

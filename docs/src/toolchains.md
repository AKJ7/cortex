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
compiler = "clang@22"        # or "clang@22.1.8", "clang" (the newest), "msvc", "system" (the default)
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
  Visual Studio, so build from a developer prompt.
- **GCC:** a known family, but cx has no GCC builds to offer yet (GCC
  publishes no binaries). `compiler = "gcc@14"` says so; install GCC yourself
  and keep `compiler = "system"`, with `CC`/`CXX` or `cc`/`cxx`.
- **MSVC:** never downloaded (its license forbids it). `compiler = "msvc"`
  checks with `vswhere` that Visual Studio with the C++ tools is installed,
  and outside a developer prompt builds with CMake's Visual Studio generator
  instead of Ninja, which finds MSVC itself. Elsewhere than Windows it is an
  error.
- **What's unpacked:** an LLVM archive is 1.5 to 2 GB and unpacks to about
  10 GB, almost all of it LLVM's own developer tools. cx keeps the compilers,
  `lld`, the `llvm-*` binutils, the sanitizers' symbolizer, the coverage
  tools, `clang-format`, `clang-tidy`, `clangd`, `clang-scan-deps`, Clang's
  headers and runtimes, and libc++, about 1.5 GB. The download is checked
  against the pinned SHA-256 before anything is unpacked, and the compiler
  must run (`clang++ --version`) before it counts as installed.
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

## Cross-compiling

```toml
[target.aarch64-linux-gnu]
cmake-toolchain-file = "cmake/aarch64.cmake"           # relative to cx.toml (or to the config file's project)
sysroot = "/opt/sysroots/aarch64"
runner = "qemu-aarch64 -L /opt/sysroots/aarch64"         # a string or a list
cxx = "aarch64-linux-gnu-g++"                            # optional: overrides [toolchain] for this target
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

- **Output:** with `--target`, everything goes to `target/<triple>/<profile>/`
  instead of `target/<profile>/`, so native and cross builds don't overwrite
  each other. `cx clean --target <triple>` removes only that target's output.
- **Unknown targets:** `--target x` without a `[target.x]` section is an error
  that lists the known targets.
- **Where to put it:** `[target.*]` works in `cx.toml` and in the
  configuration files; fields in the configuration files win.
- **`cx.lock`** doesn't depend on the target. Dependencies that only exist for
  some platforms aren't supported yet.

Managed compilers are for the host; cx doesn't download sysroots or
cross toolchains. A `[target.*]` without `cc`/`cxx` still uses the managed
compiler, which suits Clang, a cross compiler by design, given a sysroot.

---
name: cx-project
description: Create, structure and build C and C++ projects with cx (the Cargo-style package manager and build tool whose manifest is cx.toml). Use this whenever the user wants to start a new C/C++ project or library with cx, add binaries, examples, benchmarks, tests or a shared library, set up build profiles (release, sanitizers, LTO), features, workspaces, toolchains or cross-compilation, or asks how to build, run or test something in a directory that has a cx.toml, even if they don't say "cx" and just ask to "build this" or "add a second executable".
---

# Working with cx projects

cx builds C and C++ packages described by a `cx.toml`, the way Cargo does for
Rust: it finds sources by convention, resolves dependencies, generates a CMake
project into `target/cx/` and drives the build. You almost never write CMake
for a cx package. Prefer the conventions and `cx.toml` over hand-written CMake,
because cx regenerates its CMake on every build and anything edited in
`target/` is lost.

## First: look at what's there

- A `cx.toml` in the current or a parent directory means a cx package. A
  `cx.toml` with `[workspace]` means several packages (see Workspaces below).
- Run `cx tree` to see dependencies and `cx metadata` (JSON) to see targets,
  sources and build paths. Read these before editing `cx.toml` by hand.

## Creating a package

```console
$ cx new app                 # binary package in ./app (C++23, git repo)
$ cx new --lib mylib         # library: include/mylib/mylib.hpp, src/mylib.cpp, tests/
$ cx new --c --std 11 tool   # C package
$ cx init                    # in an existing directory; never overwrites files
$ cx init --from CMakeLists.txt --from vcpkg.json   # draft cx.toml from an existing build (--dry-run to look first)
$ cx new app --vcs none      # skip `git init`
$ cx new app --author-from none   # don't copy git's user.name/user.email into `authors`
$ cx new svc --template ../templates/service -D port=9000   # from a template (dir, git URL with ?dir=, or [templates] name)
```

A template is a directory with `cx-template.toml` (`[template] description`,
`exclude` globs; `[placeholders.<name>] prompt`/`default`) and the files,
including `cx.toml`. `{{name}}`, `{{id}}`, `{{authors}}`, `{{year}}` and the
template's placeholders are replaced in contents and file names; templates
never run code.

## The layout (cx finds files; cx.toml doesn't list them)

```
cx.toml
include/<name>/...        public headers (makes it a library)
src/main.cpp              the binary named after the package
src/bin/<name>.cpp        more binaries (or src/bin/<name>/main.cpp + helpers)
src/**.cpp                everything else: library sources
src/**.cppm               C++20 module units of the library (needs Ninja)
                          optional ones elsewhere: [lib] modules = { files = ["modules/*.cppm"], required-features = ["module"] }
src/**.cu, src/**.hip     CUDA / HIP sources (needs the toolkit; see below)
examples/<name>.cpp       examples: cx run --example <name> (no name lists them)
benches/<name>.cpp        benchmarks: cx bench
fuzz/<name>.cpp           libFuzzer targets (LLVMFuzzerTestOneInput): cx fuzz run <name>; seeds in fuzz/corpus/<name>/
tests/<name>.cpp          one test program per file (or tests/<name>/main.cpp)
```

When a package has a library, its binaries, examples, benches and tests all
link it. A test is a program; exit code 0 means pass.

## Everyday commands

| Task | Command |
| --- | --- |
| build | `cx build` (`-r` release, `--profile asan`, `-j 8`) |
| run | `cx run -- args` (`--bin tool`, `--example demo`) |
| test | `cx test` (`cx test parser`: names containing it; `--test NAME`, `--list`, `--no-fail-fast`, `--timeout SECS`, `--junit FILE`; args after `--` go to ctest) |
| test cases | `[test] framework = "gtest"` (or `catch2`, `doctest`, `cx`): each case is a test `<program>/<case>`, so `cx test <case>` and the summary work per case; `[test.programs.<name>] framework` per program |
| benchmarks | `cx bench` (release profile) |
| bench baselines | `cx bench --save-baseline main`, later `cx bench --baseline main [--threshold 3%]` (Google Benchmark, nanobench, Catch2; `[[bench]] harness` when it can't be guessed) |
| why is the build slow? | `cx build --timings` → `target/cx-timings/cx-timing.html` (`--timings=trace` with Clang: costly headers and templates) |
| on every save | `cx watch` (check), `cx watch test parser`, `cx watch run -- args` (restarts), `cx watch -x 'cx fmt' -x 'cx test'` |
| a one-file program | `cx run hello.cpp` with `// /// cx` ... `// ///` comment lines holding `[dependencies]`; `cx add fmt --script hello.cpp`; `#!/usr/bin/env -S cx run --script` |
| coverage | `cx test --coverage` (summary; `--report html\|lcov\|cobertura`, `--output`; GCC+gcov or Clang+llvm-cov) |
| fuzzing (Clang) | `cx fuzz list`, `cx fuzz run <name> --time 60`, `cx fuzz reproduce <name> <file>`, `cx fuzz minimize <name>` |
| format / lint / docs | `cx fmt`, `cx fmt --check`, `cx lint`, `cx doc --open` (with dependencies; `--no-deps`, `--document-private-items`) |
| editors (clangd) | after a build, `compile_commands.json` at the root links to the last build's; `build.compile-commands = "none"` or `"<dir>"` in `.cx/config.toml` moves it |
| IDE project | `cx generate` prints the generated CMakeLists.txt |
| debug | `cx debug` (`--test unit -- parser`, `--bin tool`; `--debugger gdb\|lldb\|vs\|<path>`) |
| what did the preprocessor / compiler make of it? | `cx expand src/x.cpp` (`--features ...` changes `CX_FEATURE_*`), `cx asm src/x.cpp func --release` (`--intel`, `--source`) |
| every feature combination compiles? | `cx check --each-feature`, `cx check --feature-powerset --depth 2` (failures print the reproducing flags) |
| settings for other tools | `[package.metadata.<tool>]` (never warned about; in `cx metadata`) |
| install a binary | `cx install` (into `~/.local/bin`), `cx uninstall <name>` |
| clean | `cx clean` (`--release`, `--profile x`) |
| shortcuts, plugins | `[alias] br = "build --release"` in config.toml; any `cx-foo` program in PATH runs as `cx foo`; `cx --list` shows all commands |
| Tab completion | `cx completions bash > ~/.local/share/bash-completion/completions/cx` (also `zsh`, `fish`, `powershell`) |
| Man pages | `cx completions man ~/.local/share/man/man1`, then `man cx-build` |
| run a registry tool once | `cx x tool@1 -- args` (`--from pkg prog` when names differ); builds once in the cache, or uses a prebuilt binary |
| release archives | `cx dist` (`[dist]` in cx.toml): archives, `SHA256SUMS`, `dist-manifest.toml`, install scripts in `target/dist/` |

Output lands in `target/<profile>/` (`debug`, `release`, `coverage`, `fuzz`,
or a custom one).

## cx.toml essentials

```toml
[package]
name = "app"            # letters, digits, - and _; starts with a letter
version = "0.1.0"
standard = 23           # C++: 11..26 (default 23); C: 90..23 (default 17)
language = "c++"        # or "c"
default-run = "app"     # which binary `cx run` picks when there are several

[dependencies]          # see the cx-dependencies skill
fmt = "^11"

[build]
defines = ["MY_FLAG=1"]
flags = ["-fno-exceptions"]
link-libraries = ["m"]
warnings = true         # -Wall -Wextra -Wpedantic for this package only (not with [lints])

[lints]                 # portable warnings instead: one table for GCC, Clang and MSVC
level = "strict"        # "none", "default", "strict", "pedantic"
shadow = "deny"         # a lint: "allow", "warn" or "deny"
deny-warnings = false   # or `--deny-warnings` / CX_DENY_WARNINGS=1 for one run (CI)

[lib]
kind = "shared"         # "static" (default), "shared" or "both"
```

For every key, read `references/manifest.md`.

## Things that need more than the conventions

- **Another binary outside src/bin**, or one that needs a feature:
  ```toml
  [[bin]]
  name = "admin"
  path = "tools/admin/main.cpp"      # a main.* brings its whole directory along
  required-features = ["admin"]
  ```
- **Shared libraries:** with `[lib] kind = "shared"`, symbols are hidden unless
  marked. Use the generated export header:
  `#include <mylib/export.hpp>` and `MYLIB_EXPORT int f();` (the macro is the
  package name upper-cased, `-` → `_`).
- **Features** (Cargo-style; code sees `CX_FEATURE_<PACKAGE>_<FEATURE>`):
  ```toml
  [features]
  default = ["std"]
  std = []
  json = ["dep:nlohmann_json"]   # enables an optional dependency
  color = ["fmt/color"]          # a feature of a dependency
  serde = ["fmt?/serde"]         # only if fmt is enabled anyway
  ```
  Build with `--features a,b`, `--no-default-features`, `--all-features`.
- **Profiles:**
  ```toml
  [profile.release]
  lto = true
  [profile.asan]
  inherits = "debug"
  sanitizers = ["address", "undefined"]
  ```
  `cx test --profile asan`. Sanitizers and LTO apply to every package, and so
  does `reproducible = true` (maps paths to `.`/`/cx`, fixes the date with
  `SOURCE_DATE_EPOCH`, writes `target/<profile>/cx-outputs.sha256`; check it
  with `cx verify --rebuild --release`).
  `standard = 23` in a profile tests a newer standard than
  `package.standard` (on every compiler, unlike `flags = ["-std=c++23"]`;
  never lower). `cx bench` uses `release` (`--debug` or `--profile` change it).
- C and C++ in one package: `[build] c-flags`/`cxx-flags` (also in profiles)
  reach one language's sources, `package.c-standard = 11` is for the C sources
  (old C often isn't valid C23, newer compilers' default), and
  `package.interface-standard = 17` lets C++17 packages use a library that
  compiles as C++23. `cx why --source src/x.c` shows what a file gets.
- Faster builds of your own code: `[build] precompiled-headers = ["<vector>",
  "src/pch.hpp"]`, and `unity = true` in a profile (`unity-batch-size`). A
  unity build fails when two files define `static` helpers with one name.
- **Compilers and cross-compiling:**
  ```toml
  [toolchain]
  cxx = "clang++"
  min-version = "17"
  [target.aarch64-linux-gnu]
  cmake-toolchain-file = "cmake/aarch64.cmake"
  runner = "qemu-aarch64 -L /usr/aarch64-linux-gnu"
  ```
  `cx build --target aarch64-linux-gnu`. `CC`/`CXX` override `[toolchain]`.
  `cmake-defines = { KEY = "value" }` adds `-D` values. For WebAssembly,
  Android and iOS, `cx target list` and `cx target add <triple>` (e.g.
  `wasm32-unknown-emscripten`, `wasm32-wasip1`, `aarch64-linux-android --api
  26`, `aarch64-apple-ios-sim`) write `[target.*]` to `.cx/config.toml` from
  the installed SDK (`EMSDK`, `WASI_SDK_PATH`, `ANDROID_NDK_HOME`, Xcode).
- **A compiler cx downloads:** `[toolchain] compiler = "clang@22"` (not with
  `cc`/`cxx`) makes every machine build with the same Clang; cx downloads
  the official LLVM release into its cache on first build. `cx toolchain
  list`, `cx toolchain install [clang@22]`, `cx toolchain remove clang@22.1.8`.
  Linux needs glibc 2.35+. On Windows the default already is MSVC, found
  without a developer prompt; `"clang-cl@22"` is Clang with MSVC's libraries.
  `--target x86_64-w64-mingw32` needs only MinGW-w64 in PATH. GCC has no
  pinned downloads yet (use `"system"`, the default). With a managed
  compiler, `--target x86_64-linux-musl` (static programs), `aarch64-linux-gnu`
  and the other managed targets need no `[target.*]` section
  (`cx toolchain install gcc@15 --target <triple>`).
- **Bare metal and the Ninja backend:** `cx target add thumbv7m-none-eabi`
  (Cortex-M, RISC-V, ESP32 presets) and `[target.'cfg(target_os = "none")'.build]`;
  `[build] backend = "auto"` skips CMake's configure for cx-only graphs. See
  `references/manifest.md`.
- **GPU code:** `.cu` (CUDA) and `.hip` (HIP) files are sources like `.cpp`;
  cx enables the language, finds the toolkit (`nvcc` in PATH or `CUDACXX`;
  ROCm in `ROCM_PATH`) and links the runtime. Keep them optional so the CPU
  code builds without a toolkit:
  ```toml
  [features]
  cuda = []
  [build.cuda]
  architectures = ["80", "90"]      # root only; default: the compiler's
  required-features = ["cuda"]      # .cu files only with --features cuda
  ```
  C++ code checks `CX_FEATURE_<PACKAGE>_CUDA`. nvcc's default standard is at
  most C++20 (`standard = 20`); `compiler = "clang"` compiles CUDA with Clang.
  SYCL is plain `.cpp` with `[build.sycl] targets = [...]` (`-fsycl`, needs
  `CXX=icpx` or a SYCL clang++).
- **Generated code:** `[[generate]]` with `command`, `inputs`, `outputs`
  (outputs go to `{out}`) for a fixed command; a `build.cpp`/`build.c` build
  script (`#include <cx/build.h>`, compiled and run before the build) for
  decisions such as probing the system or picking sources; `build.cmake`
  only for what needs CMake itself (it forces the CMake backend). See
  `references/manifest.md`.
- **Files a program reads at run time** (assets, fonts, config templates,
  test fixtures): `[[resource]]`, never a `build.cmake` copy step.
  ```toml
  [[resource]]
  files = ["assets/**"]       # globs relative to the package
  to = "assets"               # below the program's directory (default ".")
  targets = ["bin:editor"]    # optional: only these programs (also test:<name>, ...)
  ```
  cx copies them next to the programs (again on change, without relinking),
  `cx install` puts them in `<prefix>/share/<package>/`. Code finds them with
  `#include <mypkg/resources.hpp>` and `mypkg::resource_dir() / "assets/x.png"`
  (C: `mypkg_resource_dir(buf, size)`); `MYPKG_RESOURCE_DIR` overrides it.

## Workspaces

Several packages sharing one `cx.lock` and `target/`:

```toml
# cx.toml at the root
[workspace]
members = ["core", "apps/*"]
[workspace.dependencies]
fmt = "^11"
```

Members use `fmt = { workspace = true }` and depend on each other with
`path`, or by version (`core = "^1.2"`) if they're published. At the root, commands work on every member; inside a member, on that
member; `-p <name>` picks one. A package inside the tree that isn't listed is
an error: add it to `members` or `exclude`.

## Pitfalls

- Don't edit `target/cx/CMakeLists.txt`; change `cx.toml` or the layout.
- `cx run` with several binaries needs `--bin` or `default-run`.
- A file directly in `src/` named `main.*` is always the binary; name library
  sources something else.
- Modules need the Ninja generator; if the build directory was configured with
  Make, install Ninja and run `cx clean`.

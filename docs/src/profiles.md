# Profiles {#profiles}

A profile is a set of build settings: optimization, debug info, LTO,
sanitizers and extra flags. Each profile builds into its own directory,
`target/<profile>/`, so switching between them doesn't rebuild everything.

## Built-in profiles

| Profile | Selected with | CMake build type | Default settings |
| --- | --- | --- | --- |
| `debug` | (default) | `Debug` | `opt-level = 0`, `debug = true` |
| `release` | `--release` or `--profile release` | `Release` | `opt-level = 3`, `debug = false` |
| `coverage` | `cx test --coverage`, `cx run --coverage` | `Debug` | `debug`, plus coverage instrumentation of the root package (see [Testing](testing.md#coverage)) |
| `fuzz` | `cx fuzz` | `Debug` | `opt-level = 1`, `sanitizers = ["address", "undefined"]`, every package built for libFuzzer (see [Testing](testing.md#fuzzing)) |

`coverage` and `fuzz` build on `debug`. `[profile.coverage]` and
`[profile.fuzz]` adjust them without `inherits`, and a custom profile that
inherits from one of them keeps its instrumentation:

```toml
[profile.fuzz]
sanitizers = ["address"]          # without UBSan

[profile.coverage-opt]
inherits = "coverage"
opt-level = 1
```

## Custom profiles

```toml
[profile.release]
lto = true                       # change a built-in profile

[profile.asan]
inherits = "debug"               # required for custom profiles
sanitizers = ["address", "undefined"]

[profile.profiling]
inherits = "release"
debug = true
```

```console
$ cx test --profile asan
$ cx build --profile profiling     # output in target/profiling/
$ cx clean --profile asan
```

A custom profile must say which profile it builds on with `inherits`. It can
inherit from another custom profile. Settings it doesn't set come from the
profile it inherits; `defines`, `flags`, `c-flags`, `cxx-flags` and `link-flags`
add to the inherited ones. A cycle in `inherits` is an error.

## Settings

| Key | Values | Applies to | Meaning |
| --- | --- | --- | --- |
| `inherits` | profile name | | the profile to build on (custom profiles only) |
| `opt-level` | `0`, `1`, `2`, `3`, `"s"`, `"z"` | root package | optimization level (`-O<n>`, `/O1` or `/O2` on MSVC) |
| `debug` | boolean | root package | debug info (`-g` / `/Zi`) |
| `lto` | boolean | every package | link-time optimization, checked with CMake's `CheckIPOSupported` |
| `sanitizers` | `"address"`, `"undefined"`, `"thread"`, `"memory"`, `"leak"` | every package | `-fsanitize=...`; MSVC only supports `address` |
| `unity` | boolean | root package | unity builds (default: `[build] unity`); see [Build caches](build-cache.md#precompiled-headers-and-unity-builds) |
| `unity-batch-size` | 1 to 1000 | root package | sources per unity file (default: CMake's, 8) |
| `reproducible` | boolean | every package | the same bytes from every build directory and machine; see [Reproducible builds](#reproducible-builds) |
| `standard` | as `package.standard` | root package | the language standard instead of `package.standard`; see [Testing another standard](#testing-another-standard) |
| `defines` | list | root package | added to `[build] defines` |
| `flags` | list | root package | added to `[build] flags` |
| `c-flags`, `cxx-flags` | list | root package | added to `[build] c-flags` and `cxx-flags`: flags for C or C++ sources only |
| `link-flags` | list | root package | added to `[build] link-flags` |

Most settings apply only to the root package. Dependencies are built with the
CMake build type of the profile (`Debug` or `Release`). Sanitizers, LTO and
`reproducible` are different: they apply to every package, including plain CMake ones,
because a sanitizer build with uninstrumented dependencies gives false
results.

## Testing another standard

A package that supports C++20 and C++23 builds with `package.standard = 20`
and tests the newer standard in a profile:

```toml
[package]
standard = 20

[profile.cxx23]
inherits = "debug"
standard = 23
```

```console
$ cx test --profile cxx23
```

- **Every compiler:** the profile's standard reaches both backends the way
  `package.standard` does (`-std=c++23`, MSVC's `-std:c++latest`), so one
  profile works on GCC, Clang and MSVC, unlike `flags = ["-std=c++23"]`.
- **Members only:** dependencies keep their own `package.standard`, and
  dependency resolution (`[resolver] max-standard`) still uses the package's.
- **Only raising:** a profile older than `package.standard` is an error when
  cx.toml is read (in a workspace, when a member is built). The package's
  code says what it needs with `package.standard`.
- **Shown** by `cx metadata` (each package's `standard`) and by `cx why
  --flag -std=c++23`.

## Reproducible builds

```toml
[profile.release]
reproducible = true
```

```console
$ cx verify --rebuild --release
    Finished `release` profile [optimized + reproducible] in 4.12s
  Rebuilding a copy in `/home/me/.app-cx-rebuild`
    Finished `release` profile [optimized + reproducible] in 4.30s
    Verified 2 outputs are the same when built at another path
```

Compiled output usually embeds absolute paths (`__FILE__`, debug info,
the cache's copy of a registry package), `__DATE__` and `__TIME__`, archive
timestamps and random build ids. With `reproducible = true`, cx removes
them, for every package (a dependency's objects embed paths too):

- **Paths are mapped:** the project directory becomes `.` and cx's cache
  becomes `/cx` (`-ffile-prefix-map`; `/experimental:deterministic`
  and `/pathmap` on MSVC). Shared libraries
  find each other through `$ORIGIN` instead of absolute build paths.
- **The date is fixed:** the build runs with `SOURCE_DATE_EPOCH`: the
  environment's if set, otherwise the time of the project's last git commit,
  otherwise 0. GCC and Clang use it for `__DATE__` and `__TIME__`, and the
  package's own code gets `-Wdate-time` warnings where it uses them.
- **Archives and links are deterministic:** `ar` in `D` mode, build ids
  computed from the contents (`--build-id=sha1`), `-frandom-seed` per object
  with GCC, and `/Brepro` with MSVC.
- **The outputs are listed:** `target/<profile>/cx-outputs.sha256` has the
  SHA-256 of every binary and library built for the package, in
  `sha256sum` format, for attestations and SBOMs.

`cx verify --rebuild` checks it: it builds the project, then a copy of it at
another path (next to the project, so relative path dependencies still
resolve, and removed afterwards), with the same `cx.lock`, cache and
`SOURCE_DATE_EPOCH`, and compares the outputs. Each one that differs is
listed, and the command fails; with `diffoscope` installed, it shows how
they differ. It takes the usual `--release`, `--profile`, `--target`,
`--jobs`, `-p` and `--workspace`.

Limits: the same compiler and flags are part of the input, so another
machine reproduces the bytes only with the same toolchain
([managed compilers](toolchains.md) help). macOS code signatures and LTO
across compiler versions aren't covered.

## Warnings and lints

The package's own code (in a workspace, the members') is compiled with
warnings; dependencies never are, and their headers are included as system
headers. Without `[lints]`, that's cx's default set: `-Wall -Wextra
-Wpedantic` on GCC and Clang, `/W4` on MSVC. `[build] warnings = false` turns
it off. `[lints]` chooses the warnings once for every compiler:

```toml
[lints]
level = "strict"            # "none", "default", "strict" or "pedantic"
deny-warnings = false       # every warning is an error
conversion = "deny"         # one lint: "allow", "warn" or "deny"
shadow = "warn"
unused-parameter = "allow"

[lints.gcc]                 # also [lints.clang] and [lints.msvc]
flags = ["-Wno-maybe-uninitialized"]
```

- **Levels:** `default` is exactly the set above, so adding `[lints]` changes
  nothing until you change it. `strict` adds `conversion`, `sign-conversion`,
  `shadow`, `implicit-fallthrough`, `non-virtual-dtor` and
  `overloaded-virtual`. `pedantic` also adds `old-style-cast`, `cast-qual`,
  `cast-align`, `double-promotion`, `null-dereference`, `undef`,
  `missing-declarations`, `duplicated-cond`, `logical-op` and `useless-cast`.
  `none` has no warning flags at all.
- **Lints by name** come after the level, so they win: `allow` turns one off
  (`-Wno-<lint>`, MSVC `/wd<n>`), `warn` on (`-W<lint>`, `/w1<n>`), and
  `deny` makes it an error (`-Werror=<lint>`, `/we<n>`). A compiler without an
  equivalent skips it, and C++-only lints never reach C sources. An unknown
  name is a warning that lists the known ones:

  | Lint | GCC | Clang | MSVC |
  | --- | --- | --- | --- |
  | `conversion` | `-Wconversion` | `-Wconversion` | C4244, C4267 |
  | `sign-conversion` | `-Wsign-conversion` | `-Wsign-conversion` | C4245, C4365 |
  | `sign-compare` | `-Wsign-compare` | `-Wsign-compare` | C4018, C4389 |
  | `shadow` | `-Wshadow` | `-Wshadow` | C4456 to C4459 |
  | `unused-variable` | `-Wunused-variable` | `-Wunused-variable` | C4101, C4189 |
  | `unused-parameter` | `-Wunused-parameter` | `-Wunused-parameter` | C4100 |
  | `unused-function` | `-Wunused-function` | `-Wunused-function` | C4505 |
  | `unused-but-set-variable` | yes | yes | |
  | `implicit-fallthrough` | yes | yes | C5262 |
  | `switch-enum` | yes | yes | C4061 |
  | `deprecated-declarations` | yes | yes | C4996 |
  | `uninitialized` | yes | yes | C4700 |
  | `maybe-uninitialized` | yes | | |
  | `return-type` | yes | yes | C4715 |
  | `unreachable-code` | | yes | C4702 |
  | `non-virtual-dtor` (C++) | yes | yes | C4265 |
  | `overloaded-virtual` (C++) | yes | yes | |
  | `old-style-cast` (C++) | yes | yes | |
  | `useless-cast` (C++) | yes | | |
  | `missing-declarations` | `-Wmissing-declarations` | `-Wmissing-prototypes` | |
  | `undef` | yes | yes | C4668 |
  | `float-equal`, `format`, `pedantic`, `cast-qual`, `cast-align`, `double-promotion`, `null-dereference`, `missing-field-initializers` | yes | yes | |
  | `duplicated-cond`, `logical-op` | yes | | |

- **Compiler-specific flags** in `[lints.gcc]`, `[lints.clang]` and
  `[lints.msvc]` are passed as written, after everything else, to both C and
  C++ sources.
- **Warnings as errors:** `deny-warnings = true` in cx.toml, or for one run
  `cx build --deny-warnings` (also on `check`, `run` and `test`) or
  `CX_DENY_WARNINGS=1`, which is what CI usually wants. It is CMake's
  `COMPILE_WARNING_AS_ERROR` (`-Werror`, `/WX`); turning it on or off only
  reconfigures, and dependencies aren't rebuilt. cx's own warnings (unknown
  keys and the like) stay warnings.
- **Workspaces:** `[workspace.lints]` in the root, and `[lints] workspace =
  true` in each member that uses it (nothing else in that table). A member
  may set its own `[lints]` instead. `cx package` writes the inherited lints
  out, so the archive builds on its own.
- **`build.warnings`:** `false` is `level = "none"`. Setting it as well as
  `[lints]` is an error that says to keep `[lints]`.

`cx check` and `cx lint` see the same flags, through `compile_commands.json`.
[`examples/32-lints`](https://github.com/AKJ7/cortex/tree/master/examples/32-lints)
is a workspace with `[workspace.lints]` and a member with its own `[lints]`.
Lints need GCC, Clang or MSVC; other compilers keep only the default set's
flags (or none).

## How profiles fail

- **An unknown profile:** `cx build --profile x` fails and lists the profiles
  that exist.
- **A sanitizer the compiler can't use:** configuring fails with a message
  that names the sanitizer and the profile, instead of a link error later.
  `address` together with `thread` or `memory` is rejected when `cx.toml` is
  read.
- **LTO the compiler doesn't support:** configuring fails with CMake's reason.

Only the root package's `[profile.*]` sections count, as in Cargo. In a
[workspace](workspaces.md), that's the workspace root's.

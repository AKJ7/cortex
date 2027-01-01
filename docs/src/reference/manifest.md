# cx.toml {#reference-manifest}

The manifest of a package. cx warns about keys it doesn't know, except under
`[package.metadata]` and `[workspace.metadata]`.

```toml
[package]
name = "hello"            # required: letters, digits, - and _, starting with a letter; or "<scope>/<name>"
version = "0.1.0"         # semver; default 0.1.0
language = "c++"          # "c" or "c++"; default "c++"
standard = 23             # C++: 98 11 14 17 20 23 26 (default 23). C: 90 99 11 17 23 (default 17)
interface-standard = 17   # optional: what the public headers need, when that is older than `standard`
c-standard = 11           # optional: the standard of a C++ package's C sources (default: the compiler's)
description = "..."       # optional
authors = [{ name = "Ada Lovelace", email = "ada@example.com" }]  # optional, see below
license = "MIT"           # optional (required by `cx publish`)
usage = "AGENTS.md"       # optional: usage notes for coding agents, packaged (see Coding agents)
default-run = "tool"      # optional: the binary `cx run` runs when there are several
import-std = false        # optional: `import std;` (C++23; cx builds the module, see C++20 modules)
freestanding = false      # optional: works without a hosted C/C++ library (see Bare-metal targets)
cx-version = "1.2"        # optional: the oldest cx that can build this package (see below)
include = ["data/**"]     # optional: extra files for `cx package`
exclude = ["tests/big/**"] # optional: files to leave out of `cx package`
publish = true            # optional: `false` keeps `cx publish` from publishing it (default true)
build = "cx"              # optional: "cmake" when the package's own CMakeLists.txt builds it (see below)

[package.metadata.cx-bloat]  # optional: settings for other tools, never checked by cx (see below)
ignore = ["third_party/*"]

[package.metadata.cx]     # optional: cx's opt-outs from optional checks
used-dependencies = ["spdlog"]      # `--unused-deps` treats these as used
skip-feature-sets = [["json"], []]  # `--each-feature`/`--feature-powerset` skip these sets
semver-check-exclude = ["include/a/win32.hpp"]  # headers `cx semver-check` leaves out (globs)

[dependencies]
# name = <dependency>, see below

[dev-dependencies]
# only linked into tests; cannot be optional

[build-dependencies]
# cx packages whose binaries [[generate]] runs as {bin:<package>/<binary>}

[features]
# feature = ["what it enables", ...], see Features
cli = []                        # used by required-features below

[build]
defines = ["MY_FLAG=1"]         # compile definitions
flags = ["-ffast-math"]         # compiler flags for C and C++ sources
c-flags = ["-Wstrict-prototypes"]   # only for C sources
cxx-flags = ["-fno-rtti"]       # only for C++ sources
link-flags = ["-Wl,--as-needed"]
link-libraries = ["m"]          # extra libraries to link
include-dirs = ["third_party"]  # extra include directories, relative to the package
warnings = true                 # -Wall -Wextra -Wpedantic (/W4 on MSVC) for this package only; `false`: no warnings (not with [lints])
precompiled-headers = ["<vector>", "src/pch.hpp"]  # see Build caches
unity = false                   # unity builds by default; a profile's `unity` wins
backend = "auto"                # "auto" (default), "ninja" or "cmake"; the configuration wins (see Toolchains)
module-scan = "text"            # the Ninja backend's module scan: "text" (default) or "p1689" (see C++20 modules)

[build.cuda]                    # .cu sources (see GPU code)
architectures = ["80", "90"]    # the root's count; default: the compiler's
standard = 20                   # default: package.standard, at most 20
separable-compilation = false
compiler = "nvcc"               # or "clang"; the root's counts
required-features = ["cuda"]    # build the .cu sources only with these features

[build.hip]                     # .hip sources: architectures, standard, required-features
architectures = ["gfx90a"]

[build.sycl]                    # the package is SYCL code: -fsycl (see GPU code)
targets = ["spir64"]            # -fsycl-targets; the root's count
required-features = ["sycl"]

[lints]                         # the package's warnings, on every compiler; see Profiles
level = "strict"                # "none", "default" (cx's usual set), "strict" or "pedantic"
deny-warnings = false           # warnings are errors (also `--deny-warnings`, CX_DENY_WARNINGS=1)
conversion = "deny"             # a portable lint: "allow", "warn" or "deny"
unused-parameter = "allow"

[lints.gcc]                     # also [lints.clang] and [lints.msvc]: flags passed as written
flags = ["-Wno-maybe-uninitialized"]

[lib]
kind = "static"                 # "static" (default), "shared" or "both"; see Package layout
modules = { files = ["modules/*.cppm"], required-features = ["module"] }   # optional module units; see C++20 modules
links = "z"                     # the native library this package provides (libz); see Dependencies

[[bin]]                         # also [[example]], [[bench]] and [[fuzz]]; see Package layout
name = "tool"
path = "tools/tool.cpp"
required-features = ["cli"]

[[bench]]
name = "parse"
harness = "google-benchmark"    # "google-benchmark", "nanobench", "catch2" or "none" (default: guessed); see Benchmark baselines

[toolchain]                     # see Toolchains
cxx = "clang++"                 # or `compiler = "clang@22"`: a compiler cx downloads (not with cc/cxx)
min-version = "17"

[target.aarch64-linux-gnu]      # `--target aarch64-linux-gnu`
cmake-toolchain-file = "cmake/aarch64.cmake"
sysroot = "/opt/sysroots/aarch64"   # also `cc`/`cxx`; see Toolchains
runner = "qemu-aarch64"
cmake-defines = { CMAKE_SYSTEM_PROCESSOR = "aarch64" }   # more -D values for CMake
static = false                  # link programs statically (default: true for *-linux-musl)

[target.'cfg(target_os = "none")'.build]   # firmware settings; see Bare-metal targets
freestanding = true             # -ffreestanding, no exceptions/RTTI, no C runtime start files
linker-script = "memory.x"      # or "{pkg:<dependency>}/memory.x"
binary-formats = ["elf", "bin", "hex"]

[target.'cfg(windows)'.dependencies]   # only on matching platforms; see Dependencies
wil = "^1.0"

[[generate]]                    # see Code generation and build scripts
command = ["protoc", "--cpp_out={out}", "proto/api.proto"]
inputs = ["proto/api.proto"]
outputs = ["api.pb.h", "api.pb.cc"]

[[resource]]                    # files next to the programs at run time; see Package layout
files = ["assets/**"]           # globs relative to the package
to = "assets"                   # relative to the program's directory (default ".")
targets = ["bin:editor"]        # only these programs (default: every program of the package)

[profile.release]               # see Profiles
lto = true

[profile.asan]
inherits = "debug"
sanitizers = ["address", "undefined"]

[profile.cxx26]
inherits = "debug"
standard = 26                   # the members' standard in this profile; never lower than package.standard

[resolver]                      # see Dependencies
incompatible-standards = "fallback"   # "fallback" (default), "deny" or "allow"
max-standard = 20               # default: package.standard
incompatible-cx-versions = "fallback" # versions that need a newer cx: "fallback", "deny" or "allow"
exclude-newer = "2026-11-01"    # ignore versions published after this; see Resolving as of a date
cooldown = "7d"                 # ignore versions published less than this long ago

[resolver.constraints]          # narrows a package's versions wherever it's used; never adds it
zlib = ">=1.3.1"

[resolver.overrides]            # replaces what every dependent asks for
spdlog = "^2"

[test]                          # see `cx test`
timeout = 120                   # seconds per test, a program or a case (default: no limit)
framework = "gtest"             # each case is a test: "gtest", "catch2", "doctest", "cx" or "none" (default); see Test cases

[test.programs.smoke]           # one test program's own framework
framework = "none"

[patch.zlib]                    # see Patching a dependency; only the root's count
files = ["patches/zlib.patch"]  # unified diffs; or `path`, or `git` (+ `tag`/`branch`/`rev`, `version`)

[policy]                        # what `cx audit` allows, see Security; only the root's counts
licenses = ["MIT", "Apache-2.0", "BSL-1.0"]   # allowed SPDX licenses (default: any)
unlicensed = "warn"             # packages without a license: "deny", "warn" (default) or "allow"
sources = ["registry+https://index.example.com"]  # globs over cx.lock source ids (default: any)
deny = ["openssl@<3", "leftpad"]  # names, optionally with a version requirement
dev = true                      # also check dev- and build-dependencies (default)

[[policy.exception]]            # a package allowed anyway
package = "readline"
license = "GPL-3.0-or-later"    # or `source = "<glob>"`; neither: any license and source
reason = "only used by the dev REPL example"

[dist]                          # release archives of the programs, see Distributing programs
targets = ["x86_64-unknown-linux-musl"]   # what `cx dist --all-targets` builds (default: the host)
include = ["README.md", "LICENSE*"]       # files copied into every archive
installers = ["shell", "powershell"]      # install.sh, install.ps1 (need `url`)
url = "https://github.com/me/mytool/releases"   # where releases are served, GitHub's layout
sbom = true                     # a CycloneDX SBOM next to the archives
profile = "release"             # the default
strip = true                    # strip the programs (default: false)
manifest = "release.toml"       # the manifest's file name (default: dist-manifest.toml)
```

`standard` also accepts strings such as `"c++20"` or `"c17"`.

A workspace's root `cx.toml` also has (see [Workspaces](../workspaces.md)):

```toml
[workspace]
members = ["core", "apps/*"]     # directories or globs, relative to this file
exclude = ["apps/experimental"]

[workspace.dependencies]          # used by members as `name = { workspace = true }`
fmt = "^11.1"

[workspace.lints]                 # used by members as `[lints] workspace = true`
level = "strict"
```

Without `[package]`, it is a virtual workspace: only `[workspace]`,
`[profile.*]`, `[toolchain]`, `[target.*]` toolchains, `[resolver]`,
`[test]`, `[patch.*]` and `[policy]` are allowed (`[lints]` goes in
`[workspace.lints]`). Like profiles, only the
workspace root's `[test]`, `[patch.*]` and `[policy]` count; the exception is
`[test] framework` (and `[test.programs.*]`), which each member sets for its own
tests, and which a virtual workspace can't have.

## Minimum cx version

`cx-version` is the oldest cx that can build the package: `"1.2"` means 1.2.0
or newer. Only `major.minor` or `major.minor.patch`, no ranges.

- **Building:** an older cx stops before it reads anything else, with
  `` error: `app` needs cx 1.2 or newer (this is cx 1.1.0) ``, instead of
  warning about the keys it doesn't know and building something different.
- **Resolution:** index entries carry `cx-version`, and versions that need a
  newer cx are treated like versions that need a newer language standard:
  `[resolver] incompatible-cx-versions` is `"fallback"` (prefer an older
  version that this cx can build), `"deny"` (never pick them; the failure
  report says why) or `"allow"`.
- **`cx new`** writes the running cx's version. **`cx publish`** fills in the
  index entry's `cx-version` from the newest key the manifest uses when it
  isn't set, and says so; `cx package` warns when it is lower than that.
- **Workspace members** each have their own; the root's applies to the build.

| Key | Since |
| --- | --- |
| everything not listed | 1.0 |
| `toolchain.compiler`, `test.timeout` | 1.1 |
| `package.cx-version`, `resolver.incompatible-cx-versions`, `[[fuzz]]`, a dependency's `license`, `build.precompiled-headers`, `build.unity`, a profile's `unity` | 1.2 |
| `[policy]`, `target.<triple>.cmake-defines`, `test.framework`, `[[bench]] harness`, a profile's `reproducible`, `package.metadata`, `workspace.metadata`, `package.build`, a dependency's `conan` or `xmake` | 1.3 |
| `build.backend`, `package.freestanding`, `target.<platform>.build`, `target.<triple>.static`, `package.usage`, `[build.cuda]`, `[build.hip]`, `[build.sycl]` | 1.4 |
| `resolver.exclude-newer`, `resolver.cooldown`, `[dist]`, `[[resource]]`, `build.module-scan` | 1.5 |
| `package.publish`, `lib.links`, a dependency's `links`, `lib.modules`, a profile's `standard`, scoped package names (`<scope>/<name>`) | 1.6 |

## Metadata for other tools

`[package.metadata.<tool>]` and `[workspace.metadata.<tool>]` are tables cx
never interprets and never warns about, at any depth. `cx metadata` reports
them (as `metadata` per package and `workspace_metadata`), and `cx package`
keeps them in the archive's `cx.toml`; index entries leave them out.
`[package.metadata.cx]` is cx's own and its keys are checked:
`used-dependencies` (names of dependencies), `skip-feature-sets` (lists of
the package's features) and `semver-check-exclude` (globs of headers, starting
with `include/`). See
[Settings for tools](../extending.md#settings-for-tools-packagemetadata).

## `build = "cmake"`

The package's own `CMakeLists.txt` builds it, and cx only provides its
dependencies (`cx cmake-provider`, `cx init --cmake-preset`). `[lib]`,
`[[bin]]`, `[[example]]`, `[[bench]]`, `[[fuzz]]`, `[[generate]]`, `[build]`
and `[build-dependencies]` are errors, as are `[workspace]` and `cx publish`.
See [Keeping your CMakeLists.txt](../importing.md#keeping-your-cmakeliststxt).

## Authors

`authors` lists the package's authors the way uv (and `pyproject.toml`) does:
each one is a table with a `name`, an `email`, or both.

```toml
authors = [
    { name = "Ada Lovelace", email = "ada@example.com" },
    { name = "Charles Babbage" },
    { email = "team@example.com" },
]
```

- **Names** must not contain `<`, `>` or `,`. **Emails** must look like
  `local@domain`. Anything else is an error that names the entry
  (`package.authors[1]`).
- **Strings** in the older `"Name <email>"` form (or just `"Name"`) are read as
  well, so existing manifests keep working.
- **`cx new` and `cx init`** fill it in from git, like `uv init`: the author
  git would record (`GIT_AUTHOR_NAME`/`GIT_AUTHOR_EMAIL`, else `user.name` /
  `user.email`). `--author-from none` leaves it out; `--author-from git`
  fails when git knows no author.
- **`cx metadata`** reports it as `"authors": [{"name": ..., "email": ...}]`.

## Dependency keys

| Key | Applies to | Meaning |
| --- | --- | --- |
| `version` | registry | version requirement, e.g. `"^1.2"`. A plain string `name = "^1.2"` means the same |
| `registry` | registry | name of a registry other than the default |
| `git` | git | repository URL |
| `tag` / `branch` / `rev` | git | what to check out (at most one; default: the remote's default branch) |
| `path` | path | directory, relative to this `cx.toml` |
| `version` | git, path | the exact version a *plain CMake* source provides |
| `build-system` | git, path | how a source without a `cx.toml` is built: `"cmake"`, `"configure"` or `"scons"` (default: the first of CMakeLists.txt, configure/configure.ac, SConstruct) |
| `libs` | configure, SCons | static libraries the project builds, `[<dir>/]<name>` (default: the dependency name without `lib`) |
| `include-dirs` | configure, SCons | include directories (default: `include`) |
| `system` | system | `true`, or the `find_package` name |
| `vcpkg` | vcpkg | `true`, or the vcpkg port name (default: the dependency name) |
| `conan` | Conan | a Conan reference, `name/version[@user/channel]` (ranges as Conan writes them), or `true` for the dependency's name at any version (see [Conan](../dependencies.md#conan)) |
| `remote` | Conan | the Conan remote to install from |
| `xmake` | xmake | an xrepo spec, `"name version"`, or `true` for the dependency's name (see [xmake](../dependencies.md#xmake)) |
| `package` | system, vcpkg, Conan | `find_package` name when `system = true`, or of a vcpkg port or Conan package (default: the dependency name) |
| `version` | system, vcpkg, Conan, xmake | minimum version passed to `find_package`; with `pkg-config`, a requirement like `"1.6"` or `">=4.10"`; with `conan = true` or `xmake = true`, the version to install |
| `components` | system, vcpkg, Conan | `find_package` components |
| `pkg-config` | system | the pkg-config module to find instead of a `find_package` package (with `system = true`; see [pkg-config](../dependencies.md#pkg-config)) |
| `targets` | all | CMake targets to link (default: guessed; configure and SCons projects are `<name>::<name>`) |
| `options` | plain CMake, configure, SCons, Conan, xmake | plain CMake: `["KEY=VALUE"]` cache variables set before the project is added; configure and SCons: arguments passed on as they are; Conan: the recipe's options (`KEY=VALUE` is `<name>/*:KEY=VALUE`); xmake: the package's configs |
| `optional` | all but dev | only included when a feature enables it |
| `features` | registry, git, path, vcpkg | features of the dependency to enable (of a vcpkg port: the port's features) |
| `default-features` | registry, git, path, vcpkg | `false` to not enable the dependency's `default` feature (vcpkg: the port's default features) |
| `public` | all but dev | `true`: part of the library's interface, so its users get the dependency's headers too; `false`: private. Unset: public only if the package's `include/` headers include it |
| `workspace` | members | `true`: use the declaration from `[workspace.dependencies]`; only `features`, `optional`, `default-features` and `public` may be added |
| `license` | all | the SPDX license expression `cx sbom` reports, for sources without a `cx.toml` (a cx package's own `license` is used otherwise) |
| `links` | all | the native library it provides, for sources whose own `cx.toml` doesn't say so with `[lib] links` (see [One copy of a native library](../dependencies.md#one-copy-of-a-native-library)) |

`[target.<platform>.dependencies]` and `[target.<platform>.dev-dependencies]`
take the same keys. `<platform>` is a `cfg(...)` condition or a target triple;
a name can only be declared in one section. See
[Dependencies](../dependencies.md) and [Features](../features.md) for how
these fit together.

## Profile keys

`[profile.<name>]` takes `inherits`, `opt-level`, `debug`, `lto`,
`sanitizers`, `unity`, `unity-batch-size`, `reproducible`, `standard`,
`defines`, `flags`, `c-flags`, `cxx-flags` and `link-flags`. See
[Profiles](../profiles.md). Profile names follow the rules for package names;
`cx` and `package` are reserved. `debug`, `release`, `coverage` and `fuzz`
are built in; a section with one of their names adjusts it.

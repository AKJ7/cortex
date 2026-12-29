---
name: cx-dependencies
description: Add, remove, update and debug dependencies of a cx (cx.toml) C/C++ project - registry packages, git repositories, local paths and system libraries found with find_package - plus cx.lock, version requirements, registries and tokens, vendoring and offline builds. Use this whenever the user wants to pull a library like fmt, spdlog, zlib, Boost or a GitHub repo into a cx project, asks why a version was chosen or a resolution failed ("failed to resolve dependencies", "version solving failed"), wants to pin or upgrade versions, use a private registry, build without network, or link a CMake target from a dependency.
---

# Dependencies in cx

cx resolves dependencies with PubGrub (one version per package), records the
result in `cx.lock`, fetches sources into its cache (`~/.cache/cx`, or
`$CX_HOME`) and builds everything in one generated CMake project.

**Use `cx add` / `cx remove` rather than editing `cx.toml` by hand** when you
can: they keep the file's comments and formatting, re-resolve right away, and
restore the original `cx.toml` if resolution fails, so a bad edit never sticks.

## Adding

```console
$ cx add fmt                                 # registry; writes fmt = "^<newest>"
$ cx add fmt@^11                             # explicit requirement
$ cx add json --git https://github.com/nlohmann/json --tag v3.11.3
$ cx add mylib --path ../mylib
$ cx add ZLIB --system                       # find_package(ZLIB)
$ cx add boost --system --package Boost --component filesystem --component system
$ cx add gtk --pkg-config gtk4 --version ">=4.10"   # a library with only a .pc file
$ cx add catch2 --dev                        # only tests, examples, benches
$ cx add fmt --features color --no-default-features
$ cx add json --optional                     # only when a feature enables it
$ cx add plain --path ../plain --target plain::core --option PLAIN_TESTS=OFF
```

Which source to choose:

| The library is... | Use |
| --- | --- |
| in the configured registry | `cx add <name>`; find it with `cx search <text>`, check it with `cx info <name>`, and read how to use it with `cx info <name> --usage` |
| on GitHub or another git host | `--git <url>` with `--tag` (reproducible) rather than `--branch` |
| next to your project / a local fork | `--path` |
| installed by the OS (`apt`, `brew`) | `--system` (it never enters the lockfile); `--pkg-config <module>` when it ships only a `.pc` file (GTK, libdrm, most freedesktop libraries) |
| a vcpkg port | `--vcpkg` (cx runs `vcpkg install`; never in the lockfile) |
| a Conan package (ConanCenter, a company remote) | `--conan openssl/3.3.2` (`--remote acme`; pinned in `cx-conan.lock`, never in cx.lock) |
| an xmake-repo package | `--xmake "glfw 3.4"` (linked as `glfw::glfw`; pinned in `cx-xmake.lock`) |

A git or path dependency with a `cx.toml` is a cx package; one with only a
`CMakeLists.txt` is added with `add_subdirectory`. Without either, cx builds a
`configure` script (or `configure.ac`, through `autoreconf`) with make, or a
`SConstruct` with SCons, and links the static libraries they build:

```console
$ cx add zlib --git https://github.com/madler/zlib --tag v1.3.1 --build-system configure --lib z
$ cx add shout --path ../shout --lib build/shout    # SConstruct: libs are relative to its tree
$ cx add fmt --vcpkg --features color               # needs vcpkg: set VCPKG_ROOT
```

- `libs` default to the dependency name without `lib`; with configure they are
  in the install prefix's `lib/`, with SCons in its source tree (`build/shout`
  is `build/libshout.a`). `include-dirs` default to `include` (SCons: `.` when
  there is no `include/`).
- `options` are passed to `configure` (`--without-x`, `VAR=value`) or to
  SCons (`KEY=VALUE`).
- cx finds `make`, `autoreconf` and vcpkg (`VCPKG_ROOT`, then PATH) but never
  downloads them; for SCons it uses `scons` from PATH, else downloads SCons, and
  Python too if there is none (`tools.python`, `tools.scons`).
- vcpkg's triplet follows the target (`x64-linux`, `arm64-osx`,
  `x64-windows-static-md`); `VCPKG_DEFAULT_TRIPLET` overrides it.
- Conan and xmake: `options = ["no_deprecated=True"]` are the recipe's options
  (Conan `<name>/*:KEY=VALUE`) or xrepo configs; features add more with
  `"dep/KEY=VALUE"`. Conan's settings come from cx (os/arch, build_type,
  cppstd, a managed Clang) on top of a detected profile (`conan.profile` to
  choose one); Conan's home is `<cache>/conan` unless `CONAN_HOME` or
  `conan.home = "user"`. Commit `cx-conan.lock` and `cx-xmake.lock`;
  `cx update` re-pins. Warm builds run neither tool.
- "`zlib` may be linked twice: ... from the registry, and `zlib/1.3.1` from
  Conan": Conan or xrepo installs a library that cx also builds. Fix it with
  the line the warning suggests: a Conan or xmake dependency with an *exact*
  version in the root cx.toml (`zlib = { conan = "zlib/1.3.1" }`) replaces
  every other package's declaration of that name (their ranges must still
  contain the version). Ranges and platform-specific declarations don't
  override.
- Unused dependencies: `cx check --unused-deps` lists declared dependencies
  none of the files include; keep one with
  `[package.metadata.cx] used-dependencies = ["name"]`.

Scoped packages, `<scope>/<name>`, need quotes in `cx.toml`:
`"acme/zlib" = "^1.3"` (`cx add acme/zlib`). The target is `acme::zlib`, macros
start with `ACME_ZLIB_`, and features are written `"acme/zlib/simd"` and
`"dep:acme/zlib"`.

## Linking the right target

For cx packages and configure/SCons projects, cx links `<name>::<name>`
automatically. For plain CMake, system and vcpkg packages, cx guesses `<name>::<name>`, then `<name>`, then old-style
`<Name>_LIBRARIES`. If that fails, the error says so; set the target
explicitly: `--target nlohmann_json::nlohmann_json` (or `targets = [...]` in
cx.toml). Look for the right name in the dependency's CMakeLists.txt
(`add_library(...)` / `ALIAS`) or its `*Config.cmake`.

## Public, private and platform-specific dependencies

A library's dependencies are private: its users don't get their headers. If a
dependency's types or headers appear in the library's `include/` headers, mark
it `public = true` (`cx add NAME --public`); cx also treats it as public when
`include/` includes it, and warns to say so. "fatal error: <dep/x.h> not found"
in a *consumer* usually means a dependency should be public, or the consumer
should declare the dependency itself.

Dependencies for some platforms only go in `[target.'cfg(windows)'.dependencies]`
(`cx add NAME --platform 'cfg(windows)'`; also `cfg(unix)`, `target_os = "..."`,
`all/any/not`, or a triple). cx.lock covers every platform; `cx tree --target
<TRIPLE>` shows what a platform uses.

## The lockfile

- `cx.lock` pins every version, git commit and archive checksum. Commit it.
- Locked versions are reused until you run `cx update` (everything) or
  `cx update fmt spdlog` (just those). `--resolution=lowest` picks the oldest
  allowed versions, useful to test your minimum requirements.
- `--locked` (CI) fails if `cx.lock` would change, including when a locked
  package would now come from another registry or repository.
- `cx tree` shows what was chosen; `(*)` marks repeats. `cx why zlib` prints
  the shortest path from the root with each step's requirement;
  `cx why 'fmt[color]'` says which feature or declaration turned a feature
  on. `cx tree --invert zlib` (`--depth 1`: direct dependents) shows all
  dependents, `cx tree -e features` the features each edge enables.
- `cx outdated` lists registry dependencies with newer versions: `Compatible`
  is what `cx update` would pick, `Latest` may need a new requirement in
  `cx.toml` (`--depth N` for indirect ones). It never changes `cx.lock`.
- `cx upgrade` writes those versions back into `cx.toml` (`^10.1` ->
  `^10.2.1`, keeping the operator and comments), then updates `cx.lock`;
  `--incompatible` also crosses majors (`^1` -> `^2.0.0`), `--dry-run` only
  shows it, names limit it (`cx upgrade fmt`). Pins (`=1.2.3`) and bounded
  ranges change only when named. If the result doesn't resolve, cx.toml is
  restored. Never hand-edit requirements for this. `cx update --upgrade` is
  the same command.
- `cx update zlib --precise 1.3.1` locks one package (direct or not) at
  exactly that version, keeping the rest.

## Constraints and overrides (root only)

```toml
[resolver.constraints]   # narrows a transitive package's versions; never makes it a dependency
zlib = ">=1.3.1"         # e.g. to move past a bug or advisory in 1.3.0

[resolver.overrides]     # replaces every dependent's requirement on the package
spdlog = "^2"            # a dependency says ^1 but works with 2.x
```

Prefer these to adding a transitive package as a direct dependency just to
raise its floor. Only the root's (workspace root's) count; a changed
constraint makes `--locked` fail like any requirement change. Failure reports
name them (`` `[resolver.constraints] zlib` in cx.toml allows only ... ``),
and `cx tree` marks overridden edges `(overridden: ^2)`. Overrides change
versions only; a different source is `[patch]`'s job.

## Resolving as of a date (root only)

```toml
[resolver]
exclude-newer = "2026-11-01"   # ignore versions published after this (RFC 3339 or a date)
cooldown = "7d"                # ignore versions younger than this (s, m, h, d, w)
```

`cx update --exclude-newer 2026-11-01` answers "what did this resolve to
then?" (bisecting a dependency regression); `cx update fmt --cooldown 0`
takes a fresh release now. A cooldown never downgrades what `cx.lock` has.
Versions without a `published` date count as old enough. Reports say
`` `fmt` 11.1.0 is excluded (published ..., cooldown 7d) ``, and `cx
outdated` shows a `Held back` column. `SOURCE_DATE_EPOCH` pins "now".

## When resolution fails

cx explains the conflict PubGrub-style, for example:

```
Because every version of newapi depends on mathx ^2.0.0 and app depends on mathx ^1.0.0,
every version of newapi is incompatible with app.
So, because app depends on newapi, version solving failed.
```

Read it from the bottom up: the last line names your direct requirement that
can't be met; the lines above give the chain. Typical fixes, in order of
preference:

1. Widen your own requirement (`mathx = ">=1.0, <3"`) if your code works with
   both majors.
2. Pick a different version of the other package (`cx add newapi@^0.9`).
3. Override with a local or git copy: a `path` or `git` dependency in the
   *root* cx.toml overrides that package everywhere in the graph (registry
   ranges must still contain its version). A Conan or xmake dependency with
   an exact version overrides the same way.

"there are no versions of X" plus "is not in the registry" means the name is
wrong or the registry isn't configured; "no versions of X[feat]" means no
version has that feature.

## Registries

```toml
# .cx/config.toml (commit it) or ~/.config/cx/config.toml
[registries]
default = "https://registry.example.com/index"
internal = "https://cx.corp.example/index"
```

`$CX_REGISTRY` / `$CX_REGISTRY_<NAME>` override the files. Use
`registry = "internal"` on a dependency (or `cx add x --registry internal`). A
name is only ever looked up in its own registry. Private registries need a
token: `echo "$TOKEN" | cx login --registry internal`, or `CX_TOKEN_INTERNAL`
in CI. `cx config list` shows every setting and where it came from.

Behind a company proxy (Artifactory, Nexus, a static copy), keep the registry
and add a mirror, so `cx.lock` stays the same inside and outside:

```toml
[registries.default]
index = "https://index.cx.dev"
mirror = "https://artifacts.corp.example/cx/index"   # or CX_REGISTRY_MIRROR
```

cx never falls back to the registry when the mirror is down (it uses the cache
with a warning); the mirror only gets a token from `mirror-credential-provider`.

## Fixing a dependency without forking it

```toml
# your cx.toml (the workspace root's in a workspace)
[patch.zlib]
files = ["patches/zlib-fix.patch"]     # `git diff` output, relative to zlib's top directory

[patch.fmt]
path = "../fmt"                        # or git = "...", tag/branch/rev: swaps the source only
```

The patch applies to whichever version is resolved; `cx.lock` records its
SHA-256 (an edited patch fails `--locked`). "hunk #N ... doesn't apply" means
the dependency's version moved: check `cx tree -i zlib`. Patches can't change
the dependency's `cx.toml`, and only the root's `[patch]` counts.

## Offline and air-gapped builds

`cx fetch` downloads everything `cx.lock` names (every platform; `--tools` adds
the compiler and build tools), so a later `cx build --offline` works on the
same machine. For machines that never had the network, vendor instead:

- `--offline` (or `net.offline = true`) never touches the network; cached
  registry data and git clones are used, and anything missing is an error.
- A fully locked build with a warm cache makes no requests anyway.
- For machines with no network at all, vendor:
  ```console
  $ cx vendor                     # copies every locked dependency into vendor/
  $ mkdir -p .cx && printf '[source]\nvendor = "vendor"\n' >> .cx/config.toml
  ```
  Then builds need no network, cache or registry config. Edited vendored files
  are detected; to patch a dependency, use `[patch.<name>] files` (applied on
  top of the vendored copy) instead.

## Features of dependencies

`features = [...]` and `default-features = false` on the dependency, or in
your own `[features]`: `"fmt/color"` (turns on optional fmt), `"fmt?/color"`
(only if fmt is on anyway), `"plain/KEY=VALUE"` (CMake option of a plain CMake
dependency).

## Security checks

`cx audit --db <git url or dir>` checks `cx.lock` against advisories, and
the root's `[policy]` (allowed `licenses`, `unlicensed`, `sources` globs,
`deny = ["name@<req>"]`, `[[policy.exception]]` with `package`, `license` or
`source`, and `reason`; see the cx-ci skill); `--policy-only` skips advisories;
`cx verify` re-downloads locked packages and re-checks checksums and commits.
Signed registries: `[registries.default] index = "..."` plus
`keys = ["ed25519:..."]`.

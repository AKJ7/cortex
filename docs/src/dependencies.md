# Dependencies {#dependencies}

Every dependency has exactly one source:

```toml
[dependencies]
spdlog = "^1.14"                                                   # registry
fmt    = { git = "https://github.com/fmtlib/fmt", tag = "11.1.4" } # git
mylib  = { path = "../mylib" }                                     # local path
zlib   = { system = "ZLIB", version = "1.2" }                      # installed (find_package)
curl   = { vcpkg = true, package = "CURL" }                        # a vcpkg port
ssl    = { conan = "openssl/3.3.2", package = "OpenSSL" }          # a Conan package
glfw   = { xmake = "glfw 3.4" }                                    # an xmake (xrepo) package

[dev-dependencies]        # only for tests
doctest = "^2.4"
```

## Registry

A plain string, or a table with `version`, is a registry dependency.
Requirements are written the way Cargo writes them:

| Requirement | Means |
| --- | --- |
| `"1.2.3"`, `"^1.2.3"` | `>=1.2.3, <2.0.0` |
| `"^0.2.3"` | `>=0.2.3, <0.3.0` |
| `"~1.2.3"` | `>=1.2.3, <1.3.0` |
| `"=1.2.3"` | exactly 1.2.3 |
| `">=1.2, <1.5"` | both comparisons |
| `"1.*"`, `"*"` | any 1.x, anything |

`{ version = "^1", registry = "internal" }` uses a registry other than the
default one; see [Registries](registries.md). Pre-release versions such as
`2.0.0-beta.1` are only used when your requirement names one.

### Scoped packages

A package name may have a scope, `<scope>/<name>`, that says who publishes it
(see [Scoped packages](publishing.md#scoped-packages)):

```toml
[dependencies]
fmt = "^11"
"acme/zlib" = "^1.3"        # quotes: a TOML key with a `/` needs them
```

```console
$ cx add acme/zlib
```

- **Another package:** `acme/zlib` and `zlib` have nothing in common but the
  word. Registry, `git` and `path` dependencies can be scoped; names that
  other tools look up (`system`, `vcpkg`, `conan`, `xmake`) can't.
- **In code and CMake,** the `/` becomes `_`, or the namespace: the library is
  `acme::zlib`, headers are by convention in `include/acme/zlib/`, macros
  start with `ACME_ZLIB_` (`CX_FEATURE_ACME_ZLIB_SIMD`), and an installed
  library is found with `find_package(acme_zlib)`. `acme/zlib` and
  `acme_zlib` can therefore not be used in one build, and cx says so.
- **Features** of a scoped dependency are written `"acme/zlib/simd"`. An
  optional one is enabled with `"dep:acme/zlib"`, since `"acme/zlib"` alone
  reads as the feature `zlib` of `acme`.
- **Files** named after a package use a dot: `acme.zlib-1.3.0.tar.gz`,
  `target/doc/acme.zlib/`. Its program is named after the last part (`zlib`).
- **cx 1.6.0 or newer** is needed to read such a manifest.
- **To try it:** [`examples/36-scoped-packages`](https://github.com/AKJ7/cortex/tree/master/examples/36-scoped-packages).

## Git

```toml
fmt = { git = "https://github.com/fmtlib/fmt", tag = "11.1.4" }   # or branch = "...", rev = "..."
```

- **Which commit:** cx resolves the tag, branch or rev to a commit and records
  it in `cx.lock`. A branch dependency stays on that commit until you run
  `cx update`.
- **Where clones live:** in cx's cache, `~/.cache/cx` by default.
- **What is fetched:** only the commit that the tag, branch or default branch
  points at (`--depth 1`), so even a large repository takes seconds. A
  locked commit the branch has moved past is fetched by itself. A short
  `rev` (an abbreviated hash) can't be, so cx fetches the whole repository
  for it: write the full hash to avoid that.

## Local path

```toml
mylib = { path = "../mylib" }
```

The path is relative to `cx.toml`. Changes to the sources are picked up on
the next build.

## System

```toml
zlib    = { system = "ZLIB" }                                # find_package(ZLIB REQUIRED)
openssl = { system = "OpenSSL", version = "3.0", components = ["SSL"] }
threads = { system = true, package = "Threads" }
```

System packages are found by CMake at configure time. They don't take part in
version resolution.

### pkg-config

Many C libraries (GTK, libsoup, libdrm, most of what Linux distributions
package) ship only a pkg-config `.pc` file. Name the module with
`pkg-config`, and cx finds it with pkg-config instead of `find_package`:

```toml
libpng = { system = true, pkg-config = "libpng16", version = "1.6" }
gtk    = { system = true, pkg-config = "gtk4", version = ">=4.10" }
```

- **`version`** uses cx's [requirement syntax](#registry): `"1.6"` means
  `>=1.6.0, <2.0.0`. The lower bound is passed to pkg-config, and the upper
  one is checked against the version pkg-config finds, so a wrong version
  fails at configure time with both in the message. A requirement must be
  one range (`"<1 || >2"` can't be checked).
- **Linking:** the module's compile and link flags come with it, under the
  same [public and private](#public-and-private-dependencies) rules as
  other dependencies; `targets` isn't needed.
- **The program:** `pkg-config` or `pkgconf` from `PATH` (or `tools.pkg-config`,
  see [External tools](external-tools.md)); cx never downloads it. Set
  `PKG_CONFIG_PATH` for `.pc` files in other places.
- **Cross-compiling:** with `--target` and a sysroot, cx points
  `PKG_CONFIG_SYSROOT_DIR` and `PKG_CONFIG_LIBDIR` at the sysroot, so the
  host's `.pc` files aren't picked up by accident (unless you set
  `PKG_CONFIG_LIBDIR` yourself).
- `pkg-config` doesn't take `package` or `components`, which are
  `find_package`'s. `cx install --lib` writes [a `.pc` file](installing.md#pkg-config-files)
  for the library, too.
- The repository's
  [`examples/20-pkg-config`](https://github.com/AKJ7/cortex/tree/master/examples/20-pkg-config)
  uses zlib this way and installs its own `.pc` file.

## vcpkg

```toml
fmt  = { vcpkg = true }                                   # the port `fmt`, find_package(fmt)
zlib = { vcpkg = "zlib", package = "ZLIB" }               # find_package(ZLIB)
curl = { vcpkg = true, package = "CURL", features = ["http2"], default-features = false }
```

A vcpkg dependency is a port that [vcpkg](https://vcpkg.io) builds and
installs; cx then finds it with `find_package()`, like a system package
(`package`, `version` and `components` mean the same). `features` and
`default-features` are the *port's* features. `cx add fmt --vcpkg` writes
the first line.

- **Installing:** before configuring, cx writes a `vcpkg.json` with every
  vcpkg dependency of the build (`target/cx/vcpkg/<triplet>/`) and runs
  `vcpkg install` in manifest mode into `target/vcpkg/<triplet>/`. It runs
  vcpkg again only when the ports, their features or the triplet change, so
  later builds (and `--offline` ones) don't touch the network.
- **Finding vcpkg:** `$VCPKG_ROOT/vcpkg`, then `vcpkg` in PATH, or
  `tools.vcpkg` (see [External tools](external-tools.md)). cx doesn't download
  vcpkg.
- **Triplets:** the platform you build for decides it: `x64-linux`,
  `arm64-osx`, `x64-windows-static-md`, `x64-mingw-static`, ... (with
  `--target`, the target's). `VCPKG_DEFAULT_TRIPLET` overrides it, and
  `VCPKG_DEFAULT_HOST_TRIPLET` for the host build of
  [build-dependencies](build-scripts.md#tools-from-packages-build-dependencies).
  Another triplet is another install, and starts a fresh CMake cache.
- **Versions** are vcpkg's: the ports of your vcpkg checkout. vcpkg packages
  don't take part in version resolution and are never in `cx.lock`. A
  library published to a registry can declare vcpkg dependencies; they are
  installed for whoever builds it.

## Conan

```toml
openssl = { conan = "openssl/3.3.2", options = ["no_deprecated=True"], package = "OpenSSL" }
boost   = { conan = "boost/[>=1.83 <1.87]", components = ["filesystem"], package = "Boost" }
inhouse = { conan = "inhouse/2.1.0@acme/stable", remote = "acme" }
zlib    = { conan = true, version = "1.3.1" }   # the Conan package `zlib`
```

A Conan dependency is a package from [ConanCenter](https://conan.io/center)
or one of your Conan remotes, which Conan 2 installs; cx then finds it with
`find_package()` (`package`, `components` and `targets` mean the same as for
vcpkg). The repository's
[`examples/27-conan-xmake`](https://github.com/AKJ7/cortex/tree/master/examples/27-conan-xmake)
uses a Conan and an xmake package. `conan` is a reference, `name/version[@user/channel]`, with Conan's
version ranges written as Conan writes them, or `true` for the dependency's
name at any version (or at `version`). `cx add openssl --conan openssl/3.3.2`
writes the first line.

- **Options** are the recipe's: `KEY=VALUE` becomes `-o <name>/*:KEY=VALUE`,
  and an option with its own pattern (`*:fPIC=True`) is passed as written.
  Features set more with `"openssl/KEY=VALUE"`. Every package is static
  (`*:shared=False`), as every dependency is.
- **Installing:** before configuring, cx writes one `conanfile.txt` for the
  build into `target/conan/<profile>/` (generator `CMakeDeps`, never
  `CMakeToolchain`, which would fight `[toolchain]`) and runs `conan install
  --build=missing`. The settings start from a profile Conan detects for the
  compilers cx builds with (or `conan.profile`), plus what cx knows: `os` and
  `arch` from the platform (`--target`), `build_type` from the profile's
  CMake build type, `compiler.cppstd` from `package.standard`, and
  `compiler`/`compiler.version` for a [managed Clang](toolchains.md).
- **Remotes:** `remote` names one of your Conan remotes; `conan.remotes` in
  the [configuration](configuration.md) limits them for the whole build.
  Conan applies remotes to the whole install, so cx passes `-r` only when
  every package can come from the named ones. Credentials stay in Conan
  (`conan remote login`); cx never reads them.
- **Conan's home:** `CONAN_HOME` if you set it, else `<cache>/conan` (cache
  kind `conan`), so your own Conan setup is never changed; `conan.home =
  "user"` shares Conan's own home with your other projects.
- **Versions** are pinned in `cx-conan.lock` next to `cx.lock` (Conan's own
  lockfile, with recipe revisions): commit it. Builds install from it;
  `cx update` forgets the pins; `--locked` fails when the packages aren't in
  it.
- **Conan itself:** `tools.conan` (default `auto`: `conan` in PATH if it's
  Conan 2, else the pinned Conan 2 release cx downloads; Conan 1 is never
  used; see
  [External tools](external-tools.md)).

## xmake

```toml
glfw   = { xmake = "glfw 3.4", options = ["wayland=true"] }
raylib = { xmake = true, version = "5.x" }    # the xrepo package `raylib`
```

An xmake dependency is a package from [xmake-repo](https://xrepo.xmake.io),
which `xrepo` installs. xrepo writes no CMake package files, so cx reads
`xrepo fetch --json` and defines an imported target `<name>::<name>` with its
include directories, link directories, libraries and defines. `xmake` is an
xrepo spec, `"name version"`, or `true` for the dependency's name (and
`version`, if given). `cx add glfw --xmake "glfw 3.4"` writes the first line.

- **Options** are the package's configs (`--configs=wayland=true`); features
  set more with `"glfw/KEY=VALUE"`.
- **Installing:** `xrepo install` with `-p`/`-a` from the platform, `-m
  debug` for the CMake build type `Debug` (else `release`), `-k static`, and
  `--toolchain=clang` for a managed Clang. The targets go to
  `target/xmake/<profile>/cx-xrepo.cmake`.
- **Versions:** xrepo has no lockfile, so cx keeps `cx-xmake.lock` (each
  package's spec, configs and the version xrepo resolved) and installs those
  exact versions afterwards. Commit it; `cx update` forgets the pins;
  `--locked` fails when it would change.
- **xmake itself:** `tools.xmake` (default `auto`: `xmake` in PATH, else the
  pinned release; cx runs xrepo as `xmake lua private.xrepo`).

What Conan and xmake packages have in common:

- **Outside the solver,** like vcpkg packages: Conan and xrepo resolve their
  own graphs, they never enter `cx.lock`, and `cx tree` shows them as leaves.
  When several packages declare one, the declarations must be the same
  reference or spec; their options are combined. Registry packages may
  declare them; they're read from the package's `cx.toml`.
- **The same library twice:** because Conan and xrepo resolve on their own,
  a library can reach the build both from them and from another source, for
  example a registry `zlib` and the `zlib` Conan installs for `openssl`.
  After installing, cx compares the packages in `cx-conan.lock` (all of
  Conan's, transitive ones included) and `cx-xmake.lock` (the declared
  packages; xrepo doesn't name its dependencies) with the rest of the build,
  and warns about every name in both, ignoring case and `-`/`_` (a package's
  [`links`](#one-copy-of-a-native-library) counts as a name of it):

  ```text
  warning: `zlib` may be linked twice: `zlib` 1.3.0 from the registry, and `zlib/1.3.1` from Conan (in `cx-conan.lock`); [...] add `zlib = { conan = "zlib/1.3.1" }` to the root's cx.toml
  ```

  The check is only a warning, never a failed build: Conan's lockfile may
  also list packages that only other platforms or profiles install.
- **Overriding cx's packages:** a Conan or xmake dependency with an exact
  version in **your own** `cx.toml` replaces every other package's
  declaration of that name, like a [`git` or `path`
  override](#overriding-a-registry-package):

  ```toml
  zlib = { conan = "zlib/1.3.1" }   # every package that needs zlib now uses Conan's
  ```

  Other packages' requirements must still contain the version (`^1.3` here),
  otherwise resolution fails and says which declaration decided it. The
  package stays out of `cx.lock`, and the packages that needed it link the
  Conan or xmake package instead. The version must be exact: `1.3.1`, or
  `3.4` (read as `3.4.0`). Ranges (`[>=1.3 <2]`, `5.x`), versions semver
  can't express (`cci.20230101`) and declarations under
  `[target.<platform>.dependencies]` don't override, and declaring one of
  those next to a cx package of the same name is an error. Workspaces have no
  such override: their root lists only members.
- **Stamps:** a build runs Conan or xrepo again only when the tool, the
  settings, the packages, their options or the lockfile changed. A warm build
  makes no requests and works `--offline`; a cold `--offline` build fails,
  naming the packages to install.
- **Limits:** `cx vendor` can't vendor them (it says which it skipped), the
  artifact cache never stores anything that depends on them, and `cx install
  --lib` uses `find_dependency()` for Conan packages but can't export a
  library that links an xmake one. `cx sbom` lists them as
  `pkg:conan/<name>@<version>` and `pkg:generic/<name>`. In
  [`cx cmake-provider`](importing.md#keeping-your-cmakeliststxt) builds they
  are installed as `Release`.

## cx packages and plain CMake projects

A git, path or registry dependency is either:

- **a cx package** (it has a `cx.toml`): cx builds it and resolves *its*
  dependencies too
- **any CMake project:** cx adds it with `add_subdirectory`

### Linking

cx links the dependency's CMake target. Without `targets`, it tries
`<name>::<name>`, then `<name>`, then old-style `<Name>_LIBRARIES` variables.
When the guess is wrong, say which targets to link:

```toml
fmt = { git = "https://github.com/fmtlib/fmt", tag = "11.1.4", targets = ["fmt::fmt"] }
```

`options` sets CMake cache variables before the project is added:

```toml
spdlog = { git = "https://github.com/gabime/spdlog", tag = "v1.15.0", options = ["SPDLOG_FMT_EXTERNAL=ON"] }
```

### Public and private dependencies

A library's dependencies are **private** by default: the library is compiled
and linked with them, but packages that use the library don't get their
headers. A dependency that is part of the library's interface, because its
public headers include the dependency's headers or use its types, is
**public**:

```toml
[dependencies]
fmt = "^11"                                          # used only in src/: private
expected-lite = { version = "^0.8", public = true }  # its types appear in include/
```

Private dependencies keep downstream include paths short and catch code that
includes a header it never declared a dependency on. A static library's
private dependencies are still linked into programs that use it.

When `public` isn't set, cx looks at the package's own `include/` headers. If
one of them includes a header of the dependency, the dependency is treated as
public, and cx warns the package's author to say so:

```text
warning: `include/outer/outer.hpp` includes `<inner/inner.hpp>` from `inner`, so `inner` is linked as a public dependency; ...
```

Set `public = false` to keep such a dependency private anyway. The package's
own binaries, tests, examples and benches always get every dependency.
Header-only (`INTERFACE`) libraries pass all of their dependencies on. `cx add
--public` writes `public = true`.

### One copy of a native library

Two packages with different names can bring the same C library, for example
`zlib` and `zlib-ng`, or a package that bundles its own copy. Linked into one
program, the copies clash at link time or, worse, mix silently. A package says
which library it provides with `links`:

```toml
[lib]
links = "z"        # by convention the name after `-l`: libz
```

After resolving, cx refuses a build with two packages that say the same, and
names both and how they got there:

```text
error: `z` may be linked twice: `zlib` 1.3.1 from the registry (app -> png -> zlib), and `zlib-ng` 2.2.4 from the registry (app -> zlib-ng); two copies of a library in one program can fail to link or misbehave; they all say `links = "z"`, so keep only one of them
```

- **Sources without a `cx.toml`** (system, vcpkg, Conan, xmake and plain CMake
  dependencies) get it on their declaration:
  `zlib = { system = "ZLIB", links = "z" }`. A package's own `[lib] links`
  wins over it.
- **What counts as one build:** everything the project's programs link,
  dev-dependencies included. Build-dependencies run on the host and are checked
  on their own, so a generator may use another copy.
- **Workspaces** are resolved as one graph, so two members can't use different
  providers either.
- **Published packages** carry `links` in their index entry, and
  [`cx info`](reference/commands.md#cx-info) shows it.
- **Conan's and xmake's packages** are compared with it as well, as a
  [warning](#xmake).

### Versions of plain CMake projects

A plain CMake project has no version cx can read, so it counts as `0.0.0`.
If registry packages require a version of it, declare the version the source
provides:

```toml
fmt = { git = "https://github.com/me/fmt-fork", branch = "fix", version = "11.1.4" }
```

## Projects built with configure or SCons

A git or path dependency with neither a `cx.toml` nor a `CMakeLists.txt` is
built with its own build system:

- **configure:** a `configure` script, or a `configure.ac` (cx runs
  `autoreconf --install` first, which needs Autoconf, Automake and Libtool).
  cx runs `configure --prefix=... --disable-shared --enable-static --with-pic`,
  then `make` and `make install` into the build directory.
- **SCons:** an `SConstruct`. cx runs `scons` in the project's directory.

```toml
zlib  = { git = "https://github.com/madler/zlib", tag = "v1.3.1", build-system = "configure", libs = ["z"] }
shout = { path = "../shout", libs = ["build/shout"], include-dirs = ["include"] }   # SConstruct
```

- **Which build system:** `build-system = "cmake"`, `"configure"` or
  `"scons"` picks one when a project has several (zlib has both a
  `CMakeLists.txt` and a `configure`). Without it, cx takes the first of
  CMakeLists.txt, configure (or configure.ac) and SConstruct.
- **Libraries:** `libs` lists the static libraries the project builds, as
  `[<dir>/]<name>`: `z` is `libz.a` (`z.lib` with MSVC), and a name with
  `.a` or `.lib` is taken as it is. With configure, they are relative to the
  install prefix's `lib/`; with SCons, to the project's directory. The
  default is the dependency's name without a `lib` prefix (`libpng` is
  `png`).
- **Headers:** `include-dirs`, relative to the install prefix (configure,
  default `include`) or the project's directory (SCons, default `include`,
  or the top directory when there is no `include/`).
- **Options:** `options` are passed on as they are: to `configure`
  (`["--without-zlib", "CFLAGS=-O3"]`) or to `scons` (`["MODE=release"]`).
  Features of your package can add more with `"dep/KEY=VALUE"`.
- **Toolchain:** the build gets the compilers CMake found (`CC`, `CXX`, `AR`,
  `RANLIB` in its environment). With `--target`, configure also gets
  `--host=<triple>`. An SConstruct has to read `CC` from the environment
  itself (`Environment(CC=os.environ["CC"])`).
- **Linking:** cx wraps the libraries in the target `<name>::<name>` and
  links it like any other dependency, public or private.
- **When it builds:** at build time, in a copy of the sources under
  `cx_foreign/` of the build tree (`target/<profile>/cx-ninja/cmake-deps/build/`, or
  `target/<profile>/build/` with the CMake backend). A path dependency's changed sources
  are copied and built again on every build; after changing its configure
  script, run `cx clean`. Their output goes to log files, which are printed
  when the build fails.
- **Tools:** cx finds `make` and `autoreconf` in PATH (`tools.make`,
  `tools.autoreconf`), and never downloads them. For SCons, it uses `scons`
  from PATH; when there is none, it downloads SCons, and Python too if there
  is no Python 3.7 or newer in PATH (`tools.scons`, `tools.python`; see
  [External tools](external-tools.md)).

Like plain CMake projects, they count as version `0.0.0` unless they declare
`version`, and `cx install --lib` can't bundle them.

## Platform-specific dependencies

Dependencies under `[target.<platform>.dependencies]` are only used when
building for a platform that `<platform>` applies to:

```toml
[target.'cfg(windows)'.dependencies]
wil = "^1.0"

[target.'cfg(unix)'.dependencies]
threads = { system = "Threads", targets = ["Threads::Threads"] }

[target.'cfg(all(target_os = "linux", not(target_env = "musl")))'.dev-dependencies]
libunwind = { system = true }

[target.aarch64-linux-gnu.dependencies]   # an exact target triple
neon-helpers = "^2"
```

The platform is the `--target` triple, or the machine cx runs on. Conditions
use these keys, combined with `all(...)`, `any(...)` and `not(...)`:

| Condition | Values |
| --- | --- |
| `unix`, `windows` | the platform family |
| `target_os` | `"linux"`, `"macos"`, `"windows"`, `"android"`, `"ios"`, `"freebsd"`, ... |
| `target_arch` | `"x86_64"`, `"aarch64"`, `"x86"`, `"arm"`, `"riscv64"`, ... |
| `target_env` | `"gnu"`, `"musl"`, `"msvc"`, or `""` |
| `target_vendor` | `"pc"`, `"apple"`, `"unknown"`, ... |
| `target_family` | `"unix"`, `"windows"` |

Version resolution considers every platform's dependencies, so `cx.lock` is
the same on every machine. The dependencies of other platforms are resolved
(and git or path sources looked at) but never built. `cx vendor` copies them
all. `cx tree --target <TRIPLE>` shows what a platform uses (`cx why <NAME>`
says when a locked package is only used on other platforms), and `cx add
--platform 'cfg(windows)'` adds to a platform's section.

A dependency is declared in one section only: it can't be both in
`[dependencies]` and in a `[target.*]` section, or in two `[target.*]`
sections. Conditions about the compiler (as opposed to the platform) aren't
supported; use `build.cmake` for those.

## Language standards

Registry entries record the language standard of each version (`standard`,
taken from the package's `cx.toml` when it is published). When a newer
version of a dependency needs a newer standard than your package uses,
resolution prefers an older version that still fits:

```toml
[package]
standard = 17

[resolver]
incompatible-standards = "fallback"   # the default
# "deny":  never pick such a version; the failure report says why
# "allow": ignore standards
max-standard = 20                     # accept dependencies up to C++20 (default: package.standard)
```

- **`fallback`** picks the newest allowed version that fits. If none does,
  it picks as usual and warns: `` `fmt` 12.0.0 needs C++23, but this package
  uses C++17 ``. A locked version is kept either way.
- **`deny`** leaves such versions out (unless `cx.lock` pins one).
- **Only the same language counts:** a C library's C standard never limits a
  C++ package. Index entries without `standard` (older ones, plain CMake
  packages) always fit. Git and path dependencies are never left out; cx
  only warns about them.
- **What counts is what the headers need.** A library that compiles as C++23
  but whose public headers work in C++17 says so with
  `package.interface-standard = 17`; its index entry records it, and
  resolution and the warning compare that instead of `standard`. See
  [Languages and standards](package-layout.md#languages-and-standards).
- **Workspaces** compare against the newest standard any member uses, and
  take `[resolver]` from the workspace's root `cx.toml`.

`cx.lock` doesn't depend on your compiler, only on the manifests.

## Versions that need a newer cx

Index entries also record `cx-version`, the oldest cx that can build a
version (see [cx.toml](reference/manifest.md#minimum-cx-version)). Versions
that need a newer cx than the one running are handled the same way:

```toml
[resolver]
incompatible-cx-versions = "fallback"   # the default: prefer a version this cx can build
# "deny":  never pick them; the failure report says why
# "allow": ignore cx-version
```

With `fallback`, a version that needs a newer cx is only picked when nothing
else fits, and then building it stops with `` `fmt` needs cx 1.3 or newer
(this is cx 1.2.0) ``. Unlike standards, `deny` leaves such versions out even
when `cx.lock` pins one, since this cx can't build it anyway.

## Overriding a registry package

A git or path dependency in **your own** `cx.toml` replaces that package
everywhere in the dependency graph. That's the way to try a local fork:

```toml
fmt = { path = "../fmt" }    # every package that needs fmt now uses ../fmt
```

The override's version must still satisfy what other packages require,
otherwise resolution fails with an explanation. A [Conan or xmake
dependency](#conan) with an exact version overrides in the same way. Apart
from root overrides, every declaration of a name must use the same source.

## Constraints and overrides

Your own `cx.toml` controls more than your own requirements. `[resolver]` has
two tables for the packages below them:

```toml
[resolver.constraints]      # narrows a package's versions if anything needs it; never adds it
zlib = ">=1.3.1"

[resolver.overrides]        # replaces what every dependent asks for
spdlog = "^2"
```

- **Constraints** are for a transitive dependency with a known bug (or an
  advisory) in 1.3.0: every version outside the constraint is ruled out
  wherever the package is used, but a constraint never makes it a dependency,
  so it isn't linked into your package.
- **Overrides** are for a dependency whose requirement is wrong (it says `^1`
  but works with 2.x): every edge to that package, yours and transitive ones,
  asks for the override instead. They change only versions of registry
  dependencies; to change a source, use [`[patch]`](#patching-a-dependency).
  `cx tree` and `cx why` mark overridden edges with `(overridden: ^2)`.
- **Only the root's** (a workspace root's, for every member) count; a
  dependency's `[resolver]` tables are ignored, and `cx package` notes that
  they won't apply to its users.
- **`cx.lock`** doesn't record them, but they change what's valid:
  `--locked` fails when the locked versions don't fit a new constraint, like
  any other change to the requirements.
- **To try them:** [`examples/33-upgrade-and-resolver`](https://github.com/AKJ7/cortex/tree/master/examples/33-upgrade-and-resolver)
  has an override, a constraint, `--precise` and `cx upgrade` against a
  registry kept in the example.
- **Failure reports** name them, so the cause reads as such:
  `` `[resolver.constraints] zlib` in cx.toml allows only zlib >=1.3.1 `` and
  `` app depends on spdlog ^2 (set by `[resolver.overrides] spdlog` in cx.toml) ``.

## Resolving as of a date

Registry entries record when each version was published (`published`). Two
`[resolver]` settings use it:

```toml
[resolver]
exclude-newer = "2026-11-01"    # ignore versions published after this (RFC 3339, or a date: midnight UTC)
cooldown = "7d"                 # ignore versions younger than this: s, m, h, d or w
```

```console
$ cx update --exclude-newer 2026-11-01      # what would this have resolved to then?
$ cx update fmt --cooldown 0                # take the new fmt now
```

- **`exclude-newer`** answers "what would this have resolved to last
  month?": for bisecting a regression to a dependency release, or for
  rebuilding an old project whose `cx.lock` was lost.
- **`cooldown`** delays upgrades until a release has been out for a while.
  Most broken or malicious releases are found and yanked within days, so a
  short cooldown is cheap insurance. "Now" is the system clock, or
  `SOURCE_DATE_EPOCH` when it's set, so a CI run can pin it.
- **They only delay upgrades:** a version `cx.lock` pins is always kept, and
  `cx update` keeps the versions `cx.lock` already has as candidates, so a
  cooldown never downgrades anything. `exclude-newer` can go further back
  than `cx.lock` with `cx update`.
- **`--exclude-newer` and `--cooldown`** on `cx update` replace the
  `[resolver]` values for that run (`--cooldown 0` turns the cooldown off).
- **Versions without a date** (older index entries, seed indexes) count as
  old enough; with `exclude-newer`, cx notes which packages it couldn't
  judge.
- **Failure reports** say why a version is missing: `` `fmt` 11.1.0 is
  excluded (published 2026-11-30T12:00:00Z, cooldown 7d) ``.
- **`cx outdated`** shows a *Held back* column with the newest version they
  leave out.
- **Only the root's** (a workspace root's) count, like the other `[resolver]`
  settings. Neither goes into `cx.lock`.

`cx publish` records the time in a static index; `cx-registry` sets it
itself when it accepts an upload and ignores a time the client sent. Signed
indexes cover it, so a mirror can't make a version look older.

## Upgrading requirements

`cx update` moves `cx.lock` within the requirements in `cx.toml`; `cx
outdated` shows what's newer. `cx upgrade` writes the newer versions back:

```console
$ cx upgrade                    # raise every requirement to the newest compatible release
$ cx upgrade fmt spdlog         # just these
$ cx upgrade --incompatible     # also cross major versions (^10 -> ^11)
$ cx upgrade --dry-run          # show what would change, change nothing
$ cx update --upgrade           # the same as `cx upgrade` (also with --incompatible, --dry-run)
   Upgrading fmt ^10.1 -> ^10.2.1
   Upgrading spdlog ^1.12 -> ^1.14.1
        Note 1 incompatible upgrade not applied (zlib ^1.2 -> ^2.0.0); use --incompatible
```

- **The versions** are `cx outdated`'s: the compatible one is what `cx
  update` would pick, the latest is the newest release that isn't yanked (or a
  pre-release, unless one is in use). The two commands never disagree.
- **The operator stays:** `^`, `~`, `>=` and bare versions keep theirs with
  the new version as their lower bound. Pinned requirements (`=1.2.3`) and
  ones with an upper bound (`<2`, `>=1, <2`) are left alone unless named;
  wildcards (`*`) never change.
- **All registry dependencies:** normal, dev-, build- and platform-specific
  ones. In a workspace, `[workspace.dependencies]` and every member's own;
  `-p` limits it to one member (and the workspace dependencies it uses). Git
  dependencies get a note: change their `tag` or `rev` by hand. Path and
  system dependencies have no versions to raise.
- **Edits keep the file:** only the version string changes, so comments and
  layout stay. Then cx resolves again and updates `cx.lock`; if that fails
  (another package still needs `^10`), every `cx.toml` is restored byte for
  byte and the error is the solver's report, as with `cx add`.
- **`--locked`** is an error: the command exists to change both files.

## Patching a dependency

A bug in a dependency, or a missing `#include <cstdint>` that only a newer
compiler complains about, can be fixed without forking the package or
waiting for a release. `[patch.<name>]` in your `cx.toml` changes a
dependency wherever it is in the graph:

```toml
[patch.zlib]
files = ["patches/zlib-fix-overflow.patch"]   # unified diffs, applied in order

[patch.fmt]
path = "../fmt"                               # use this source instead

[patch.spdlog]
git = "https://github.com/acme/spdlog"        # or a fork (tag, branch or rev),
branch = "fix-msvc"                           # with `files` on top if needed
```

- **`files`** are unified diffs, as `git diff` or `diff -u` write them,
  relative to the package's top directory. They apply to whichever version
  the solver picks; the version doesn't change. Write one by changing a copy
  of the sources (`cx metadata` says where they are) and running `git diff`.
- **`path` / `git`** replace the source like an override, but the package
  doesn't become a dependency of yours: it is only used where something
  already depends on it. Its version must still satisfy every requirement on
  it.
- **Locked:** each patched package's `cx.lock` entry gets
  `patches = ["sha256:…"]`, so an edited patch file is a lockfile change that
  `--locked` refuses. Line endings from a checkout don't count: a patch
  file that git converted to CRLF (`core.autocrlf`, the default on Windows) has
  the same hash and applies the same way.
- **Exact:** a hunk applies only where its context matches; it may have
  moved, but cx never applies one "with fuzz". A patch that doesn't apply
  fails the build with the patch file, the hunk, the line, and a hint that
  the dependency's version may have changed (`cx tree -i <name>`). Binary
  patches aren't supported, and no `patch` program is needed.
- **Where:** the pristine sources stay as they are (their checksums are
  checked as always, and a [vendor directory](vendoring.md) keeps its own);
  the patched copy is kept in `<cache>/patched/` and reused. A patch may not
  change the package's `cx.toml`, because dependencies are resolved before
  patches apply: use a fork with `git` for that. A path dependency can't be
  patched with `files`: edit it.
- **Only the root counts**, like Cargo's `[patch]`: in a workspace, the
  root's `cx.toml`. `cx package` leaves `[patch]` out of the archive and warns
  that its users get the unpatched dependencies. A `[patch]` for a name
  nothing depends on gets a warning.
- **Compiled dependencies** in the [artifact cache](build-cache.md) include
  the patches in their identity, so a patched build never reuses an unpatched
  one.

The repository's
[`examples/19-mirror-and-patch`](https://github.com/AKJ7/cortex/tree/master/examples/19-mirror-and-patch)
fixes a bug in a registry package with a patch written by `git diff`.

## When resolution fails

cx explains the chain of requirements that makes a solution impossible:

```
error: failed to resolve dependencies

  Because every version of newapi depends on mathx ^2.0.0 and app depends on mathx ^1.0.0, every version of newapi is incompatible with app.
  So, because app depends on newapi, version solving failed.
```

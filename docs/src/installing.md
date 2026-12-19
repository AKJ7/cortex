# Installing and CMake export {#installing}

`cx install` builds a package in release mode and installs it into a prefix.
With `--lib`, it also installs the library with a CMake package config, so
plain CMake projects can use a cx package.

```console
$ cx install                                    # this package's binaries into ~/.local/bin
$ cx install --git https://github.com/me/tool --tag v1.0
$ cx install --path ../tool
$ cx install mytool@^1                          # from the registry (or --registry NAME)
$ cx install --lib --root /usr/local            # also the library, its headers and CMake config
$ cx uninstall mytool
```

- **The prefix:** `--root <DIR>`, else `CX_INSTALL_ROOT`, else `~/.local`
  (`%LOCALAPPDATA%\cx\install` on Windows). Binaries go to `<root>/bin`;
  cx notes when that isn't in `PATH`.
- **The build:** the `release` profile, unless `--profile` or `--debug` say
  otherwise. Packages from git or a registry are built in a copy under the
  cache, with `--locked` when they ship a `cx.lock`. In a workspace, pick the
  member with `-p`.
- **Tracking:** every installed file is recorded in
  `<root>/.cx-installed.toml`. `cx uninstall` removes exactly those files
  (and directories left empty). Installing a package again replaces its
  files and removes the ones the new version doesn't have.
- **Shared libraries:** a package whose library is `shared` installs it with
  its binaries, which find it in `<root>/lib`.
- **Resources:** the [`[[resource]]` files](package-layout.md#resources) the
  binaries read go to `<root>/share/<package>/`, where `resource_dir()` finds
  them.

## Running a tool without installing it

`cx x` runs a registry package's program once, without putting anything on
`PATH`, as `uvx` does:

```console
$ cx x protoc-gen-foo@2 -- --help         # build (or reuse) and run
$ cx x --from mytools mytool -- args      # a program whose name differs from its package
$ cx x --build fmt-tool                   # from source even when a prebuilt binary exists
```

- **The build** is a `release` build of the newest matching version (with
  its `cx.lock`, when it ships one), made once in
  `<cache>/runs/<name>-<version>-<hash>/`; later calls run it directly. The
  index's cached copy answers which version that is, so a warm cache makes
  no requests (`--refresh` reads the index again). `--profile` and the
  feature options make a separate build.
- **The program:** the one named after the package (with `--from`, the one
  named), or the package's only one. Its exit code is `cx x`'s.
- **Cache:** the `runs` kind of [`cx cache`](build-cache.md#cleaning-up-the-cache);
  `cx cache gc` removes entries unused for 90 days.

## Prebuilt binaries

A registry can offer prebuilt archives of a version's programs, built by
the publisher with [`cx dist`](distributing.md) and published with
`cx publish --binaries target/dist`. `cx install NAME` and `cx x NAME` then
download one instead of compiling:

- **When:** the index has a binary for this machine (its platform, such as
  `linux-x86_64`, else a target triple that runs on it; on Linux a static
  `musl` one first), and nothing but the defaults was asked for: no
  features, `--profile`, `--debug` or `--lib`. `--build` always builds
  from source.
- **Trust:** the archive's SHA-256 is in the index entry, so with a
  [signed index](security.md#signed-indexes) it is as trusted as the source archive. That
  the binary matches the source is the publisher's word; [reproducible
  builds](profiles.md#reproducible-builds) make it checkable.
- **Installed files** are the programs, in `<root>/bin`, recorded like
  any other install.

## Using a cx library from plain CMake

```console
$ cx install --lib --root "$HOME/prefix"
```

```cmake
# a plain CMake project
find_package(mylib CONFIG REQUIRED)   # with CMAKE_PREFIX_PATH=$HOME/prefix
target_link_libraries(app PRIVATE mylib::mylib)
```

`--lib` installs:

| Path | Contents |
| --- | --- |
| `lib/libmylib.a` (or `.so`, `.dylib`, `.lib`/`.dll`) | the library |
| `include/mylib/...` | its public headers, and `mylib/export.hpp` |
| `lib/cmake/mylib/mylibConfig.cmake`, `mylibConfigVersion.cmake`, `mylib-targets*.cmake` | the CMake package: target `mylib::mylib`, same-major-version compatibility |
| `lib/pkgconfig/mylib.pc` | the same library for pkg-config users (Meson, autotools, Makefiles) |

- **cx dependencies are bundled:** their libraries and headers are installed
  too, because nothing else would find them.
- **System dependencies** become `find_dependency()` calls in the config file
  ([pkg-config ones](dependencies.md#pkg-config) are found with pkg-config
  again).
- **Plain CMake dependencies** can't be bundled; `cx install --lib` fails and
  names them.
- **The same names as inside cx:** the target is `<name>::<name>`, and the
  feature macros and `<ID>_EXPORT` work as in a cx build.

## pkg-config files

`<libdir>/pkgconfig/<name>.pc` describes the same library for builds that
don't use CMake:

```console
$ PKG_CONFIG_PATH=$HOME/prefix/lib/pkgconfig pkg-config --cflags --libs mylib
-I/home/me/prefix/lib/pkgconfig/../../include -DMYLIB_STATIC_DEFINE -L/home/me/prefix/lib/pkgconfig/../../lib -lmylib
```

- **Paths are relative** to the `.pc` file (`${pcfiledir}`), so the installed
  tree can be moved.
- **Requires:** the library's [pkg-config dependencies](dependencies.md#pkg-config),
  public ones in `Requires` and private ones in `Requires.private`, with their
  lower version bounds.
- **Static libraries** add `<ID>_STATIC_DEFINE` to `Cflags` (as the CMake
  target does), and the bundled cx dependencies to `Libs.private`.
- Other system dependencies (found with `find_package`) can't be described in
  a `.pc` file and are left out; CMake users get them through the package
  config.

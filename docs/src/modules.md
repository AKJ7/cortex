# C++20 modules {#modules}

A package's library can consist of, or include, C++20 module interface units:

```
src/geom.cppm          export module geom;
src/detail/shapes.ixx  also .mpp, .cxxm and .c++m
```

```cpp
// in a package that depends on it
import geom;
int main() { return geom::area(6, 7); }
```

- **Module units** in `src/` (any depth) belong to the package's library. cx
  publishes them through the library's `CXX_MODULES` file set, so dependents
  `import` them without any configuration.
- **Mixing:** headers, sources and modules can be mixed in one package.
- **Requirements:**
  - `package.standard = 20` or newer
  - CMake 3.28 or newer
  - a compiler with module support: Clang 17+, GCC 14+ or MSVC 17.4+.
    AppleClang can't build them. Clang also needs `clang-scan-deps` (on
    Debian and Ubuntu, the `clang-tools-<version>` package). Without these,
    the configure step fails with a message that says so.
  - the Ninja generator (or Visual Studio). cx uses Ninja when it's in
    `PATH` at the first configure. A module package in a build directory that
    uses Make fails with a message saying to install Ninja and run
    `cx clean`.
- **Projects without modules** are unaffected: the generated CMake only
  requires CMake 3.28 when a package has module units or uses `import std`.
- **The artifact cache** never stores packages with modules, because module
  interfaces are compiled by each consumer.
- **`cx install --lib`** installs the module units with the library.

## Scanning for modules

With the CMake backend, CMake asks the compiler which modules each source
provides and imports. The [Ninja backend](toolchains.md#build-backends) reads
`module` and `import` declarations itself by default, which needs no extra
tool but reads an `import` inside `#if` as if the condition held. To have the
compilers scan instead:

```toml
# cx.toml, .cx/config.toml or ~/.config/cx/config.toml (or CX_MODULE_SCAN)
[build]
module-scan = "p1689"   # "text" (the default) or "p1689"
```

- **Clang** scans with `clang-scan-deps` (next to the compiler or in PATH;
  on Debian and Ubuntu, the `clang-tools-<version>` package); **GCC** 14 or
  newer with `-fdeps-format=p1689r5`. MSVC isn't supported yet.
- **While Ninja runs,** each source is scanned, cx collates the scans into
  Ninja's dyndep file and a module map per object, and only what changed is
  rebuilt. Running `ninja` by hand after editing imports is enough; adding or
  removing a source file still needs cx.

## `import std`

```toml
[package]
standard = 23
import-std = true
```

```sh
cx new hello --modules   # a module in src/, and `import std;` everywhere
```

cx builds the standard library's `std` and `std.compat` modules itself, so
`import std;` works with any CMake that builds modules (3.28 or newer), with
no experimental CMake setting.

- **Where the module comes from:** cx asks the C++ compiler for its module
  sources: libc++'s `libc++.modules.json`, libstdc++'s
  `libstdc++.modules.json` (through `-print-file-name`) or MSVC's
  `modules/std.ixx`.
- **Compilers:** Clang 18 or newer with libc++, Clang 19 or newer or GCC 15
  or newer with libstdc++ 15 or newer, and MSVC 19.35 (Visual Studio 17.5)
  or newer. With any other, the build stops with an error naming these and
  how to choose one, e.g. `[toolchain] compiler = "clang@22"`. `cx new
  --modules` warns when the compiler it finds can't do it.
- **One module per compiler, standard and flags:** Clang reads a module
  built elsewhere, so cx compiles it once into
  `<cache>/std-modules/<hash>/` and every project and profile with the same
  identity reuses it. The hash covers the compiler (path and version), its
  standard library, the C++ standard and the flags that change the module:
  sanitizers, exceptions and RTTI, `-stdlib=`, the target, `-m` flags and the
  library's own macros (`_GLIBCXX_ASSERTIONS`, `_LIBCPP_HARDENING_MODE`, ...).
  Optimization, debug info and warnings don't matter. `cx cache gc`
  removes old ones (cache kind `std-modules`).
- **GCC and MSVC** only read modules through the mapping the build tool
  writes, so with the CMake backend CMake builds the module once per build
  directory from the sources cx found. The [Ninja backend](toolchains.md#build-backends)
  writes that mapping itself and uses the cached module for GCC too.
- **One standard per build:** the module is built for the newest standard
  among the packages that import it, and those packages are compiled with
  that standard.
- **The artifact cache** puts the module's identity into the key of every
  package that imports it.

Header units (`import <vector>;`) aren't supported.

`examples/28-import-std` is a small module library and program that use
`import std;`.

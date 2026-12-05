# Single-file programs {#scripts}

Small tools, experiments and bug reproductions are often one `.cpp` file. cx
runs such a file directly, with dependencies, from a manifest inside it, like
uv's inline script metadata:

```cpp
#!/usr/bin/env -S cx run --script
// /// cx
// [package]
// standard = 23
//
// [dependencies]
// fmt = "^11"
// ///

#include <fmt/core.h>

int main() { fmt::print("hello from a script\n"); }
```

```console
$ cx run hello.cpp                 # build (cached) and run
$ cx run hello.cpp -- arg1 arg2
$ ./hello.cpp arg1                 # with the #! line and `chmod +x`
$ cx add fmt --script hello.cpp    # edit the embedded manifest
$ cx remove fmt --script hello.cpp
$ cx update --script hello.cpp     # resolve again, and write hello.cpp.lock
```

## The embedded manifest

- **Where:** ordinary `cx.toml` text between a `// /// cx` line and a `// ///`
  line, every line of it starting with `// ` (an empty one with just `//`). A
  file has at most one; a file without one is a script without dependencies.
- **What it may have:** `[package]`, `[dependencies]`, `[features]`,
  `[build]` and `[profile.*]`. A script has no library, workspace or tests;
  for those, make it a package with `cx new`.
- **Defaults:** `package.name` is the file's stem (made a valid package name),
  `version` is `0.1.0`, and a `.c` file is C (`language = "c"`).
- **Paths** (`path` dependencies, `build.include-dirs`,
  `build.precompiled-headers`) are relative to the script's directory.
- **Editing:** `cx add --script`, `cx remove --script` change the block in
  place and keep the rest of the file, its comments and its permissions. If
  the new dependency doesn't resolve, the file is left as it was.

## Building and running

- **Where:** each script builds in `<cache>/scripts/<name>-<hash>/`, so its
  directory stays clean and the next run starts at once (nothing is
  configured or compiled again unless the script changed). `cx cache gc`
  removes old ones (kind `scripts`).
- **Diagnostics** point at the script's own lines: cx compiles a copy that
  starts with a `#line` directive, with the `#!` line emptied (it isn't valid
  C or C++).
- **Arguments:** `cx run hello.cpp -- ARGS` passes `ARGS` to the program. With
  `--script` (as in the `#!` line), everything after the file is the
  program's, even arguments that look like cx options. `--script` also runs a
  file whose extension isn't `.c`, `.cc`, `.cpp`, `.cxx` or `.c++`.
- **Options:** `--release`, `--profile`, `-j` and `--locked` work as for a
  package.
- **Windows:** has no `#!`; `cx run hello.cpp` works the same.

## Lockfiles

A script has no lockfile next to it by default: its resolution is kept with
its build in the cache. `cx update --script hello.cpp` resolves it again
(newest allowed versions) and writes `hello.cpp.lock`; from then on, runs use
that file, which you can check in with the script.

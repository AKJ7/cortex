# Getting started {#getting-started}

## Create a package

```console
$ cx new hello
     Created binary (application) `hello` package
```

This creates:

```
hello/
├── .gitignore      ignores /target and /compile_commands.json
├── cx.toml         the manifest
└── src/
    └── main.cpp
```

`cx new` also runs `git init`, unless you pass `--vcs none` or the directory
is already inside a git repository. Like `uv init`, it writes your git author
(`user.name` and `user.email`) into `authors`; `--author-from none` leaves it
out. Other variants:

| Command | Creates |
| --- | --- |
| `cx new --lib mylib` | a library, with `include/mylib/mylib.hpp`, `src/mylib.cpp` and a test |
| `cx new --c hello` | a C program |
| `cx init` | a package in the current directory, without overwriting existing files |
| `cx init --from CMakeLists.txt` | a `cx.toml` drafted from the project's CMake build (and `--from vcpkg.json`); see [Importing an existing project](importing.md) |

## Build and run

```console
$ cx build
   Compiling hello v0.1.0 (/home/me/hello)
    Finished `debug` profile [unoptimized + debuginfo] in 0.94s
$ cx run -- --some-flag
     Running `target/debug/hello --some-flag`
Hello, world!
```

- **Build output:** `target/debug/` (or `target/release/` with `--release`).
- **Extra arguments:** `cx run` passes arguments after `--` to your program.
- **Where cx's messages go:** to stderr, so `cx run` stdout is only your
  program's output.

## Add a dependency

```console
$ cx add fmt                                      # from the registry
$ cx add fmt@^11                                  # with a version requirement
$ cx add fmt --git https://github.com/fmtlib/fmt --tag 11.1.4
$ cx add mylib --path ../mylib
$ cx add ZLIB --system                            # an installed package (find_package)
```

`cx add` edits `cx.toml` in place, keeping your comments and formatting. It
then resolves the dependencies right away. If that fails, it puts `cx.toml`
back the way it was.

Then use the dependency:

```cpp
#include <fmt/core.h>

int main() { fmt::print("Hello from fmt\n"); }
```

## Test

Every file directly in `tests/` becomes a test program. A test passes when it
exits with status 0:

```console
$ cx test
     Testing hello v0.1.0
100% tests passed, 0 tests failed out of 1
    Finished 1 passed
```

`cx test parser` runs the tests whose name contains `parser`, and
`cx test --list` prints their names. cx stops at the first failed test
unless you pass `--no-fail-fast`; `--timeout <SECS>` (or `[test] timeout`
in `cx.toml`) limits how long each may run. Arguments after `--` go to
`ctest`. See [`cx test`](reference/commands.md#cx-test).

## Inspect

```console
$ cx tree
hello v0.1.0 (/home/me/hello)
└── fmt v11.1.4 [cmake]
```

`cx why <NAME>` shows why a package is there: the shortest path from your
package, with the requirement on each step. `cx tree --invert <NAME>` shows
everything that depends on it.

## Examples

The repository's [`examples/`](https://github.com/AKJ7/cortex/tree/master/examples)
directory has small, complete projects, one feature each: a library with tests
and benchmarks, a C package, a workspace, features, plain CMake and system
dependencies, code generation, profiles, a shared library, platform-specific
dependencies, C++20 modules, and dependencies from git, vcpkg and Autotools.
Each `cx.toml` starts with the commands to try.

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
| `cx new svc --template <SOURCE>` | a package from your team's template; see [Project templates](#project-templates) |

## Project templates

Teams usually have their own starting point: a CI workflow, a
`.clang-tidy`, a test setup, license headers, registry configuration. Put it
in a template, and `cx new` starts from it (the repository's
[`examples/24-project-template`](https://github.com/AKJ7/cortex/tree/master/examples/24-project-template)
is one to start from):

```console
$ cx new my-service --template https://github.com/acme/cx-template-service
$ cx new my-service --template ../templates/service --define port=9000
$ cx new my-lib --template acme-lib                  # a name from [templates]
$ cx new my-lib --template "https://github.com/acme/cx-templates?dir=lib" --tag v2
```

`--template` takes a directory, a git URL (anything with `://`, or ending in
`.git`; `?dir=<subdirectory>` picks a template inside the repository, and
`--tag`, `--branch` or `--rev` a ref, as for dependencies) or a name from the
`[templates]` table of your [configuration](configuration.md):

```toml
# ~/.config/cx/config.toml
[templates]
acme-lib = "https://github.com/acme/cx-templates?dir=lib"
service = "../templates/service"     # relative to the directory with .cx/ (or ~/.config/cx/)
```

A template is a directory with a `cx-template.toml` and the files to copy,
including a `cx.toml` at its top level:

```toml
# cx-template.toml
[template]
description = "Acme HTTP service"
exclude = ["README.template-authors.md"]   # globs of files not to copy

[placeholders.port]
prompt = "Port to listen on"
default = "8080"
```

```toml
# cx.toml in the template
[package]
name = "{{name}}"
version = "0.1.0"
authors = {{authors}}
```

- **Placeholders** are replaced in file contents and file names:
  `{{name}}` (the package name), `{{id}}` (its identifier form, `my_service`),
  `{{authors}}` (a TOML list from git's author, as `cx new` writes it, or
  `[]`), `{{year}}`, and the template's own `[placeholders.<name>]`. Other
  `{{...}}` text (a CI file's `${{ matrix.os }}`) stays as it is, and files
  with a NUL byte are copied unchanged.
- **Values:** `--define KEY=VALUE` (`-D`) sets a placeholder. Otherwise cx
  asks on a terminal, showing the prompt and default; without a terminal it
  uses the default, and fails with the `--define` options to add when a
  placeholder has none.
- **`cx new`'s rules still hold:** the directory must be new, `git init`
  runs unless `--vcs none`, and `.gitignore` ignores `/target`. The
  resulting `cx.toml` must parse; otherwise cx fails and leaves nothing
  behind. `--lib`, `--bin`, `--c` and `--std` don't apply: the template
  decides.
- **Git templates are cached** like git dependencies (`cx cache` kind `git`),
  so `--offline` works with a template and ref used before.
- **Templates never run code.** There are no hooks: a template is data, so
  `cx new --template <url>` is as safe as downloading the files.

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

If your tests use GoogleTest, Catch2 or doctest, `[test] framework = "gtest"`
(or `"catch2"`, `"doctest"`) makes each case a test of its own, so
`cx test <name>` picks cases and the summary names the case that failed; see
[Test cases](testing.md#test-cases).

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
dependencies, C++20 modules, C and C++ with standards and flags of their own,
dependencies from git, vcpkg and Autotools, a team's registry, and an index of
upstream libraries.
Each `cx.toml` starts with the commands to try.

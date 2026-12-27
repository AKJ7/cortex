---
name: cx-troubleshooting
description: Diagnose and fix failing cx builds, runs and tests for C/C++ projects using cx.toml - CMake configure errors, compiler and linker errors, missing CMake targets, dependency resolution conflicts, lockfile and network problems, cache issues, and confusing output. Use this whenever a `cx` command prints `error:` or fails, a cx build behaves differently than expected (wrong compiler, stale output, a feature not applied, a test not found), or the user pastes cx output and asks what's wrong, even if they don't mention cx by name but the project has a cx.toml.
---

# Troubleshooting cx

Work from evidence: get the full message, find which stage failed, then fix
the cause in `cx.toml`, the sources or the environment. Don't edit files in
`target/` (they're regenerated on every build) and don't delete `cx.lock` to
"make it work" (that silently changes versions; use `cx update <name>`).

## Step 1: which stage failed?

cx runs: read `cx.toml` → resolve dependencies (writes `cx.lock`) → fetch
sources → generate `target/cx/CMakeLists.txt` → CMake configure → build →
run/test. The first line of the error usually says which:

| Message starts with / contains | Stage | Look at |
| --- | --- | --- |
| `failed to parse ...cx.toml` / `unused manifest key` | manifest | the key and line it names; `unused` means a typo (or a key from a newer cx) |
| `needs cx X or newer (this is cx Y)` | manifest | the package's `cx-version`: update cx with `cx self update` |
| `failed to resolve dependencies` | resolution | the explanation below it (Step 3) |
| `could not fetch`, `HTTP 401`, `offline` | network/registry | registry URL, token, `--offline` |
| `checksum mismatch`, `signature ... doesn't match` | integrity | the archive or index was changed; don't bypass it |
| `CMake configure failed` | configure | the `CMake Error` text above it; often a missing tool, target or sanitizer |
| `cx: ...` inside CMake output | cx's generated checks | the message says what to set |
| compiler/linker errors | build | normal C/C++ debugging; see Step 4 |
| ctest output with `Failed` | tests | the test's own output (`--output-on-failure` is on) |
| editor can't find dependency headers | editor | run `cx build` once (it links `compile_commands.json` into the root); a warning that the file `wasn't written by cx` means an old one is in the way |

The exit code says the same: `2` usage, `3` cx.toml/config, `4` resolution,
`5` network, `6` build, `7` tests, `8` `--locked` would change cx.lock, `9`
audit, `1` other (`cx run` passes the program's code through).

GPU builds: `has CUDA sources (.cu), but no CUDA compiler was found` means
no `nvcc` in PATH and no `CUDACXX`; install the toolkit (the next build
finds it) or build without the feature that enables the `.cu` files.
`doesn't accept -fsycl` means `[build.sycl]` needs a SYCL compiler
(`CXX=icpx`). nvcc rejects
host-only flags in `[build] flags`: pass them as `-Xcompiler=<flag>`.

## Step 2: get more information

- **`-v`** (`cx -v build`) prints every command cx runs and the full CMake
  output, which shows the progress bar's hidden lines.
- **`cx tree`** shows the resolved graph, **`cx why <NAME>`** why a package
  (or `NAME[FEATURE]`) is in it, and **`cx tree --invert <NAME>`** what
  depends on it; **`cx metadata`** shows targets,
  sources, features and the build and `compile_commands.json` paths.
- **A surprising define, flag or compiler:** `cx why --define NDEBUG`,
  `cx why --flag -fsanitize=address`, `cx why --toolchain` and
  `cx why --source src/x.cpp` name the setting that adds it, with file and
  line, what passed it on (`inherits`) and what it overrode (`CXX` over
  `.cx/config.toml` over cx.toml). Add `--release`/`--profile` for other
  profiles. `--source` shows the final command line once the profile is built.
- **`cx config list`** shows every setting and where it came from (user file,
  project `.cx/config.toml`, environment). Surprising behavior is often a
  setting from another file or an exported `CX_*` variable.
- **`cx tools list`** shows which compiler, CMake, Ninja, clang-format and
  clang-tidy cx uses, and where they come from (`CXX`, `toolchain.cxx`, a
  managed `toolchain.compiler`, PATH).
- **`--message-format json`** gives diagnostics as structured data.
- **Slow builds:** `cx build --timings` writes
  `target/cx-timings/cx-timing.html`: how long resolving, configuring and
  compiling took, each package's compile time, how busy the jobs were (idle
  cores mean everything waits on one dependency), and the slowest steps. With
  Clang, `--timings=trace` names the headers and templates that cost most. A
  configure on every build means the configure arguments keep changing
  (`cx -v build` shows them).

## Step 3: resolution failures

The report reads like a proof; the last line is your requirement that can't be
met. Fixes, best first: widen your requirement if your code allows it; choose
another version of the conflicting package (`cx add other@^0.9`); a
`[resolver.overrides]` entry when a dependency's requirement is too strict
(`spdlog = "^2"`), or `[resolver.constraints]` to rule out a bad transitive
version; override the source with a `path`/`git` dependency in the root
`cx.toml`; `cx update <name>` if the lock pins something that no longer fits.
A line such as `` `[resolver.constraints] zlib` in cx.toml allows only ... ``
names the root's own table as the cause. "no versions of X[feature]" means no
version defines that feature. "is not in the registry" means a wrong name or
registry (`cx config get registries.default`).

"`cx.lock` has merge conflicts": resolve any conflict in `cx.toml`, then run
`cx lock` (never pick one side of `cx.lock` by hand). To avoid it next time:
`git config merge.cx-lock.driver "cx lock --merge %O %A %B"` and
`cx.lock merge=cx-lock` in `.gitattributes`.

## Step 4: build failures that are really configuration

| Symptom | Likely cause and fix |
| --- | --- |
| `no CMake library target found for dependency 'x'` | set `targets = ["x::x"]` on the dependency (look for `add_library`/`ALIAS` in its CMake) |
| header not found from a dependency | cx packages export `include/`; plain CMake ones whatever their targets say. Check the target name, and that the header path matches (`<name/header.hpp>`) |
| undefined symbols with `kind = "shared"` | mark the API with `<NAME>_EXPORT` from `<name>/export.hpp` |
| feature code not compiled | the macro is `CX_FEATURE_<PACKAGE>_<FEATURE>` (upper case, `-` → `_`); pass `--features`, check `cx tree` |
| `requires the features` | a target with `required-features`; add `--features ...` |
| `could not determine which binary to run` | `--bin <name>` or `package.default-run` |
| wrong compiler | `CC`/`CXX` win over `[toolchain]`; cx resets the build dir when the compiler changes, so check `cx config list` and the environment |
| `toolchain.min-version` | the compiler found is older; set `toolchain.cxx` or `CXX` |
| sanitizer can't be used | install the runtime (e.g. `libasan`), or drop it from the profile |
| `C++20 modules, which need the Ninja generator` | install Ninja (or let cx manage it: `cx tools install ninja`), then `cx clean` |
| `` `import std` needs Clang 18 or newer ...`` | use a compiler that ships the `std` module's sources: `[toolchain] compiler = "clang@22"`, GCC 15+, or `CXX` |
| `can't use the Ninja backend: ...` | `build.backend = "ninja"` can't build that graph; set it to `"auto"` (CMake for those builds) or `"cmake"` |
| `doesn't say it works without a hosted C or C++ library` | a freestanding build's dependency needs `freestanding = true` in its `[package]` |
| `has no signature` / `doesn't match cx's toolchain keys` | a managed GCC or sysroot archive isn't signed by the cx project; never install it by hand |
| generator tool `was not found` | install the tool named in `[[generate]]`, or fix its path |
| `may be linked twice` (error) | two packages say `links` with the same library: drop one, or make both dependents use the same package |
| `the archive unpacks to more than` / `has more entries than` | a limit against hostile archives; if you trust the package, `cx config set` the `archive.*` key it names |
| vendored file `was modified` | don't patch `vendor/`; use a `path` override, or re-run `cx vendor` |
| inside a workspace: `doesn't list it` | add the package to `workspace.members` (or `exclude`) |

## Step 5: when something looks stale

- `cx clean` (or `cx clean --profile x`) removes build output; safe at any
  time.
- Deleting `~/.cache/cx` (`$CX_HOME`) is safe too; cx downloads what's
  needed again (not possible with `--offline`).
- `cx verify` checks whether locked packages still match their sources.

Explain the cause to the user along with the fix, so the same mistake doesn't
come back.

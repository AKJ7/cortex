---
name: cx-ci
description: Set up continuous integration and quality checks for a cx (cx.toml) C/C++ project - GitHub Actions or other CI pipelines with locked builds, tests, sanitizers, formatting and lint checks, security audits, caching, cross-compilation and machine-readable output. Use this whenever the user wants a CI workflow for a cx project, wants builds to be reproducible in CI, asks how to run ASan/UBSan, clang-format or clang-tidy checks, wants faster CI builds with ccache/sccache or cached dependencies, needs JSON build output for annotations, or wants to audit dependencies for vulnerabilities.
---

# CI for cx projects

A good cx pipeline is short because cx already does the bootstrapping: it
finds or downloads CMake, Ninja, clang-format and clang-tidy itself (see
`cx tools list`), so a runner needs only a C/C++ compiler and git.

## The core job

```yaml
# .github/workflows/ci.yml
name: ci
on: [push, pull_request]
jobs:
  test:
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/checkout@v4
      - uses: AKJ7/cortex/setup-cx@v1   # installs cx, caches its downloads, annotates diagnostics
        with:
          version: 1.5.0                  # optional: pin cx (default: latest; cx-version in cx.toml is checked)
      - run: cx build --locked --all-targets
      - run: cx test --locked --no-fail-fast --timeout 300 --junit target/junit.xml
      - run: cx fmt --check
      - run: cx lint --locked
```

`setup-cx` checks the release's SHA-256 (and with `release-keys`, its
signature), puts cx on PATH, sets `CX_HOME`, caches `registry/`, `git/`,
`tools/` and `patched/` keyed on every `cx.lock` (inputs `artifact-cache:
true`, `toolchains: true` add those), trims the cache with `cx cache gc
--max-age 30d` (`gc-max-age`), and turns cx's and the compilers' warnings
into annotations. Outputs: `cx-version`, `cache-hit`, `cx-home`. Use
`working-directory:` when cx.toml isn't at the repository root. Other CI
systems: install with
`curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh`,
cache `$CX_HOME` keyed on `cx.lock`, and run `cx cache gc --max-age 30d`
before saving it (the book's CI chapter has GitLab and Azure versions).

Why each flag matters:

- **`--locked`** fails when `cx.lock` would change, so CI tests exactly what
  was committed (and catches a dependency moving to another source). Commit
  `cx.lock`. `cx lock --check` is the same check without building.
- **`--all-targets`** also compiles examples and benchmarks, which otherwise
  rot unnoticed.
- **`CX_DENY_WARNINGS=1`** (in the job's `env`, or `--deny-warnings`) makes
  the package's own warnings errors in CI only, on every compiler; don't put
  `-Werror` in a profile's `flags`. `[lints]` in cx.toml picks which warnings.
- **`cx test --no-fail-fast`** runs every test and names all failures in the
  final `Finished ...` line (the default stops at the first). `--timeout`
  (or `[test] timeout` in cx.toml) turns a hang into a `timed out` failure,
  and `--junit FILE` writes a report CI systems can show
  (`--message-format json` adds `test-finished` events). With
  `[test] framework` set, all of these count cases, not programs.
- **Benchmark regressions:** `cx bench --save-baseline main` on the base
  branch, then `cx bench --baseline main --threshold 5%` on the change fails
  when a benchmark got more than 5% slower (changes within the framework's
  reported noise never fail). Baselines live in `target/bench/`, so cache that
  directory or run both on the same runner: timings from different machines
  don't compare.
- **`cx fmt --check`** lists unformatted files and exits non-zero; `cx lint`
  builds first and fails on any clang-tidy finding. Both use the project's
  `.clang-format` / `.clang-tidy` when present.

## A matrix

```yaml
    strategy:
      matrix:
        include:
          - { os: ubuntu-24.04, cxx: g++-14 }
          - { os: ubuntu-24.04, cxx: clang++-20 }   # `sudo apt-get install -y clang-20` first
          - { os: macos-latest }
          - { os: windows-latest }      # cx finds MSVC itself, no developer shell needed
    env:
      CXX: ${{ matrix.cxx }}            # CC/CXX win over [toolchain] in cx.toml
```

Or let cx provide the compiler: with `[toolchain] compiler = "clang@22"` in
cx.toml, the runner needs no compiler package. Cache `~/.cache/cx/toolchains`
(the release is ~1.5 GB unpacked) and run `cx toolchain install` before a
`--locked` build, which never downloads a compiler.

To download everything in one cacheable step (a Docker layer, say), run
`cx fetch --tools --locked` after copying only the `cx.toml` files, `cx.lock`
and `[patch]` files, then `cx build --offline` after copying the sources.

C++23 code that uses `std::expected` needs Clang 19 or newer on Linux: with
Clang 18 (Ubuntu 24.04's default), libstdc++ hides it ("no template named
'expected' in namespace 'std'").

## Sanitizers

```toml
[profile.asan]
inherits = "debug"
sanitizers = ["address", "undefined"]
[profile.tsan]
inherits = "debug"
sanitizers = ["thread"]
```

`cx test --profile asan --locked`. Sanitizers apply to every dependency too,
so reports are trustworthy. `address` can't be combined with `thread` or
`memory`.

## Coverage and fuzzing

```yaml
      - run: cx test --coverage --report cobertura --locked   # target/coverage/cobertura.xml (GitLab, Azure)
      - run: cx test --coverage --report lcov --output coverage.info   # Codecov, Coveralls
      - run: CC=clang CXX=clang++ cx fuzz run --all --time 60 --locked # builds every fuzz/ target, fuzzes each briefly
```

Coverage works with GCC (needs `gcov`) or Clang (needs `llvm-profdata` and
`llvm-cov` of the same version; on macOS cx finds Apple's through `xcrun`); only `src/` and `include/` count
(`--include-deps` adds dependencies). Fuzzing needs Clang's libFuzzer;
crashes land in `target/fuzz/artifacts/<name>/` (upload them as artifacts),
and `cx fuzz reproduce <name> <file>` replays one.

## Speed

- **Compiler cache:** `build.compiler-cache = "auto"` (the default) uses
  sccache or ccache when installed; install one on the runner and cache its
  directory (`~/.cache/ccache`, or sccache's remote backend).
- **cx's own cache:** `setup-cx` does it; elsewhere cache `$CX_HOME` keyed on
  `cx.lock`. A fully locked build with a warm cache makes no network requests
  (`cx build --locked --offline` proves it).
- **Find the slow part:** `cx build --timings` writes
  `target/cx-timings/cx-timing.html` (phases, per-package compile time, job
  usage, slowest steps; needs Ninja); upload it as an artifact.
  `--timings=trace` (Clang) adds the most expensive headers and templates,
  `--timings=json` a `timing-info` message per package.
- **Artifact cache:** `CX_ARTIFACT_CACHE=1` stores compiled registry/git
  dependencies in `$CX_HOME/artifacts/` and reuses them when sources,
  features, compiler and flags match exactly. Cache that directory too.
- **Offline runners:** `cx vendor` + `[source] vendor = "vendor"`, or
  `--offline` with a pre-filled cache.

## Supply chain

```yaml
      - run: cx audit --db https://github.com/your-org/advisory-db --deny warnings
      - run: cx verify            # re-downloads locked archives and re-checks commits/tags
      - run: cx verify --rebuild --release   # with `reproducible = true` in [profile.release]: same bytes from another path
      - run: SOURCE_DATE_EPOCH=$(git log -1 --format=%ct) cx sbom --output sbom.cdx.json   # CycloneDX; --format spdx
```

`cx sbom` lists what the build uses (`--target` for another platform,
`--include-dev` for dev/build dependencies, `--with-vulnerabilities` for
`cx audit`'s findings); a dependency without a license gets a warning that
says where to add one (`license = "..."` on a plain CMake dependency).

License and source rules go in the root `cx.toml`; the same `cx audit` step
fails on violations (`cx audit --policy-only` without an advisory database):

```toml
[policy]
licenses = ["MIT", "Apache-2.0", "BSD-3-Clause", "BSL-1.0", "Zlib"]
unlicensed = "deny"                                   # or "warn" (default), "allow"
sources = ["registry+https://index.example.com"]      # globs over cx.lock source ids
deny = ["openssl@<3"]
dev = false                                           # skip dev/build-dependencies

[[policy.exception]]
package = "readline"
license = "GPL-3.0-or-later"
reason = "only used by the dev REPL example"
```

For private registries: `CX_TOKEN_<NAME>` from CI secrets, never in config
files. Signed indexes (`keys = [...]` in the registry config) make tampered
index files a hard error.

## Machine-readable output

`cx build --message-format json` prints one JSON object per line on stdout:
`compiler-message` (file, line, column, level, message), `artifact`,
`resolved`, `build-finished` (and `timing-info` with `--timings=json`).
`setup-cx` already annotates diagnostics; without it:

```yaml
      - run: |
          cx build --locked --message-format json \
            | jq -r 'select(.reason=="compiler-message" and (.level=="warning" or .level=="error"))
                     | "::\(.level) file=\(.file),line=\(.line),col=\(.column)::\(.message)"'
```

`cx metadata` gives the resolved graph and the `compile_commands.json` path
for other tools.

Exit codes say what failed, so a step can react without parsing stderr:
`2` usage, `3` invalid cx.toml/config, `4` resolution, `5` network/registry
(also `--offline` misses), `6` build failed, `7` tests failed, `8` `--locked`
would change cx.lock, `9` audit findings, `1` anything else. With
`--message-format json` the last line is `{"reason":"exit","code":N,"kind":"..."}`.
`cx help --format json` describes every command and option of the installed
cx, and `cx mcp` serves build, check, test, metadata and more as MCP tools.

## Cross-compilation

Define `[target.<triple>]` (toolchain file, sysroot, `runner = "qemu-..."`),
install the cross compiler and qemu-user on the runner, then
`cx test --target <triple> --locked`; tests run through the runner.

## Releases

On a tag: `cx publish --dry-run` in PRs, `cx publish` (with `CX_TOKEN`) on
tags. For programs, `cx dist` writes `target/dist/`: one archive per
platform (`--target <triple>` on each runner, or `--all-targets`), then, in a
job that collects every runner's archives into `target/dist/`, `cx dist
--manifest-only [--sign key]` writes `dist-manifest.toml`, `SHA256SUMS` and
the `[dist] installers`; upload `target/dist/*` to the GitHub release. Set
`SOURCE_DATE_EPOCH` so the archives are reproducible.

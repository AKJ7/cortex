# Tests, benchmarks, coverage and fuzzing {#testing}

`cx test` builds and runs the programs in `tests/` (see
[Commands](reference/commands.md#cx-test)), and `cx bench` the ones in
`benches/`. This chapter covers what goes beyond running programs: the cases
inside a test program, benchmark baselines, and two kinds of testing that need
their own builds, code coverage and fuzz targets for libFuzzer.

## Test cases

A test program usually holds many cases, written with a framework. With
`[test] framework`, cx asks each program for its cases, and each case becomes a
test of its own, called `<program>/<case>`. The repository's
[`examples/22-test-cases-and-baselines`](https://github.com/AKJ7/cortex/tree/master/examples/22-test-cases-and-baselines)
has a harness with the `cx` protocol and a bench baseline:

```toml
[test]
framework = "gtest"     # "gtest", "catch2", "doctest", "cx" or "none" (the default)

[test.programs.smoke]   # a program with another framework, or none
framework = "none"
```

```console
$ cx test --list
unit/Parser.RejectsTabs
unit/Parser.AcceptsUtf8
smoke
$ cx test Parser            # every case whose name contains "Parser"
$ cx test --test unit       # every case of the program `unit`
$ cx test --no-fail-fast
    Finished 41 passed, 1 failed (unit/Parser.RejectsTabs)
```

Filters, `--exact`, `--list`, `--timeout` (and `[test] timeout`), fail-fast,
the summary, JUnit reports and the `test-started`/`test-finished`
[messages](output.md) then all work per case. In a workspace with several
members, a case is `<member>/<program>/<case>`.

| `framework` | Lists the cases with | Runs one case with |
| --- | --- | --- |
| `gtest` | `--gtest_list_tests` | `--gtest_filter=<Suite.Case>` (`DISABLED_` cases are left out) |
| `catch2` | `--list-tests --verbosity quiet` (Catch2 v3) | the case's name, with `,`, `[`, `]`, `*`, `"`, `~` and `\` escaped |
| `doctest` | `--list-test-cases` | `--test-case=<name>` |
| `cx` | `--cx-list` | the case's name as the only argument |

- **The `cx` protocol** is for home-grown harnesses: `<program> --cx-list`
  prints one case name per line, and `<program> <name>` runs exactly that
  case, failing with a non-zero exit code. A few lines in a harness's `main()`
  are enough; cx's own unit tests do it. On an emulated board both arrive
  through semihosting: see [Tests on the board](embedded.md#tests-on-the-board).
- **When cases are listed:** when ctest runs, not when the program is built
  (like CMake's `DISCOVERY_MODE PRE_TEST`), so a build never runs test code.
  The list is kept in the build tree and made again when the program changes.
  Plain `ctest --test-dir target/debug/cx-ninja` (`target/debug/build` with the
  CMake backend) sees the same cases.
- **Fallbacks:** a program whose listing fails runs as one test, with a
  warning; so does one that lists no cases. When cross-compiling, cases are
  listed through the target's `runner`; without one, every program runs as
  one test, with a warning.
- **Opt-in:** cx never guesses the framework from your dependencies, because
  a wrong guess would turn `cx test` into a listing failure. Each package
  (each workspace member) sets its own `framework`.
- **Many cases:** each case is its own process. That's what isolates the
  cases and names the failing one, at the cost of a process start per case.

## Benchmark baselines

"Did my change make this faster?" `cx bench` answers it for benches written
with a framework whose results cx can read:

```console
$ cx bench --save-baseline main
$ git switch my-change
$ cx bench --baseline main
Benchmark    main        now         change
parse/small  1.21 µs     1.18 µs        -2.5%   (within noise)
parse/large  84.0 µs     97.3 µs       +15.8%   slower
$ cx bench --baseline main --threshold 3%   # fails: parse/large got 15.8% slower
```

- **The framework** is set per bench, or guessed from the package's
  dependencies (`benchmark`, then `nanobench`, then `catch2`):

  ```toml
  [[bench]]
  name = "parse"
  harness = "google-benchmark"   # "google-benchmark", "nanobench", "catch2" or "none"
  ```

  With `none` (or nothing to guess from), cx only runs the program.
- **Where the results come from:** cx asks each framework for its own output
  and reads it:

  | `harness` | cx passes | cx reads |
  | --- | --- | --- |
  | `google-benchmark` | `--benchmark_out=<file> --benchmark_out_format=json` | `real_time`; with repetitions, the `mean` and `stddev` aggregates |
  | `catch2` | `--reporter console --reporter xml::out=<file>` | each benchmark's `mean` and `standardDeviation` (Catch2's JSON reporter has no benchmarks) |
  | `nanobench` | nothing: nanobench has no such option | `median(elapsed)` per batch item and its median absolute error, from what the bench writes to the file named by `CX_BENCH_OUTPUT` |

  For nanobench, render the JSON template to that file:

  ```cpp
  if (const char* out = std::getenv("CX_BENCH_OUTPUT")) {
      std::ofstream file{out};
      bench.render(ankerl::nanobench::templates::json(), file);
  }
  ```

  cx sets `CX_BENCH_OUTPUT` for every bench. A bench's own arguments
  (`cx bench -- ...`) come after cx's.
- **Baselines** are cx's own JSON in `target/bench/<baseline>/<bench>.json`
  (`<member>.<bench>.json` in a workspace with several members), git-ignored
  with the rest of `target/`. Benchmarks are compared by name; those on only
  one side are listed as `new` or `not run`.
- **Noise:** a difference no larger than the two runs' spreads together
  (standard deviation, or nanobench's median absolute error) is shown as
  "within noise" and never fails `--threshold`. cx doesn't repeat benchmarks
  itself: without repetitions there is no spread, so every difference counts.
  Ask the framework for repetitions (`--benchmark_repetitions=10`) when the
  numbers vary.
- **`--message-format json`** emits a `bench-result` message per benchmark
  (see [Build output](output.md)), and sends the benches' output to stderr.

## Coverage

```console
$ cx test --coverage                     # build in target/coverage/, run the tests, print a summary
$ cx test --coverage --report html       # target/coverage/report/index.html
$ cx test --coverage --report lcov --output coverage.info
$ cx test --coverage --report cobertura  # target/coverage/cobertura.xml, for GitLab or Azure DevOps
$ cx run --coverage -- input.txt         # a program whose tests are scripts
```

```
    Finished 3 passed
    Coverage lines 84.2% (1203/1429)  functions 91.0% (91/100)  branches 61.3% (412/672)
             src/lexer.cpp    98.0% (245/250)
             src/parser.cpp   72.1% (958/1179)
```

- **What is measured:** only the package's own code, `src/` and `include/`
  (in a workspace, every member's). Dependencies, tests, examples and
  generated files are left out. `--include-deps` instruments and reports the
  dependencies too.
- **The profile:** `--coverage` builds with the built-in `coverage` profile
  (`debug` plus instrumentation) into `target/coverage/`, so it never
  rebuilds your debug build. `[profile.coverage]` adjusts it, and
  `--profile NAME` picks a profile that inherits from it.
- **All programs together:** every test program's results are merged into
  one report. Old results are deleted before each run, so a report never
  mixes runs.
- **Failing tests** still give a report; `cx test` then exits with the
  tests' failure.
- **`--message-format json`** adds a `coverage` message with the covered and
  total lines, functions and branches.

### Compilers

| Compiler | Instrumentation | Tools cx runs |
| --- | --- | --- |
| Clang | `-fprofile-instr-generate -fcoverage-mapping` | `llvm-profdata merge`, `llvm-cov export` |
| GCC | `--coverage` | `gcov --json-format` |
| MSVC | not supported: a clear error | |

The tools must match the compiler: a mismatched `llvm-cov` misreads the data.
cx looks next to the compiler first (`llvm-cov-21`, then `llvm-cov`, in the
directory of `clang++`; likewise `gcov-15`), then for the versioned name in
PATH, then for the plain one. On macOS, Apple Clang's tools aren't in PATH,
so cx asks `xcrun --find` for them (they come with Xcode or its Command Line
Tools; note that `gcc`/`g++` there are Apple Clang too). A [managed Clang](toolchains.md#managed-compilers)
comes with its own. `tools.llvm-cov`, `tools.llvm-profdata` and `tools.gcov`
(or `CX_LLVM_COV`, ...) choose others; cx never downloads them.

cx reads both formats into one model and writes the summary, lcov,
Cobertura XML and the HTML report itself, so gcovr and lcov are not needed.
Branches on exception edges (GCC) are left out, as gcovr's
`--exclude-throw-branches` does.

## Fuzzing

A fuzz target is a function libFuzzer calls with generated inputs, looking for
crashes, memory errors and undefined behavior:

```cpp
// fuzz/parse_header.cpp
#include <mylib/header.hpp>

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    mylib::parse_header({reinterpret_cast<const char*>(data), size});
    return 0;
}
```

```
fuzz/
├── parse_header.cpp        # one fuzz target per file (or per directory with main.*)
└── corpus/
    └── parse_header/       # seed inputs, checked in
```

```console
$ cx fuzz list
$ cx fuzz run parse_header                 # until Ctrl-C or a crash
$ cx fuzz run parse_header --time 60       # seconds
$ cx fuzz run parse_header -- -jobs=8      # extra libFuzzer arguments
$ cx fuzz reproduce parse_header target/fuzz/artifacts/parse_header/crash-ab12...
$ cx fuzz minimize parse_header            # shrink the corpus
$ cx fuzz run --all --time 60              # every target in turn, e.g. in CI
```

- **The build:** the built-in `fuzz` profile (`debug` at `opt-level = 1`,
  with the `address` and `undefined` sanitizers) into `target/fuzz/`. Every
  package is compiled with `-fsanitize=fuzzer-no-link`, so libFuzzer's
  coverage guidance sees the dependencies too; only the fuzz targets link
  libFuzzer's `main()`. Other builds have no fuzz targets at all.
- **Inputs:** libFuzzer reads the seeds in `fuzz/corpus/<name>/` and keeps
  what it finds in `target/fuzz/corpus/<name>/`, so the checked-in seeds
  don't change. `minimize` merges both into a smaller
  `target/fuzz/corpus/<name>/`.
- **Crashes** go to `target/fuzz/artifacts/<name>/`; cx prints the
  `cx fuzz reproduce ...` command for each new one. `reproduce` runs the
  target once on the input and exits as it does.
- **Ctrl-C** stops libFuzzer, which prints its statistics; cx waits for it
  and exits with its status.
- **`[[fuzz]]`** works like `[[bench]]`: a target outside `fuzz/`, or
  `required-features` for one inside it.

  ```toml
  [[fuzz]]
  name = "parse_header"
  required-features = ["parsing"]
  ```

- **Quiet by default:** cx passes `-print_funcs=0`, because looking up the name
  of every newly reached function can take longer than the fuzzing itself. Add
  `-- -print_funcs=2` to see them.
- **Clang only:** libFuzzer ships with Clang. With GCC or MSVC the build fails
  with a message that says how to choose Clang: `[toolchain] cxx =
  "clang++"`, `compiler = "clang@22"` (a [managed Clang](toolchains.md#managed-compilers))
  or `CC=clang CXX=clang++`.
- **Not a test:** `cx test` doesn't run fuzz targets. Running
  `cx fuzz run --all --time 60` in CI builds every target (so none rots) and
  fuzzes each one briefly.

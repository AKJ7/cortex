# Coverage and fuzzing {#testing}

`cx test` builds and runs the programs in `tests/` (see
[Commands](reference/commands.md#cx-test)). Two more kinds of testing need
their own builds, and cx sets both up: code coverage, and fuzz targets for
libFuzzer.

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

- **Clang only:** libFuzzer ships with Clang. With GCC or MSVC the build fails
  with a message that says how to choose Clang: `[toolchain] cxx =
  "clang++"`, `compiler = "clang@22"` (a [managed Clang](toolchains.md#managed-compilers))
  or `CC=clang CXX=clang++`.
- **Not a test:** `cx test` doesn't run fuzz targets. Running
  `cx fuzz run --all --time 60` in CI builds every target (so none rots) and
  fuzzes each one briefly.

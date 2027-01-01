# Performance {#performance}

cx runs before every build, so its own time must not be noticeable. This page
says what cx measures, what the limits are, and how it compares with running
CMake, Ninja or Cargo directly.

## Budgets

`tests/perf.sh` in cx's repository times what you wait for, offline and with a
warm cache. Each measurement has a budget, and CI fails when one is over it:

| What | Budget | Measured |
| --- | --- | --- |
| `cx --version` | 10 ms | 2 ms |
| `cx metadata`, 30 packages | 40 ms | 9 ms |
| `cx build`, nothing to do, 50 files | 30 ms | 15 ms |
| the same, CMake | 100 ms | 35 ms |
| `cx build`, nothing to do, 30 packages | 60 ms | 16 ms |
| `cx run`, nothing to do, 50 files | 40 ms | 8 ms |
| `cx lock` without a `cx.lock`, 30 packages | 40 ms | 7 ms |
| `cx build`, one of 50 files changed | 250 ms | 67 ms |
| `cx new` and the first `cx build` | 2.5 s | 0.80 s |
| the same, CMake | 4.0 s | 1.06 s |

The *50 files* are one small program in 50 sources; the *30 packages* are a
program with 30 dependencies from a registry, which also need each other. *CMake*
marks the [CMake backend](toolchains.md#build-backends); the others use Ninja
directly, as cx does by default.

A build with nothing to do reads `cx.toml` and `cx.lock`, checks that the
generated build is current, and asks Ninja. It makes no network request when
everything is locked and cached.

## Compared with other tools

The same sources, built by each tool in turns on the same machine:

| | cx | cx, CMake backend | CMake | Ninja |
| --- | --- | --- | --- | --- |
| Nothing to do, 50 files | 8 ms | 24 ms | 13 ms | 4 ms |
| One of 50 files changed | 65 ms | 107 ms | 92 ms | – |
| First build of "Hello, world!" | 0.82 s | 1.05 s | 1.01 s | – |

| A new "Hello, world!" | cx | Cargo |
| --- | --- | --- |
| Nothing to do | 6 ms | 37 ms |

*CMake* is `cmake --build` in a build directory of a hand-written
`CMakeLists.txt` with the Ninja generator, and *Ninja* is `ninja` in the same
directory. The first build includes CMake's configure step. Cargo builds a Rust
program, so only builds with nothing to do are compared. Other tools for C++
packages weren't measured.

## How it was measured

A release build of cx on a laptop with an Intel Core Ultra 5 226V and Linux, with
GCC 15.2, CMake 4.2.3, Ninja 1.13.2 and Cargo 1.98.0. Times are medians. The two
tables come from separate runs, and the short times vary by several milliseconds
from run to run: a build of the 50 files with nothing to do took 15 ms in one and
8 ms in the other. Compare the columns of one table, not times from different
tables or machines.

## Measuring it yourself

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j$(nproc)
bash tests/perf.sh build-release/cx                 # against the budgets
bash tests/perf.sh build-release/cx ../old/cx       # and against another cx
```

It takes about a minute and needs Python, CMake, Ninja and a C++ compiler. Use a
release build: a debug build of cx is several times slower.

With a second cx, both run in turns, and a measurement also fails when it got
slower by more than the noise: by more than the two runs' spreads, 10% and 2 ms.
CI does this for every pull request, with the base branch's cx on the same
runner and twice the budgets, since shared runners are slower.

| Variable | Meaning |
| --- | --- |
| `CX_PERF_RUNS` | runs of each quick measurement (default 15); those that compile run a third as often |
| `CX_PERF_SCALE` | multiplies every budget, for slower machines (default 1) |
| `CX_PERF_JSON` | a file that gets the results as JSON |

To find out where the time of *your* build goes, use
[`cx build --timings`](output.md#build-timings).

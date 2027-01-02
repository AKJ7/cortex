# Build output and JSON {#output}

## The progress display

When stderr is a terminal, `cx build` (and `run`, `test`, `bench`) shows one
progress line instead of the build tool's output:

```
   Compiling app v0.1.0 (/home/me/app)
    Building [=========>             ] 42/97: parser.cpp
```

- **Warnings and errors** appear as they arrive, above the progress line, in
  the compiler's own format and colors.
- **A summary** at the end counts warnings per package:
  "warning: `app` generated 3 warnings".
- **Build-system chatter** ("Built target ...", "Entering directory ...") is
  dropped.
- **With Ninja** the line shows finished/total steps; with Make, a
  percentage.

The output passes through unchanged when stderr isn't a terminal (CI logs, a
pipe), with `--verbose`, with `--quiet`, or with `TERM=dumb`.

## Several builds at once

Only one cx at a time builds or checks in a project's `target/` directory, for
example when a coding agent builds while you do. Another one says that it
waits, and goes on when the first is done:

```
    Blocking waiting for another build in `/home/me/app/target`
```

- **Running programs don't block:** `cx run` and `cx test` hold `target/` only
  while they build, not while your program or the tests run.
- **All profiles share the lock,** because they share files in `target/cx/`.
- **Generators and build scripts** may run cx in the same project: it
  doesn't wait for the build that started it. It sees this from `CX_BUILD_LOCK`,
  which cx sets for what it starts during a build.
- **`cx clean` doesn't wait.** Don't clean while something builds.

## Errors in files

An error about a file you wrote shows the place, below the `error:` line, and
often how to solve it:

```text
error: failed to parse `/home/ada/app/cx.toml`: `package.version`: invalid version `1.0`: expected MAJOR.MINOR.PATCH
   ╭─[/home/ada/app/cx.toml:3:11]
 2 │ name = "app"
 3 │ version = "1.0"
   ·           ──┬──
   ·             ╰── not a semantic version
   ╰────
  help: write three numbers, such as "1.2.0"
  fix: write all three numbers
   3 - version = "1.0"
   3 + version = "1.0.0"
```

- **`help:`** says what to do about it.
- **`fix:`** shows the changed lines, before (`-`) and after (`+`). It is a
  **`possible fix:`** when cx guesses what you meant, such as the closest name to a
  mistyped one. cx never changes the file itself.

Not every error has them: a fix is only shown when the right text is clear.

This covers `cx.toml`, `config.toml`, `cx.lock`, `cx-template.toml`, the manifest
in a single-file program, `[patch]` files, and what `cx init --from` reads. A
second place is marked too when it matters, such as the first of two definitions.
An error that isn't about one value may mark its section, or show no lines at all.
Lines of `credentials.toml` are never shown, because they contain tokens.

The drawing follows [`--color`](reference/commands.md) and uses plain ASCII where
the terminal has no Unicode. With `NO_GRAPHICS=1` in the environment, it is
written as sentences, for screen readers. It goes to stderr. When no lines can be
shown, the help is at the end of the `error:` line instead, after a semicolon.

[`examples/40-readable-errors`](https://github.com/AKJ7/cortex/tree/master/examples/40-readable-errors)
has a few broken `cx.toml` files to try it with.

## `--message-format json`

`build`, `run`, `test`, `bench`, `tree`, `generate`, `search`, `info`,
`outdated` and `skills list` take `--message-format json`. cx then writes one JSON object per line to stdout,
for editors, IDEs and CI. Status lines and the build's own output stay on
stderr, so `cx build --message-format json | jq` works.

```json
{"reason":"resolved","format_version":1,"packages":[{"name":"fmt","version":"11.1.4","source":"registry+https://...","kind":"cx","source_dir":"...","features":["std"],"dependencies":[]}]}
{"reason":"compiler-message","format_version":1,"package":"app","level":"warning","file":"/home/me/app/src/main.cpp","line":3,"column":9,"message":"unused variable 'x' [-Wunused-variable]"}
{"reason":"artifact","format_version":1,"package":"app","kind":"bin","name":"app","path":"/home/me/app/target/debug/app"}
{"reason":"build-finished","format_version":1,"success":true}
{"reason":"exit","format_version":1,"code":0,"kind":"success"}
```

| `reason` | When | Fields |
| --- | --- | --- |
| `resolved` | after resolving (`tree` prints only this) | `packages`: `name`, `version`, `source` (as in `cx.lock`), `kind` (`cx`, `cmake`, `system`), `source_dir`, `features`, `dependencies` |
| `compiler-message` | for each compiler diagnostic | `package` (or `null` if the file isn't in a package), `level` (`warning`, `error`, `fatal error`, `note`), `file` (with `/` separators, also on Windows), `line`, `column` (0 if unknown), `message` |
| `artifact` | for each file the build produced | `package`, `kind` (`lib`, `bin`, `example`, `test`, `bench`, `fuzz`), `name`, `path`. Tests, examples and benches only when the command builds them (`--tests`, `--example <NAME>`, ...) |
| `build-finished` | at the end of a build | `success` |
| `generated` | `cx generate` | `path` of the generated `CMakeLists.txt` |
| `search-result` | `cx search`, per match | `name`, `version`, `description` (`""` if none) |
| `package-info` | `cx info` | `name`, `version`, `revision` (1 unless the registry's entry was repaired), `yanked`, `description`, `license`, `language`, `standard` (`null` if unknown), `build` (`cx` or `cmake`), `build_script`, `targets`, `languages` (GPU languages: `cuda`, `hip`), `source` (the archive's URL), `registry`, `features` (feature → list), `dependencies` (`name`, `requirement`, `optional`, `features`, `default_features`, `target`, `build`), `versions` (`version`, `revision`, `yanked`; oldest first) |
| `outdated-dependency` | `cx outdated`, per registry dependency | `member` (workspaces only), `name`, `kind`, `locked`, `compatible`, `latest` (each `null` if there is none), `held_back` (only when `exclude-newer` or `cooldown` leaves out a newer version) |
| `test-started` | `cx test`, when ctest starts a test | `name` (`<member>/<stem>` in a workspace with several members; with a `[test] framework`, a case: `<program>/<case>`) |
| `test-finished` | `cx test`, when one ends | `name`, `outcome` (`passed`, `failed`, `timeout`, `not-run` (ctest couldn't start it), `skipped`), `duration` (seconds) |
| `test-listed` | `cx test --list`, per selected test | `name` |
| `bench-result` | `cx bench`, per benchmark of a bench whose framework cx reads | `bench`, `name`, `nanoseconds` (per operation), `spread` (`null` without repetitions); with `--baseline` also `baseline`, `baseline_nanoseconds`, `change` (a fraction: `0.158` is 15.8% slower), `verdict` (`faster`, `slower`, `within-noise`, `unchanged`, `new`, `missing`) |
| `coverage` | `cx test --coverage`, `cx run --coverage` | `lines`, `functions`, `branches`: each `covered` and `total`, for the package's own code |
| `firmware-size` | after building a [firmware target](embedded.md), per program | `package`, `name`, `path`, `text`, `data`, `bss` (bytes) |
| `usage` | `cx info --usage` | `name`, `version`, `text` (the [usage notes](agents.md#usage-notes); `null` if the package has none) |
| `skill` | `cx skills list`, per skill | `name`, `description`, `files` |
| `exit` | always the last line | `code` (cx's exit code), `kind`: `success`, an [error kind](reference/commands.md#exit-codes) (`usage`, `invalid-manifest`, `resolution-failed`, `network`, `build-failed`, `tests-failed`, `lockfile-changed`, `audit-findings`, `other`), or `other` for a program's own code (`cx run`) |
| `timing-info` | `cx build --timings=json`, per package that ran build steps, before `build-finished` | `package`, `version` (if known), `units` (steps), `duration` (their sum), `start`, `end` (seconds since the build started) |

- **Stability:** every message has `"format_version": 1`. Within a format
  version, fields are only added, never removed or changed.
- **Diagnostics** are read from the compilers' normal text output
  (`file:line:column: level: message` for GCC and Clang,
  `file(line,column): level code: message` for MSVC), so they work with every
  compiler version cx supports.
- **`cx run`:** the program's own output also goes to stdout, after the
  build's JSON lines. **`cx test`** sends `ctest`'s output to stderr in JSON
  mode. Its events are read from ctest's progress lines, so they arrive as
  each test ends; `--junit <FILE>` writes ctest's own JUnit XML report. **`cx bench`** sends
  the benches' output to stderr in JSON mode too.

## Build timings

`cx build --timings` answers "why is my build slow?". It writes a
self-contained HTML page (inline SVG, no scripts or downloads) to
`target/cx-timings/cx-timing-<time>.html`, and the latest one to
`target/cx-timings/cx-timing.html`:

```console
$ cx build --timings
   Compiling app v0.1.0 (/home/me/app)
      Timing report saved to /home/me/app/target/cx-timings/cx-timing.html
    Finished `debug` profile [unoptimized + debuginfo] in 14.82s
```

- **Phases:** how long cx spent resolving and fetching, generating and
  preparing (vcpkg, build-dependencies), configuring, fetching from and
  uploading to the [artifact store](build-cache.md), and compiling.
- **Packages:** each package's number of steps, their summed time, and when
  its first step started and its last one ended.
- **A timeline** with one row per package, and a **concurrency chart** of how
  many steps ran at once against the number of jobs: time below the line is
  idle cores, usually a dependency everything waits for.
- **The slowest steps:** compiles, links and custom commands.

| Value | Also |
| --- | --- |
| `--timings` or `--timings=html` | only the report |
| `--timings=json` | a `timing-info` message per package with `--message-format json` |
| `--timings=trace` | compiles the package's own sources (the members') with Clang's `-ftime-trace`, and lists the headers and template instantiations that cost the most, summed over all its files. A header's time includes the headers it includes |

The steps come from Ninja's log (`.ninja_log` in the build tree), keeping only
this build's entries, so a build with nothing to do has phases but no steps.
With another generator (Make, Visual Studio) there are only phases, and cx
says so. `trace` needs Clang (GCC and MSVC are left out), and switching it on
or off rebuilds the package's sources, because it changes their flags; a
compiler-cache hit writes no trace. Without `--timings`, cx measures nothing.

## `cx metadata`

`cx metadata` resolves without building and prints one JSON document, for IDE
integration:

```json
{
  "format_version": 1,
  "workspace_root": "/home/me/app",
  "target_directory": "/home/me/app/target",
  "profile": "debug",
  "output_directory": "/home/me/app/target/debug",
  "build_directory": "/home/me/app/target/debug/cx-ninja",
  "compile_commands": "/home/me/app/target/debug/cx-ninja/compile_commands.json",
  "members": ["app"],
  "packages": [
    {"name": "app", "version": "0.1.0", "authors": [{"name": "Ada Lovelace", "email": "ada@example.com"}],
     "source": "path+.", "kind": "cx", "features": [],
     "dependencies": ["fmt"], "dev_dependencies": [],
     "targets": [{"kind": "bin", "name": "app", "sources": ["/home/me/app/src/main.cpp"], "required_features": []}],
     "metadata": {"cx-bloat": {"ignore": ["third_party/*"]}}, "language": "c++", "standard": 23}
  ],
  "workspace_metadata": null
}
```

(It prints on one line; shown formatted here.) The packages are the ones the
resolution uses, with the same fields as in `resolved`, plus `targets` and
`authors` for cx packages (`lib` with its sources, and every binary, example,
bench and test; `authors` as in cx.toml, each with `name` and/or `email`;
`language`, `c` or `c++`, and `standard`, the one the build uses: a profile's
`standard` for the members, else `package.standard`). `--profile` or
`--release` change the directories. In a workspace,
`members` lists the members, and the workspace's root is the root.
`metadata` is a cx package's `[package.metadata]` and `workspace_metadata`
the workspace's `[workspace.metadata]`, as JSON objects (`null` when there is
none; see [Settings for tools](extending.md#settings-for-tools-packagemetadata)).
Conan and xmake packages have `"kind": "conan"` or `"xmake"` and a source
such as `"conan+openssl/3.3.2"`.
